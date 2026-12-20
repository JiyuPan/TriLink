"use strict";
const $ = id => document.getElementById(id);
const [token, settings] = location.hash.slice(1).split(".");
if(location.hash) history.replaceState(null,"",location.pathname+location.search);
const video = $("video");
let active;
function msg(t) { $("msg").textContent = t; }
function releaseTrack(track) {
  track.onended=null;
  track.stop();
}
function closeVideo(s) {
  s.videoTrack=null;
  if (s.videoTick!=null && video.cancelVideoFrameCallback) video.cancelVideoFrameCallback(s.videoTick);
  if (s.raf!=null) cancelAnimationFrame(s.raf);
  if (s.encoder && s.encoder.state !== "closed") s.encoder.close();
  s.encoder=s.setDemand=s.retryEncoder=s.videoTick=s.raf=s.previewFps=null;
  s.selecting=false;
  s.needKey=true;
  video.srcObject=null;
  video.hidden=true;
  $("empty").hidden=false;
}
function detachAudio(graph) {
  graph.input?.disconnect();
  if(graph.node) {
    graph.node.port.onmessage=graph.node.onprocessorerror=null;
    graph.node.port.close();
    graph.node.disconnect();
  }
  graph.input=graph.node=null;
}
function closeAudio(s) {
  detachAudio(s);
  if (s.audio) {
    s.audio.onstatechange=null;
    s.audio.close().catch(()=>{});
    s.audio=null;
  }
  $("resume").hidden=true;
}
function stop(text) {
  const s = active;
  active = null;
  document.body.classList.remove("dim");
  $("shade").hidden = true;
  $("resume").hidden = true;
  if (s) {
    clearInterval(s.stats);
    s.cancelChange?.();
    closeVideo(s);
    closeAudio(s);
    s.stream?.getTracks().forEach(releaseTrack);
    if (s.wake) s.wake.release().catch(()=>{});
    if (s.ws) s.ws.close();
  }
  video.srcObject = null;
  video.hidden = true;
  $("empty").hidden = false;
  $("empty").textContent = "准备连接电脑";
  $("start").hidden = $("setup").disabled = false;
  $("stop").hidden = $("mute").hidden = true;
  $("badge").textContent = "手机端";
  $("spec").textContent = "USB · 本地传输";
  msg(text);
}
function socketOpen(s) { return active === s && s.ws.readyState === WebSocket.OPEN; }
function audioPipeline(s,opt,stream,meterOnly,stable) {
  const node = new AudioWorkletNode(s.audio, "bridge-audio", {
    numberOfInputs:1,numberOfOutputs:1,outputChannelCount:[2],channelCount:1,
    channelCountMode:"explicit", processorOptions:{mic:opt.mic,meterOnly,speaker:opt.speaker,hd:opt.hd && opt.camera,
      camera:opt.camera,stable}
  });
  const base={played:s.played||0,underruns:s.underruns||0,lost:s.lostSamples||0,overruns:s.overruns||0};
  node.port.onmessage = e => {
    if (!socketOpen(s) || s.node!==node) return;
    if (e.data instanceof ArrayBuffer) {
      if (s.ws.bufferedAmount < 1500000) s.ws.send(e.data);
      else s.mobileDrops++;
    } else {
      if (s.meterOnly && s.ws.bufferedAmount < 320000) {
        s.ws.send(JSON.stringify({meter:Math.round(e.data.level * 1000)}));
      }
      s.played = base.played+e.data.played;
      s.underruns = base.underruns+e.data.underruns;
      s.lostSamples = base.lost+e.data.lostSamples;
      s.overruns = base.overruns+e.data.overruns;
    }
  };
  node.onprocessorerror = () => {
    if(s.node===node) fail(s,"browser","音频处理失败，请更换浏览器。");
  };
  const graph={node,input:null};
  try {
    if (opt.mic) {
      graph.input = s.audio.createMediaStreamSource(stream);
      graph.input.connect(node);
    }
    node.connect(s.audio.destination);
    return graph;
  } catch(error) {
    detachAudio(graph);
    throw error;
  }
}
function useJPEG() {
  return !window.VideoEncoder || !window.VideoFrame || $("codec").value === "jpeg";
}
async function selectEncoder(s, w, h, start=0) {
  if (useJPEG()) return;
  const track=s.videoTrack;
  const sourceFps = track.getSettings?.().frameRate;
  const base = {width:w,height:h,framerate:sourceFps>0?Math.min(s.maxFps,sourceFps):s.maxFps,
    bitrate:(w===1920?(s.ultra?20000000:12000000):6000000)*(s.maxFps===15?0.66:1),latencyMode:"realtime"};
  const avc = {codec:"avc1.42E028",avc:{format:"annexb"}};
  // A hardware preference is only a hint. Some devices accept it, then fail
  // on the first frame. Try the browser's default before changing formats.
  const choices = [[2,{...avc,hardwareAcceleration:"prefer-hardware"}],[2,avc]];
  for (let i=start; i<choices.length && active===s && s.videoTrack===track; i++) {
    const [type,cfg] = choices[i];
    let enc;
    try {
      const config = Object.assign({},base,cfg);
      if (!(await VideoEncoder.isConfigSupported(config)).supported || active !== s || s.videoTrack!==track) continue;
      enc = new VideoEncoder({
        output(chunk) {
          if (!socketOpen(s) || s.encoder !== enc || !s.opt.camera || s.previewFps===0) return;
          if (s.ws.bufferedAmount > 750000) { s.needKey = true; return; }
          const key = chunk.type === "key";
          if (s.needKey && !key) return;
          if (key) s.needKey = false;
          const packet = new Uint8Array(2+chunk.byteLength);
          packet[0] = type;
          packet[1] = key ? 1 : 0;
          chunk.copyTo(packet.subarray(2));
          s.ws.send(packet);
        },
        error() { if (s.encoder === enc) s.retryEncoder(); }
      });
      enc.configure(config);
      s.encoder = enc;
      s.retryEncoder = () => {
        if (active !== s || s.encoder !== enc) return;
        s.encoder = null;
        if (enc.state !== "closed") enc.close();
        s.needKey = true;
        s.selecting = true;
        selectEncoder(s,w,h,i+1).finally(()=>{ if(s.videoTrack===track) s.selecting=false; });
      };
      s.format = "H.264";
      return;
    } catch { if (enc && enc.state !== "closed") enc.close(); }
  }
  if(s.videoTrack===track) s.format = "MJPEG";
}
async function cameraPipeline(s,stream=s.stream,opt=s.opt) {
  const w = opt.hd ? 1920 : 1280, h = opt.hd ? 1080 : 720;
  const track=s.videoTrack=stream.getVideoTracks()[0];
  video.muted = true;
  video.srcObject = new MediaStream([track]);
  video.hidden = false;
  $("empty").hidden = true;
  await video.play();
  if (active !== s || s.videoTrack!==track) return;
  s.format = "MJPEG";
  await selectEncoder(s,w,h);
  if (active !== s || s.videoTrack!==track) return;
  let next = 0, lastKey = -2000, encoding = false, lastTime = -1;
  let canvas, g, rect, srcW, srcH, forceCanvas = false;
  function paint(vw,vh) {
    if (!canvas) {
      canvas = document.createElement("canvas");
      canvas.width = w; canvas.height = h;
      g = canvas.getContext("2d",{alpha:false});
      if (!g) throw Error("canvas");
    }
    if (!rect) {
      const scale = Math.min(w/vw,h/vh);
      rect = [(w-vw*scale)/2,(h-vh*scale)/2,vw*scale,vh*scale];
      // Bars stay black between frames until the source geometry changes.
      if (rect[0] || rect[1]) {
        g.fillStyle = "#000"; g.fillRect(0,0,w,h);
      }
    }
    g.drawImage(video,...rect);
    return canvas;
  }
  let scheduled = false;
  function schedule() {
    if (scheduled) return;
    scheduled = true;
    if (video.requestVideoFrameCallback) s.videoTick = video.requestVideoFrameCallback(draw);
    else s.raf = requestAnimationFrame(draw);
  }
  s.setDemand = fps => {
    if (![null,0,6,12].includes(fps) || fps === s.previewFps) return;
    const paused = s.previewFps === 0;
    s.previewFps = fps;
    track.enabled = fps !== 0;
    s.needKey = true;
    next = 0;
    if (paused && fps !== 0) schedule();
  };
  function draw(now,metadata) {
    scheduled = false;
    if (!socketOpen(s) || s.videoTrack!==track || s.previewFps === 0) return;
    schedule();
    const vw = video.videoWidth, vh = video.videoHeight;
    if (!vw || !vh || video.readyState < 2 || encoding || s.selecting ||
        s.ws.bufferedAmount > 320000 || (s.encoder && s.encoder.encodeQueueSize >= 2)) return;
    const fps = Math.min(s.previewFps ?? s.maxFps, s.encoder ? s.maxFps : Math.min(20,s.maxFps));
    const interval = 1000 / fps;
    // Drive the cap from camera timestamps, not main-thread callback jitter.
    // Preserve fractional intervals (e.g. 20 fps capture capped at 15).
    const stamp = (metadata?.mediaTime ?? video.currentTime)*1000;
    if (stamp === lastTime) return;
    if (lastTime < 0 || stamp < lastTime || stamp-next >= interval) next = stamp;
    // Small capture jitter must not turn a nominal 30 fps stream into 15 fps.
    if (stamp+Math.min(6, interval*.15) < next) return;
    lastTime = stamp;
    next += interval;
    if (srcW !== vw || srcH !== vh) {
      srcW = vw; srcH = vh; rect = null; forceCanvas = false;
      s.needKey = true;
    }
    if (s.encoder) {
      let frame;
      const init = {timestamp:Math.round(now*1000)};
      if (!forceCanvas && vw === w && vh === h) {
        try {
          frame = new VideoFrame(video,init);
          if (frame.codedWidth !== w || frame.codedHeight !== h || frame.rotation) {
            frame.close(); frame = null;
          }
        } catch { frame = null; }
        forceCanvas = !frame;
        if (frame && canvas) {
          canvas.width = 0;
          canvas = g = rect = null;
        }
      }
      if (!frame) {
        try { frame = new VideoFrame(paint(vw,vh),init); }
        catch { s.retryEncoder(); return; }
      }
      const keyFrame = s.needKey || now-lastKey >= 1000;
      try { s.encoder.encode(frame,{keyFrame}); if (keyFrame) lastKey=now; }
      catch { s.retryEncoder(); }
      finally { frame.close(); }
    } else {
      try { paint(vw,vh); }
      catch { fail(s,"browser","浏览器无法处理相机画面，请重新连接。"); return; }
      encoding = true;
      canvas.toBlob(blob => {
        encoding = false;
        if (blob && socketOpen(s) && s.videoTrack===track && s.opt.camera &&
            s.previewFps!==0 && s.ws.bufferedAmount < 320000)
          s.ws.send(new Blob([new Uint8Array([1,1]),blob]));
      },"image/jpeg",0.90);
    }
  }
  track.enabled = s.previewFps !== 0;
  schedule();
}
function initAudio(s,opt=s.opt) {
  if (s.audio || !(opt.mic || opt.speaker)) return;
  s.audio = new AudioContext({sampleRate:48000,latencyHint:"interactive"});
  if (!s.audio.audioWorklet || s.audio.sampleRate !== 48000) throw Error("需要支持 48 kHz AudioWorklet 的浏览器");
  s.audio.onstatechange = () => {
    if (s === active && s.node) {
      $("resume").hidden = s.audio.state === "running";
      s.report?.();
    }
  };
  // Some browsers leave resume() pending until a real tap. Never block pairing.
  s.audio.resume().catch(()=>{});
}
function setMute(mute) {
  const t = active?.stream?.getAudioTracks()[0];
  if (t) {
    t.enabled = !mute;
    $("mute").textContent = mute ? "打开麦克风" : "静音麦克风";
  }
}
function setDim(s, dim) {
  if (s !== active || !s.live) return;
  s.dim = !!dim;
  document.body.classList.toggle("dim",s.dim);
  $("shade").hidden = false;
  $("shade").textContent = s.dim ? "恢复显示" : "暗色省电";
  const channels = ["camera","mic","speaker"].filter(k=>s.opt[k])
    .map(k=>({camera:"摄像头",mic:"麦克风",speaker:"电脑声音"})[k]);
  $("dimChannels").textContent = channels.join(" · ");
}
function fail(s, reason, text) {
  if (s !== active) return;
  if (socketOpen(s)) s.ws.send(JSON.stringify({failure:reason}));
  stop(text);
}
function constraintsFor(o,fps,lens,aec) {
  const limit=useJPEG() ? Math.min(20,fps) : fps;
  return {
    video:o.camera ? {width:{ideal:o.hd?1920:1280},height:{ideal:o.hd?1080:720},
      facingMode:{ideal:lens},frameRate:{ideal:limit,max:limit}} : false,
    audio:o.mic ? {channelCount:1,echoCancellation:aec,noiseSuppression:aec,autoGainControl:false} : false
  };
}
function watchTracks(s,stream) {
  stream?.getTracks().forEach(t => t.onended = () => {
    if (s.stream?.getTracks().includes(t)) fail(s,"device","设备已被系统关闭，请重新连接。");
  });
}
function showChannels(s) {
  if (!s.opt.camera) $("empty").textContent = "音频已连接";
  $("mute").hidden = !s.opt.mic;
  if(s.opt.mic) $("mute").textContent=s.stream.getAudioTracks()[0].enabled?"静音麦克风":"打开麦克风";
  $("resume").hidden = !s.audio || s.audio.state==="running";
  if (!$("resume").hidden) s.audio.resume().catch(()=>{});
  setDim(s,s.dim);
  msg("传输中 · 请保持页面在前台。");
}
async function changeChannels(s,data) {
  if (!Number.isSafeInteger(data.id) || !socketOpen(s)) return;
  const ack=(ok,notice)=>{
    if(socketOpen(s)) s.ws.send(JSON.stringify({type:"channels",id:data.id,ok,notice}));
  };
  const {camera,mic,speaker,hd}=data;
  if (!s.live || s.cancelChange || ![camera,mic,speaker,hd].every(v=>typeof v==="boolean") ||
      !(camera || mic || speaker)) return ack(false,"当前无法切换功能，请稍后重试。");
  const next={camera,mic,speaker,hd};
  const add={camera:camera&&!s.opt.camera,mic:mic&&!s.opt.mic,hd};
  const audio=mic || speaker, hadAudio=!!s.audio, meter=mic && !!data.meterOnly;
  const rebuild=mic!==s.opt.mic || speaker!==s.opt.speaker || meter!==s.meterOnly;
  const fps=data.eco?15:30;
  let added=null, graph=null, expired=false;
  // A browser permission prompt cannot be dismissed by script. Release any
  // late result, even if the user has since approved a different connection.
  const cancelled=new Promise((_,reject)=>{
    s.cancelChange=()=>reject(new Error("手机授权超时，请在电脑端重试。"));
  });
  const deadline=setTimeout(s.cancelChange,40000);
  try {
    if (add.camera || add.mic) {
      msg("请在浏览器中允许新选择的设备权限。");
      const request=navigator.mediaDevices.getUserMedia(
        constraintsFor(add,fps,data.lens==="user"?"user":"environment",!!data.aec)
      ).then(stream=>{
        if(expired || !socketOpen(s)) {
          stream.getTracks().forEach(releaseTrack);
          throw Error("连接已结束。");
        }
        return stream;
      });
      added=await Promise.race([request,cancelled]);
    }
    const old=s.stream?.getTracks() || [];
    const keep=old.filter(t=>t.kind==="audio"?mic:camera);
    const tracks=keep.concat(added?.getTracks() || []);
    const stream=tracks.length ? new MediaStream(tracks) : null;
    if (add.mic) stream.getAudioTracks()[0].enabled=!data.muted;
    if (audio && rebuild) {
      if (!hadAudio) {
        initAudio(s,next);
        await Promise.race([s.audio.audioWorklet.addModule("/audio.js"),cancelled]);
      }
      if(!socketOpen(s)) throw Error("连接已结束。");
      graph=audioPipeline(s,next,stream,meter,!!data.stable);
    }
    if (add.camera) {
      s.maxFps=fps;
      s.ultra=!!data.ultra;
      await Promise.race([cameraPipeline(s,stream,next),cancelled]);
    }
    if(!socketOpen(s) || tracks.some(t=>t.readyState==="ended")) throw Error("设备已断开。");
    // Commit only after all newly requested tracks and processors are ready.
    if (!camera && s.opt.camera) closeVideo(s);
    if (!audio && hadAudio) closeAudio(s);
    if (graph) {
      detachAudio(s);
      Object.assign(s,graph);
    }
    s.stream=stream;
    s.meterOnly=meter;
    Object.assign(s.opt,next);
    for(const track of old) if(!keep.includes(track)) releaseTrack(track);
    watchTracks(s,added);
  } catch(error) {
    if(graph) detachAudio(graph);
    added?.getTracks().forEach(releaseTrack);
    if(active===s) {
      if (add.camera) closeVideo(s);
      if (!hadAudio && s.audio) closeAudio(s);
      const notice=error.name==="NotAllowedError" ? "手机未授权，已保留原来的功能。" :
        error.name==="NotReadableError" ? "设备被占用，已保留原来的功能。" :
        error.message || "切换失败，已保留原来的功能。";
      msg(notice);
      ack(false,notice);
    }
    return;
  } finally {
    expired=true;
    clearTimeout(deadline);
    s.cancelChange=null;
  }
  if(!camera) $("camera").checked=false;
  if(!mic) $("mic").checked=false;
  ack(true);
  showChannels(s);
  s.report();
}
async function ready(s, data) {
  initAudio(s);
  const o = s.opt;
  s.meterOnly = o.mic && data.meterOnly === true;
  msg("请在浏览器中允许所选设备的权限。");
  if (o.camera || o.mic) {
    const media = await navigator.mediaDevices.getUserMedia(
      constraintsFor(o,s.maxFps,$("lens").value,$("aec").checked));
    if (s !== active) { media.getTracks().forEach(t=>t.stop()); return; }
    s.stream = media;
    if(o.mic && data.muted) media.getAudioTracks()[0].enabled=false;
    watchTracks(s,media);
  }
  if (o.camera) await cameraPipeline(s);
  if (s !== active) return;
  if (s.audio) {
    await s.audio.audioWorklet.addModule("/audio.js");
    if (s !== active) return;
    Object.assign(s,audioPipeline(s,o,s.stream,s.meterOnly,$("stable").checked));
  }
  if (s !== active) return;
  s.live = true;
  s.dim=$("dim").checked;
  keepAwake(s);
  showChannels(s);
  $("badge").textContent = "已连接";
  const report = ()=>{
    if (!socketOpen(s)) return;
    const capture = o.camera ? "手机画面 " + video.videoWidth + " × " + video.videoHeight + " · " + s.format : "";
    const spec = capture || "PCM · 48 kHz";
    if ($("spec").textContent !== spec) $("spec").textContent = spec;
    s.ws.send(JSON.stringify({played:s.played,underruns:s.underruns, lostSamples:s.lostSamples,
      overruns:s.overruns, mobileDrops:s.mobileDrops, capture, live:true, dim:!!s.dim,
      muted:o.mic && !s.stream.getAudioTracks()[0].enabled,
      blocked:!!s.node && s.audio.state !== "running"}));
  };
  s.report = report;
  report();
  s.stats = setInterval(report, 750);
}
function keepAwake(s) {
  if (navigator.wakeLock && !document.hidden && (!s.wake || s.wake.released)) {
    navigator.wakeLock.request("screen").then(lock=>{
      if (s === active) s.wake=lock; else lock.release().catch(()=>{});
    }).catch(()=>{});
  }
}
document.addEventListener("visibilitychange",()=>{
  if (!document.hidden && active?.live) keepAwake(active);
});
async function start(automatic=false) {
  if (active) return;
  const opt = {camera:$("camera").checked,mic:$("mic").checked,speaker:$("speaker").checked,hd:$("quality").value==="1080"};
  if (!opt.camera && !opt.mic && !opt.speaker) return msg("请至少开启一个功能。");
  if (!token) return msg("链接缺少密钥，请使用电脑控制台中的手机链接。");
  if (!window.isSecureContext || ((opt.camera || opt.mic) && !navigator.mediaDevices))
    return msg("当前浏览器不支持此页面的设备权限。请用新版 Chrome 或 Edge 打开手机链接。");
  const s = active = {opt, played:0, underruns:0, mobileDrops:0, maxFps:$("eco").checked ? 15 : 30};
  $("setup").disabled = $("start").hidden = true;
  $("stop").hidden = false;
  msg("正在联系电脑…");
  try {
    if (!automatic) initAudio(s);
    if (s !== active) return;
    const ws = s.ws = new WebSocket("ws://" + location.host + "/stream");
    ws.binaryType = "arraybuffer";
    ws.onopen = () => ws.send(JSON.stringify({token,opt,channelsV:1}));
    ws.onclose = e => {
      if (s === active) stop(({busy:"电脑已有连接。",invalid:"链接已失效，请使用新的手机链接。",
        expired:"配对已超时，请在电脑端重新连接。",stopped:"电脑已断开或配对超时。"})[e.reason] || "连接结束，请检查 USB 和电脑程序。");
    };
    ws.onmessage = e => {
      if (s !== active) return;
      if (typeof e.data === "string") {
        const data = JSON.parse(e.data);
        if (data.type === "channels") changeChannels(s,data);
        if (data.type === "demand") {
          if (s.setDemand) s.setDemand(data.fps);
          else if ([null,0,6,12].includes(data.fps)) s.previewFps=data.fps;
        }
        if (data.type === "control") {
          if (data.name === "dim") setDim(s,data.value);
          if (data.name === "mute") setMute(data.value);
        }
        if (data.type === "key") s.needKey = true;
        if (data.type === "wait") {
          $("empty").textContent = "配对码  " + data.pair;
          msg("请在 60 秒内到电脑端核对号码，并点击「同意连接」。");
        }
        if (data.type === "ready") ready(s,data).catch(err=>{
          fail(s,err.name==="NotAllowedError"?"permission":err.name==="NotReadableError"?"device":"browser",
               "启动失败，请检查相机和麦克风权限或设备占用。" + err.message);
        });
      } else if (s.node && s.audio.state === "running" && s.opt.speaker && new Uint8Array(e.data)[0] === 5) {
        const pcm = e.data.slice(1);
        s.node.port.postMessage(pcm,[pcm]);
      }
    };
  } catch(err) { if (active === s) stop("连接失败。" + err.message); }
}
$("shade").onclick = () => { if(active) setDim(active,!active.dim); };
$("start").onclick = () => start();
$("resume").onclick = () => active?.audio?.resume().catch(()=>msg("请检查浏览器音频权限。"));
$("stop").onclick = () => stop("已断开，已释放手机设备。");
$("mute").onclick = () => {
  if (!active || !active.stream) return;
  const t = active.stream.getAudioTracks()[0];
  if (t) setMute(t.enabled);
};
window.addEventListener("pagehide",()=>stop("已退出页面。"));

if (settings) {
  try {
    const p = JSON.parse(atob(settings.replace(/-/g,"+").replace(/_/g,"/")));
    for (const name of ["camera","mic","speaker","eco","stable","aec","dim"]) $(name).checked = p[name] === true;
    $("quality").value = p.hd ? "1080" : "720";
    for (const name of ["codec","lens"]) $(name).value = p[name];
    start(true);
  } catch { msg("电脑设置读取失败，请手动选择后连接。"); }
}
