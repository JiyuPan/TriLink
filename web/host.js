"use strict";
const $ = id => document.getElementById(id);
const authKey = "trilink.host";
const reloaded = performance.getEntriesByType("navigation").some(n => n.type==="reload");
const token = (() => {
  const key = location.hash.slice(1);
  if (key) history.replaceState(null, "", location.pathname + location.search);
  try {
    if (key) sessionStorage.setItem(authKey, key);
    else if (reloaded) return sessionStorage.getItem(authKey) || "";
  } catch {} // A fresh link still works if the browser blocks storage.
  return key;
})();
// A newly opened link may reuse this tab and change only the fragment.
window.addEventListener("hashchange", () => { if (location.hash) location.reload(); });
const headers = {Authorization:"Bearer " + token, "Content-Type":"application/json"};
let pair = "", setupChannels=null, channelBusy=false;
let setupMirror=false, mirrorBusy=false;
let checking=false, cableRequested=false, driversReady=false;
const channelNames=["camera","mic","speaker"];
let syncDimAt=0, preferredDim=false, routeBusy=false, setupRoute="";
const volume=$("systemVolume");
let volumeEdit=null, volumeWrite=null, nextVolume=null, volumeRoute="";
let first=true, pending=false, phaseNow="idle", muted=false, ending=false;
const inputs={camera:"useCamera",mic:"useMic",speaker:"useSpeaker",eco:"eco",stable:"stable",aec:"aec"};
function settings() {
  const data={};
  for (const [key,id] of Object.entries(inputs)) data[key]=$(id).checked;
  return {...data, native:$("client").value==="native",ultra:$("quality").value==="ultra",
          dim:preferredDim, hd:$("quality").value!=="720",lens:$("lens").value,codec:$("codec").value,
          route:$("route").value,mirror:setupMirror};
}
const storeKey = "trilink.prefs.v3";
function save() {
  const prefs=settings();
  delete prefs.route; // Re-evaluate Windows outputs when opening a fresh console.
  delete prefs.mirror;
  try { localStorage.setItem(storeKey,JSON.stringify(prefs)); } catch {}
}
try {
  const p=JSON.parse(localStorage.getItem(storeKey));
  if (p) {
    for (const [key,id] of Object.entries(inputs)) if (typeof p[key]==="boolean") $(id).checked=p[key];
    $("client").value=p.native===false?"web":"native";
    $("quality").value=p.ultra?"ultra":p.hd?"1080":"720";
    $("lens").value=p.lens==="user"?"user":"environment";
    $("codec").value=p.codec==="jpeg"?"jpeg":"auto";
    preferredDim=$("dim").checked=!!p.dim;
  }
} catch{}
function outputControls(data, p, idle, live) {
  const info=data.info, route=$("route");
  const name=data.drivers.cableName || (data.drivers.micCable===false ? "CABLE In 16ch" : "CABLE Input");
  const followHint="按 Win + Ctrl + V，选「"+name+"」用手机播放，选耳机切回电脑。";
  const canFollow=data.drivers.cable && !p.mic;
  $("systemRoute").hidden=live;
  $("systemRoute").disabled=live || !canFollow;
  $("phoneRoute").disabled=live && info.blocked;
  $("routeRow").hidden=$("routeNote").hidden=!p.speaker || (!idle && !live);
  route.disabled=routeBusy || pending || data.busy || channelBusy || !!data.switching;
  if (idle) {
    const preferred=setupRoute || "system";
    const selected=preferred==="system" && !canFollow ? "phone" : preferred;
    if (route.value!==selected) route.value=selected;
    $("routeNote").textContent=route.value==="system" ? followHint :
      route.value!=="phone" ? "连接后仍可在这里切换声音输出。" :
      canFollow && p.native!==false ? "连接时切到手机。按 Win + Ctrl + V 可切回耳机。" :
        "使用兼容模式，手机播放时临时静音电脑默认输出。";
  } else if (live) {
    // Display the actual Windows selection. Keep the next connection's settings separate.
    const selected=info.route==="system" ? "phone" : info.route;
    if (!routeBusy && route.value!==selected) route.value=selected;
    const endpoint=info.outputName ? "Win + Ctrl + V   ·   "+info.outputName : followHint;
    $("routeNote").textContent=info.routeError || ({
      phone:info.volumeLinked ? "键盘音量键可调手机音量，电脑耳机保持静音。" :
        "电脑默认输出已临时静音，手机接收其他应用的播放混音。",
      pc:canFollow ? endpoint : "电脑使用当前播放设备，已暂停向手机送音。",
      both:info.volumeLinked ? "电脑与手机音量同步，可用键盘音量键调节。" : "电脑与手机同时播放。",
      system:endpoint
    })[info.route] || "";
  }
}
const usbHelp={
  usb:"未检测到手机。用可传输数据的 USB 线连接，解锁手机并在开发者选项中开启 USB 调试。",
  unauthorized:"手机尚未授权。解锁手机，确认电脑可信后允许 USB 调试。",
  offline:"手机处于离线状态。解锁手机、重新插拔数据线后再检测。",
  multiple:"检测到多台设备，请只保留要连接的手机。"
};
function setupHelp(data,p,idle) {
  const d=data.drivers||{};
  const issue=d.adb===false ? "adb" : d.issue;
  const usb=Object.hasOwn(usbHelp,issue) ? data.note || usbHelp[issue] : "";
  $("note").hidden=idle && !!(usb || issue==="apk");
  if(!data.busy) driversReady=true;
  // Driver flags start out false until the initial background check completes.
  if(!idle || !driversReady) {
    cableRequested=false;
    $("setupHelp").hidden=$("cableGuide").hidden=true;
    return;
  }
  const guide=p.speaker && !p.mic && d.cable===false;
  if(!guide) cableRequested=false;
  $("cableGuide").hidden=!guide;
  $("cableGuide").textContent=cableRequested?"收起安装说明":"如何启用「跟随 Windows」";
  if($("usbHelp").textContent!==usb) $("usbHelp").textContent=usb;
  $("usbHelp").hidden=!usb;
  $("adbHelp").hidden=issue!=="adb";
  $("apkHelp").hidden=issue!=="apk" || !p.native;
  $("cableHelp").hidden=!cableRequested && !(p.mic && (d.micCable ?? d.cable)===false);
  $("obsHelp").hidden=!p.camera || d.obs!==false;
  $("setupHelp").hidden=["usbHelp","adbHelp","apkHelp","cableHelp","obsHelp"].every(id=>$(id).hidden);
  $("recheck").disabled=!!(pending || checking || data.busy);
  $("recheck").textContent=checking || data.busy ? "请稍候…" : "重新检测";
}
function showVolume(data) {
  if(!data || $("systemRow").hidden) return;
  // A drag back to its starting value may end without a change event.
  if(volumeEdit?.released) volumeEdit=null;
  if([volumeEdit,volumeWrite,nextVolume].some(edit=>edit?.pair===data.pair)) return;
  volume.value=data.info.systemVolume;
  $("systemVal").textContent=(data.info.speakerMuted?"已静音 · ":"")+volume.value+"%";
}
function controls(data) {
  const idle=data.phase==="idle" && !data.reconnecting, live=data.phase==="active" && data.info.live;
  const switching=channelBusy || !!data.switching;
  if(!idle && !setupChannels)
    setupChannels=Object.fromEntries(channelNames.map(k=>[k,$(inputs[k]).checked]));
  if(idle && setupChannels) {
    for(const k of channelNames) $(inputs[k]).checked=setupChannels[k];
    setupChannels=null;
  }
  const p=idle?settings():data.opt, d=data.drivers||{};
  setupHelp(data,p,idle);
  for(const name of channelNames) {
    const el=$(inputs[name]);
    if (!idle) {
      el.checked=!!p[name];
      if (live && !p[name] && name!=="speaker") setupChannels[name]=false;
    }
    el.disabled=pending || data.busy || switching || routeBusy || (!idle && (!live || !data.canSwitch));
    el.hidden=!idle && data.phase!=="active";
  }
  $("camOptions").hidden=!idle||!p.camera;
  $("mirrorRow").hidden=!p.camera || !(idle||live);
  $("mirror").disabled=pending || data.busy || switching || mirrorBusy;
  if (!mirrorBusy) $("mirror").checked=idle ? setupMirror : !!(data.info.mirror ?? p.mirror);
  const native=idle ? p.native : data.native;
  $("clientRow").hidden=!idle;
  $("previewRow").hidden=!p.camera || !(idle||live);
  $("previewFps").disabled=!$("showPreview").checked;
  $("micLevel").hidden=!live || !p.mic;
  $("speakerLevel").hidden=!live || !p.speaker || data.info.route==="pc";
  $("client").disabled=pending||data.busy;
  $("ultra").hidden=!native;
  if(!native && $("quality").value==="ultra") $("quality").value="1080";
  $("codec").hidden=!!native;
  $("dimRow").hidden=!!native||(!live&&!idle);
  outputControls(data,p,idle,live);
  const level=data.info.systemVolume;
  $("systemRow").hidden=!native || !live || !p.speaker || data.info.route==="pc" ||
    !Number.isInteger(level) || level<0 || level>100;
  volume.disabled=$("systemRow").hidden || switching || routeBusy;
  // A pending drag or repeat must never carry a phone level over to headphones.
  const output=data.info.route+"\n"+(data.info.outputName || "");
  if(volume.disabled || pair!==data.pair || volumeRoute!==output) {
    if(volumeEdit) volumeEdit.pair="";
    if(volumeWrite) volumeWrite.pair="";
    nextVolume=null;
  }
  volumeRoute=output;
  if(!$("systemRow").hidden) {
    $("volumeLabel").textContent=!data.info.volumeLinked ? "手机媒体音量" :
      data.info.route==="system" ? "手机音量" : "同步音量";
    showVolume(data);
  }
  $("dimLabel").textContent=idle?"连接后手机使用暗色省电界面":"手机使用暗色省电界面";
  if(idle) $("dim").checked=preferredDim;
  else if(live && Date.now()>syncDimAt) $("dim").checked=!!data.info.dim;
  $("aecRow").hidden=!idle||!p.mic;
  $("stableRow").hidden=!idle||!p.speaker;
  $("mute").hidden=!live||!p.mic;
  $("mute").disabled=switching;
  muted=!!data.info.muted;
  $("mute").textContent=muted?"打开麦克风":"静音麦克风";
  $("repair").hidden=!data.repair||!idle;
  $("repair").disabled=pending||checking||data.busy||!(p.camera||p.mic||p.speaker);
  $("repair").textContent=pending||data.busy?"正在请求连接…":native?"连接手机 APK":"连接手机网页版";
  const hints={
    camera:driversReady && d.obs===false?"未检测到 OBS 虚拟摄像头 · 仅预览":"手机画面 → 电脑",
    mic:driversReady && (d.micCable ?? d.cable)===false?"缺少 VB-CABLE 麦克风接口 · 仅显示电平":"手机声音 → 电脑",
    speaker:"Windows 默认播放设备 → 手机"
  };
  for(const name of channelNames) {
    const el=$(name);
    el.textContent=data.info[name]||(p[name]?hints[name]:"已关闭");
    if(name==="speaker" && live && p.speaker && data.info.route==="phone") el.textContent="应用播放混音 → 手机 · 48 kHz 双声道";
    if(name==="speaker" && live && p.speaker && data.info.route==="system") el.textContent="VB-Audio → 手机 · 48 kHz 双声道";
    if(name==="speaker" && live && p.speaker && data.info.route==="pc") el.textContent="仅电脑 · 已暂停手机播放";
    if(name==="mic" && live && p.mic && data.info.meterOnly) {
      el.textContent="仅传音量电平 · "+data.info.mic;
    }
    if(name==="camera" && live && p.camera && data.info.previewOnly){
      el.textContent=data.info.previewPaused?"无虚拟摄像头输出 · 预览传输已暂停":"仅供预览 · 按需传输，未接入 OBS";
    }
    el.classList.toggle("warn",/^(未检测|缺少|异常|仅传|仅供|无虚拟)/.test(el.textContent));
  }
}
let lastData;
$("cableGuide").onclick=()=>{
  if(!lastData || ending || $("cableGuide").hidden) return;
  cableRequested=!cableRequested;
  controls(lastData);
  if(cableRequested) $("setupHelp").scrollIntoView({block:"nearest"});
};
$("recheck").onclick=async ()=>{
  if(!lastData || ending || failures || checking || pending || lastData.busy ||
      lastData.phase!=="idle" || lastData.reconnecting || $("setupHelp").hidden) return;
  checking=true;
  controls(lastData);
  try { await send("recheck"); }
  catch { failed(); }
  finally { checking=false; refresh(); }
};
async function changeChannel(name) {
  const data=lastData, field=$(inputs[name]);
  const enable=field.checked;
  // Keep the confirmed state on screen while permission is pending on the phone.
  field.checked=!!data.opt[name];
  if (ending || field.disabled || channelBusy || data.switching || !data.canSwitch ||
      !data.info.live || !pair || enable===field.checked) return;
  const micHint=!data.opt.speaker ? "" : data.info.route==="system" ?
    "为避免 VB-CABLE 冲突，「仅手机」会改用临时静音电脑的兼容模式。\n" :
    data.info.route==="pc" && data.drivers.micCable ? "麦克风将使用 VB-CABLE，声音仍由电脑播放。\n" : "";
  const target={...data.opt,[name]:enable};
  const disconnect=!channelNames.some(k=>target[k]);
  if (disconnect && !confirm("关闭最后一项功能会断开手机连接，确定断开？")) return;
  if (enable && name==="mic" && !confirm("打开手机麦克风并将声音传到这台电脑？\n"+micHint+
      "首次使用请在手机上授权。")) return;
  if (enable && name==="camera" && !confirm("打开手机摄像头并将画面传到这台电脑？\n首次使用请在手机上授权。")) return;
  if (document.hidden || ending || pair!==data.pair) return;
  channelBusy=true;
  controls(data);
  $("msg").textContent=disconnect?"正在断开…":"正在切换功能，请留意手机上的授权提示。";
  try {
    if(disconnect) await send("stop");
    else await send("channels",{channel:name,settings:target});
  } catch { failed(); }
  finally { channelBusy=false; refresh(); }
}
$("mirror").onchange=async ()=>{
  if(!lastData || ending || mirrorBusy) return;
  const enable=$("mirror").checked;
  if(phaseNow==="idle") { setupMirror=enable; return; }
  if(phaseNow!=="active" || !lastData.info.live || !lastData.opt.camera || $("mirror").disabled) return;
  mirrorBusy=$("mirror").disabled=true;
  try { await send("control",{name:"mirror",value:enable}); }
  catch { failed(); }
  finally { mirrorBusy=false; refresh(); }
};
for(const id of [...Object.values(inputs),"client","quality","lens","codec","showPreview"]){
  $(id).onchange=()=>{
    const name=channelNames.find(k=>inputs[k]===id);
    if(name && lastData?.phase==="active") return changeChannel(name);
    if(lastData) controls(lastData);
    if(id==="showPreview") { syncPreview(); refresh(); }
    else save();
  };
}
function statistics(opt, info) {
  const parts=[];
  if(opt.speaker) parts.push("播放欠载 " + info.underruns, "播放溢出 " + info.overruns);
  if(opt.mic && !info.meterOnly) parts.push("接收麦克风音频 " + info.micBlocks + " 包");
  if(opt.camera) parts.push("解码 " + info.frames + " 帧", "丢弃 " + info.drops, "解码异常 " + info.errors);
  if(opt.camera && !info.previewOnly) parts.push("送出视频 " + info.sent + " 帧");
  if(opt.mic || opt.camera) parts.push("手机发送丢包 " + info.mobileDrops);
  return parts.join(" · ");
}
function show(data) {
  const {phase, opt, info} = data;
  const m = data.metrics;
  const fmt = value => value == null ? "—" : value;
  if(data.version) document.querySelector(".ver").textContent=data.version;
  const machine=Number.isFinite(m.machineCPU) ? " · 折合整机 " + m.machineCPU + "%" : "";
  $("resource").textContent = "单核 CPU " + fmt(m.cpu) + "%" + machine + " · 内存 " + fmt(m.rss) + " MiB";
  $("duration").textContent = (phase === "idle" ? "待机 " : "本次连接 ") + Math.floor(m.duration) +
    " 秒 · 平均单核 CPU " + fmt(m.avgCPU) + "% · 采样峰值 " + fmt(m.peakRSS) + " MiB";
  if ((pair && pair!==data.pair) || (phase==="active" && !opt.camera)) $("showPreview").checked=false;
  lastData=data;
  phaseNow=phase;
  controls(data);
  first=false;
  pair = data.pair;
  const channels = channelNames.filter(k => opt[k]).map(k =>
    ({camera:"摄像头",mic:"麦克风",speaker:"电脑声音"})[k]).join("、");
  $("badge").textContent = "电脑端 · " +
    ({idle:"待连接",waiting:"待确认",starting:"准备中",active:"已连接",closing:"断开中"})[phase];
  if(data.reconnecting) $("badge").textContent="电脑端 · 正在重连";
  const duplicate=phase==="active" && !$("routeNote").hidden && data.note===$("routeNote").textContent;
  const note=duplicate ? "" : data.note || (phase==="active" && !data.canSwitch ?
    "连接中切换功能需要手机端 0.9.0 或更高版本。" : "");
  if ($("note").textContent!==note) $("note").textContent=note;
  $("manual").hidden=phase!=="idle" || data.reconnecting || !data.link;
  $("url").textContent=$("manual").hidden ? "" : data.link;
  $("allow").hidden = phase !== "waiting";
  $("stop").hidden = (phase === "idle" && !data.reconnecting) || phase === "closing";
  $("stop").textContent=data.reconnecting?"取消重连":"断开";
  const message = ({
    idle:data.reconnecting?"请接回原手机，已暂停音视频。":$("setupHelp").hidden?"请选择需要的功能。":"",
    waiting:"配对码 " + pair + "  ·  " + channels + "。仅在两边号码相同时同意。",
    starting:"正在打开设备，请在手机上允许所选权限。",
    active: channelBusy || data.switching ? "正在切换功能，请留意手机上的授权提示。当前使用 " + channels + "。" :
      info.blocked && data.native ? "手机播放不可用，请检查手机媒体输出或其他应用占用。" :
      info.blocked ? "手机浏览器暂停了音频，请在手机点「点此启用音频」。" :
      !info.live ? "正在等待手机，请检查设备权限提示。" :
      (data.native?"APK · 可息屏播放 · ":"网页 · 请保持手机亮屏 · ") + channels + "。",
    closing:"正在释放设备。"
  })[phase];
  if ($("msg").textContent!==message) $("msg").textContent=message;
  $("empty").textContent = phase === "idle" ? "等待手机" :
    (opt.camera ? ($("showPreview").checked ? "等待画面" : "本机预览已暂停") : "摄像头已关闭");
  const video=phase==="active" && opt.camera;
  $("spec").textContent = video && info.codec ? info.codec + " · " + (data.videoLabel || (opt.hd ? "1080p" : "720p")) : "USB · 本地传输";
  $("fps").hidden=!video || !info.fps;
  if (!$("fps").hidden) $("fps").textContent = "上限 " + info.fps + " fps";
  $("capture").textContent = video ? info.capture || "" : "";

  for (const id of ["micLevel","speakerLevel"]) if (!$(id).hidden) $(id).value = info[id] || 0;
  $("stats").textContent = phase === "active" ? statistics(opt,info) : "";
  syncPreview();
}
const image=$("preview"), placeholder=$("placeholder");
let previewSocket=null, retryTimer=0, retryDelay=500, pageShown=true;
let frameUrl="", decoding=false, latestFrame=null;
function wantsPreview() {
  return pageShown && !ending && !failures && !document.hidden && !!pair && phaseNow==="active" &&
    lastData?.opt.camera && lastData.info.live && $("showPreview").checked;
}
// Keep the existing image element. An overloaded decoder only needs the
// newest pending frame, and only displayed images need a Blob URL.
function displayFrame(frame) {
  if(decoding) { latestFrame=frame; return; }
  const old=frameUrl;
  frameUrl=URL.createObjectURL(frame.slice(0,frame.size,"image/jpeg"));
  decoding=true;
  image.src=frameUrl;
  if(old) URL.revokeObjectURL(old);
  else { image.hidden=false; placeholder.hidden=true; }
}
function imageReady() {
  if(!frameUrl || !image.complete) return;
  decoding=false;
  const frame=latestFrame;
  latestFrame=null;
  if(frame && previewSocket && wantsPreview()) displayFrame(frame);
}
image.addEventListener("load",imageReady);
image.addEventListener("error",imageReady);
function closePreviewSocket() {
  const ws=previewSocket;
  previewSocket=null;
  if(ws) {
    ws.onopen=ws.onmessage=ws.onerror=ws.onclose=null;
    if(ws.readyState<WebSocket.CLOSING) ws.close();
  }
  latestFrame=null;
  decoding=false;
  if (!frameUrl) return;
  image.removeAttribute("src");
  image.hidden=true;
  placeholder.hidden=false;
  URL.revokeObjectURL(frameUrl);
  frameUrl="";
}
function clearPreview() {
  if(retryTimer) clearTimeout(retryTimer);
  retryTimer=0;
  retryDelay=500;
  closePreviewSocket();
}
$("previewFps").onchange=()=>{
  clearPreview();
  syncPreview();
};
function retryPreview() {
  closePreviewSocket();
  if(!wantsPreview() || retryTimer) return;
  retryTimer=setTimeout(()=>{ retryTimer=0; syncPreview(); },retryDelay);
  retryDelay=Math.min(5000,retryDelay*2);
}
function syncPreview() {
  if(!wantsPreview()) { clearPreview(); return; }
  if(previewSocket || retryTimer) return;
  const session=pair;
  const fps=$("previewFps").value==="12"?12:30;
  let ws;
  try { ws=new WebSocket("ws://"+location.host+"/api/preview?fps="+fps); }
  catch { retryPreview(); return; }
  previewSocket=ws;
  ws.binaryType="blob";
  const current=()=>ws===previewSocket && pair===session && ws.readyState===WebSocket.OPEN && wantsPreview();
  ws.onerror=ws.onclose=()=>{ if(ws===previewSocket) retryPreview(); };
  ws.onopen=()=>{
    if(current()) ws.send(token+"."+session);
  };
  ws.onmessage=({data})=>{
    if(!current()) return;
    if(!(data instanceof Blob)) { retryPreview(); return; }
    // One outstanding request. The host paces delivery, including empty replies.
    ws.send("n");
    retryDelay=500;
    if(data.size) displayFrame(data);
  };
}
let timer, polling=false, again=false, failures=0;
function endSession(quit=false) {
  if(ending) return;
  ending=true;
  clearTimeout(timer);
  try {
    if(sessionStorage.getItem(authKey)===token) sessionStorage.removeItem(authKey);
  } catch {}
  $("badge").textContent=quit?"已退出":"已离线";
  $("msg").textContent=quit?"已请求停止服务，可以关闭此页。":"控制链接已失效。请从 TriLink 重新打开网页版。";
  clearPreview();
  $("url").textContent="";
  $("placeholder").hidden=false;
  $("empty").textContent=quit?"已结束":"连接已断开";
  $("setupHelp").hidden=$("cableGuide").hidden=true;
  for(const id of ["preview","stop","allow","repair","mute","quit","manual","note","routeRow","routeNote","systemRow","dimRow","previewRow","mirrorRow"]) $(id).hidden=true;
}
function checkResponse(r) {
  if(r.status===401 || r.status===403) endSession();
  if(!r.ok) throw Error();
}
function refresh() {
  if(ending) return;
  clearTimeout(timer);
  if(polling) again=true;
  else poll();
}
document.addEventListener("visibilitychange",()=>{
  if(document.hidden) { clearTimeout(timer); clearPreview(); }
  else refresh();
});
window.addEventListener("pagehide",()=>{
  pageShown=false;
  clearTimeout(timer);
  clearPreview();
});
window.addEventListener("pageshow",()=>{
  if(!pageShown) { pageShown=true; refresh(); }
});
async function poll() {
  if(ending || polling || !pageShown || document.hidden) return;
  polling=true;
  try {
    const r = await fetch("/api/status", {headers});
    checkResponse(r);
    const data=await r.json();
    failures=0;
    if(!ending) {
      phaseNow=data.phase;
      if (!again && (!document.hidden || first)) show(data);
    }
  } catch {
    if(ending) return;
    failures++;
    clearPreview();
    $("msg").textContent = "主程序已关闭或链接失效。请在 TriLink 窗口中点「网页版」。";
    $("setupHelp").hidden=$("cableGuide").hidden=true;
    $("repair").hidden=$("mute").hidden=$("manual").hidden=true;
    $("routeRow").hidden=$("routeNote").hidden=$("systemRow").hidden=true;
    $("placeholder").hidden=false;
    $("empty").textContent="连接已断开";
    $("badge").textContent = "已离线";
    $("preview").hidden = true;
    $("allow").hidden = $("stop").hidden = true;
  }
  polling=false;
  if(ending || !pageShown) return;
  if(document.hidden) { again=false; return; }
  const delay=failures ? Math.min(15000,1000*2**Math.min(4,failures)) :
     lastData?.switching ? 500 : wantsPreview() ? 900 : phaseNow==="waiting" ? 750 : 1600;
  timer=setTimeout(poll,again ? 0 : delay);
  again=false;
}
async function send(action,extra={}) {
  if(ending) return;
  const r=await fetch("/api/action",{method:"POST",headers,body:JSON.stringify({action,pair,...extra})});
  checkResponse(r);
}
function failed(){ if(!ending) $("msg").textContent="操作未完成，请检查连接状态后重试。"; }
for (const action of ["allow","stop","repair","quit"]) {
  $(action).onclick = async () => {
    if(action==="repair" && pending) return;
    $(action).disabled=true;
    if(action==="repair") { pending=true; save(); $("note").textContent="正在请求手机连接…"; }
    try {
      await send(action==="stop"&&lastData?.reconnecting?"cancelReconnect":action,action==="repair"?{settings:settings()}:{});
      if(action==="quit") endSession(true);
    } catch { failed(); }
    finally { if(action==="repair") pending=false; $(action).disabled=false; refresh(); }
  };
}
$("dim").onchange=()=>{
  preferredDim=$("dim").checked;
  syncDimAt=Date.now()+1600;
  if(phaseNow==="idle") save();
  if(phaseNow==="active") send("control",{name:"dim",value:preferredDim}).catch(failed);
};
$("mute").onclick=()=>send("control",{name:"mute",value:!muted}).catch(failed);
// Bind each gesture to the current phone. Keyboard changes start at input.
volume.onpointerdown=()=>{volumeEdit={pair};};
volume.onpointerup=()=>{if(volumeEdit) volumeEdit.released=true;};
volume.onpointercancel=volume.onblur=()=>{volumeEdit=null;showVolume(lastData);};
volume.oninput=()=>{
  if(!volumeEdit || volumeEdit.released) volumeEdit={pair};
  if(volumeEdit.pair!==pair || volume.disabled) return;
  volumeEdit.value=Number(volume.value);
  $("systemVal").textContent=volume.value+"%";
};
function canSetVolume(edit) {
  return edit?.pair && edit.pair===pair && Number.isInteger(edit.value) && edit.value>=0 && edit.value<=100 &&
    !volume.disabled && !$("systemRow").hidden && !ending && !failures && !document.hidden && !routeBusy && !channelBusy;
}
volume.onchange=async ()=>{
  const edit=volumeEdit;
  volumeEdit=null;
  if(!canSetVolume(edit)) {showVolume(lastData);return;}
  // Only one write in flight. Intermediate keyboard repeats can be coalesced.
  nextVolume=edit;
  if(volumeWrite) return;
  try {
    while(canSetVolume(nextVolume)) {
      volumeWrite=nextVolume;
      nextVolume=null;
      await send("control",{name:"systemVolume",value:volumeWrite.value});
    }
  } catch { failed(); }
  finally { volumeWrite=nextVolume=null; refresh(); }
};
$("route").onchange=async ()=>{
  if (!lastData || routeBusy) return;
  if (phaseNow==="idle") {
    setupRoute=$("route").value;
    controls(lastData);
    return;
  }
  if (phaseNow!=="active" || !lastData.info.live) return;
  routeBusy=$("route").disabled=true;
  try { await send("control",{name:"route",value:$("route").value}); }
  catch { failed(); }
  finally { routeBusy=$("route").disabled=false; refresh(); }
};
if(token) poll();
else endSession();
