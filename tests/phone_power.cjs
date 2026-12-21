// Deterministic browser doubles. No camera, sound device or network access.
const assert = require("node:assert/strict");
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const script = fs.readFileSync(path.join(__dirname, "../web/phone.js"), "utf8");

async function phone({fps=30, cameraFps=20, jpeg=false, hd=false}={}) {
  const w = hd ? 1920 : 1280, h = hd ? 1080 : 720;
  const items = {}, encodes = [], configs = [], canvases = [], jpegQuality = [];
  const el = id => items[id] ??= {};
  el("codec").value = jpeg ? "jpeg" : "auto";
  el("lens").value = "environment";
  let tick, constraints, closed=0, opened=0;
  const video=Object.assign(el("video"), {
    videoWidth:w,videoHeight:h,readyState:4,play:async()=>{},
    requestVideoFrameCallback(fn) { tick=fn; return 1; }
  });
  const document = {
    body:{classList:{toggle(){}, remove(){}}},
    getElementById:el,addEventListener(){},
    createElement(name) {
      assert.equal(name,"canvas");
      const ctx={fills:0,draws:0,fillRect(){this.fills++;},drawImage(){this.draws++;}};
      const canvas={ctx,getContext:()=>ctx,
        toBlob(callback,type,quality) {
          assert.equal(type,"image/jpeg");
          jpegQuality.push(quality);
          callback(new Blob(["jpeg"]));
        }};
      canvases.push(canvas);
      return canvas;
    }
  };
  const track={getSettings:()=>({frameRate:cameraFps})};
  const stream={getVideoTracks:()=>[track],getTracks:()=>[track]};
  const navigator={mediaDevices:{getUserMedia:async options=>{constraints=options;return stream;}}};
  class VideoFrame {
    constructor(source) {
      this.source=source;
      this.codedWidth=source===video?w:source.width;
      this.codedHeight=source===video?h:source.height;
      this.rotation=source.rotation||0;
      opened++;
    }
    close(){closed++;}
  }
  class VideoEncoder {
    static async isConfigSupported(){return {supported:true};}
    constructor(callbacks){this.callbacks=callbacks;this.encodeQueueSize=0;}
    configure(config){configs.push(config);this.state="configured";}
    close(){this.state="closed";}
    encode(frame,opt){
      encodes.push({direct:frame.source===video,key:!!opt.keyFrame});
      this.callbacks.output({byteLength:1,type:opt.keyFrame?"key":"delta",copyTo(){}});
    }
  }
  const s={opt:{camera:true,mic:false,speaker:false,hd},maxFps:fps,
    ws:{readyState:1,bufferedAmount:0,send(){}}};
  const ctx=vm.createContext({document,navigator,location:{hash:""},s,WebSocket:{OPEN:1},
    MediaStream:class {},VideoFrame,VideoEncoder,Blob,setInterval(){},addEventListener(){}});
  ctx.window=ctx;
  await vm.runInContext(script+'\nactive=s; ready(s,{meterOnly:false})',ctx);
  return {s,video,w,h,encodes,configs,canvases,constraints,jpegQuality,
    draw(ms,now=ms){tick(now,{mediaTime:ms/1000});},
    assertClosed(){assert.equal(opened,closed);}
  };
}

async function hostConsole() {
  const html=fs.readFileSync(path.join(__dirname,"../web/index.html"),"utf8");
  const js=fs.readFileSync(path.join(__dirname,"../web/host.js"),"utf8");
  const items={}, events={}, sent=[], urls=[], revoked=[], requests=[], prompts=[];
  const links=Array.from(html.matchAll(/<a\s+[^>]*href="([^"]+)"[^>]*>/g));
  assert.deepEqual(links.map(m=>m[1]).sort(),[
    "https://developer.android.com/tools/releases/platform-tools",
    "https://obsproject.com/download","https://vb-audio.com/Cable/"
  ]);
  for(const [tag] of links) {
    assert.match(tag,/target="_blank"/);
    assert.match(tag,/rel="noreferrer noopener"/);
  }
  assert.doesNotMatch(html,/<(?:script|img|link|iframe)[^>]+(?:src|href)="https?:/i);
  for(const [tag,id] of html.matchAll(/<[^>]+?\bid="([^"]+)"[^>]*>/g)) {
    assert.ok(!items[id],id);
    items[id]={checked:tag.includes("checked"),hidden:tag.includes("hidden"),
      classList:{toggle(){}},matches(){return false;},removeAttribute(){},scrollIntoView(){}};
  }
  for(const [,id,value] of html.matchAll(/<select[^>]*\bid="([^"]+)"[^>]*><option value="([^"]+)"/g))
    items[id].value=value;
  const data={phase:"idle",pair:"",opt:{mic:false,camera:false,speaker:true,hd:false,mirror:false},
    info:{route:"pc",requestedRoute:"phone",live:false,underruns:0,overruns:0},
    metrics:{machineCPU:0.2},drivers:{adb:true,cable:true,micCable:true,obs:true,issue:""},
    canSwitch:true,native:true,repair:true};
  const document={hidden:false,getElementById:id=>{assert.ok(items[id],id);return items[id];},
    querySelector:()=>({}),addEventListener:(name,fn)=>events[name]=fn};
  let consent=false, timeout=0, holdVolume;
  const sockets=[], timers=new Map(), imageEvents={}, shown=[];
  const jpeg=value=>new Blob([value]);
  items.preview.addEventListener=(name,fn)=>imageEvents[name]=fn;
  items.preview.complete=true;
  class PreviewSocket {
    static OPEN=1;
    static CLOSING=2;
    constructor(url){this.url=url;this.readyState=0;this.sent=[];sockets.push(this);}
    open(){this.readyState=1;this.onopen?.();}
    send(value){assert.equal(this.readyState,1);this.sent.push(value);}
    frame(data){this.onmessage?.({data});}
    close(){this.readyState=3;this.onclose?.();}
  }
  const next=()=>new Promise(resolve=>setImmediate(resolve));
  const ctx=vm.createContext({document,performance:{getEntriesByType:()=>[]},
    location:{hash:"#mock",host:"127.0.0.1:18765",pathname:"/",search:""},history:{replaceState(){}},addEventListener:(name,fn)=>events[name]=fn,
    confirm:text=>{prompts.push(text);return consent;},alert:text=>prompts.push(text),WebSocket:PreviewSocket,Blob,URL:{
      createObjectURL:blob=>{
        assert.equal(blob.type,"image/jpeg");shown.push(blob);
        const id="blob:"+urls.length;urls.push(id);return id;
      },
      revokeObjectURL:id=>revoked.push(id)
    },setTimeout(fn,delay){timers.set(++timeout,{fn,delay});return timeout;},clearTimeout(id){timers.delete(id);},
    async fetch(url,opts) {
      requests.push(url);
      assert.equal(opts.headers.Authorization,"Bearer mock");
      if(url==="/api/action") {
        assert.equal(opts.method,"POST");
        const action=JSON.parse(opts.body);
        sent.push(action);
        if(action.name==="systemVolume" && holdVolume) await holdVolume;
      }
      else assert.equal(url,"/api/status");
      return {ok:true,status:200,json:async()=>structuredClone(data)};
    }
  });
  ctx.window=ctx;
  data.busy=true;
  data.drivers.adb=false;
  const api=vm.runInContext(js+'\n({show,syncPreview,settings})',ctx);
  await next();
  assert.equal(items.setupHelp.hidden,true);
  data.busy=false;
  data.drivers.adb=true;
  api.show(data);
  assert.equal(items.setupHelp.hidden,true);
  assert.equal(items.route.value,"system");
  assert.match(items.routeNote.textContent,/Win \+ Ctrl \+ V.*CABLE Input/);
  const drivers=data.drivers;
  drivers.cableName="TriLink 手机";
  api.show(data);
  assert.match(items.routeNote.textContent,/TriLink 手机/);
  delete drivers.cableName;
  drivers.micCable=drivers.obs=false;
  api.show(data);
  assert.equal(items.setupHelp.hidden,true);
  assert.match(items.routeNote.textContent,/CABLE In 16ch/);
  items.useMic.checked=true;
  items.useMic.onchange();
  assert.equal(items.route.value,"phone");
  assert.equal(items.systemRoute.disabled,true);
  assert.equal(items.cableHelp.hidden,false);
  assert.equal(items.obsHelp.hidden,true);
  assert.match(items.mic.textContent,/仅显示电平/);
  items.useMic.checked=false;
  items.useMic.onchange();
  assert.equal(items.route.value,"system");
  items.useCamera.checked=true;
  items.useCamera.onchange();
  assert.equal(items.obsHelp.hidden,false);
  assert.equal(items.cableHelp.hidden,true);
  items.useCamera.checked=false;
  items.useCamera.onchange();
  drivers.cable=false;
  api.show(data);
  assert.equal(items.setupHelp.hidden,true);
  assert.equal(items.route.value,"phone");
  assert.equal(items.systemRoute.disabled,true);
  assert.match(items.routeNote.textContent,/静音/);
  items.cableGuide.onclick();
  assert.equal(items.cableHelp.hidden,false);
  items.cableGuide.onclick();
  assert.equal(items.setupHelp.hidden,true);
  drivers.cable=drivers.micCable=drivers.obs=true;
  drivers.adb=false;
  api.show(data);
  assert.equal(items.adbHelp.hidden,false);
  drivers.adb=true;
  for(const [issue,detail] of Object.entries({usb:"数据",unauthorized:"授权",offline:"离线",multiple:"多台"})) {
    drivers.issue=issue;
    api.show(data);
    assert.equal(items.setupHelp.hidden,false);
    assert.equal(items.usbHelp.hidden,false);
    assert.ok(items.usbHelp.textContent.includes(detail));
    assert.equal(items.adbHelp.hidden,true);
  }
  drivers.issue="apk";
  data.note="请安装手机端。";
  api.show(data);
  assert.equal(items.apkHelp.hidden,false);
  assert.equal(items.clientRow.hidden,false);
  items.client.value="web";
  items.client.onchange();
  assert.equal(items.setupHelp.hidden,true);
  assert.equal(items.note.hidden,true);
  items.client.value="native";
  items.client.onchange();
  assert.equal(items.apkHelp.hidden,false);
  data.reconnecting=true;
  api.show(data);
  assert.equal(items.setupHelp.hidden,true);
  data.reconnecting=false;
  data.busy=true;
  api.show(data);
  await items.recheck.onclick();
  assert.equal(sent.length,0);
  data.busy=false;
  api.show(data);
  await Promise.all([items.recheck.onclick(),items.recheck.onclick()]);
  await next();
  assert.deepEqual(sent.splice(0),[{action:"recheck",pair:""}]);
  assert.equal(prompts.length,0);
  drivers.issue="";
  data.note="";
  api.show(data);
  assert.equal(items.setupHelp.hidden,true);
  console.log("PASS: idle setup guidance, USB states, browser fallback, explicit recheck and fixed official links");
  assert.equal(items.route.value,"system");
  items.route.value="phone";
  await items.route.onchange();
  api.show(data);
  assert.equal(items.route.value,"phone");
  assert.match(items.routeNote.textContent,/连接时切到手机/);
  assert.equal(items.previewFps.value,"30");
  assert.equal(items.mirror.checked,false);
  items.useCamera.checked=true;
  items.useCamera.onchange();
  assert.equal(items.mirrorRow.hidden,false);
  items.mirror.checked=true;
  await items.mirror.onchange();
  assert.equal(api.settings().mirror,true);
  items.mirror.checked=false;
  await items.mirror.onchange();
  items.useCamera.checked=false;
  items.useCamera.onchange();
  items.route.value="system";
  await items.route.onchange();
  assert.match(items.routeNote.textContent,/CABLE Input.*耳机/);
  assert.equal(sent.length,0);
  await items.repair.onclick();
  await next();
  assert.equal(sent[0].settings.route,"system");
  assert.equal(sent[0].settings.mic,false);
  assert.equal(sent[0].settings.mirror,false);
  data.phase="active";data.info.live=true;data.pair="000000";
  data.info.requestedRoute="system";
  api.show(data);
  assert.equal(items.route.value,"pc");
  assert.equal(items.systemRoute.hidden,true);
  assert.match(items.resource.textContent,/0\.2%/);
  items.useMic.checked=true;
  await items.useMic.onchange();
  assert.match(prompts.at(-1),/VB-CABLE.*仍由电脑播放/);
  assert.doesNotMatch(prompts.at(-1),/静音/);
  assert.equal(sent.length,1);
  items.useSpeaker.checked=false;
  await items.useSpeaker.onchange();
  assert.match(prompts.at(-1),/断开/);
  assert.equal(sent.length,1);
  data.info.requestedRoute="phone";
  api.show(data);
  items.useMic.checked=true;
  await items.useMic.onchange();
  assert.match(prompts.at(-1),/仍由电脑播放.*\n.*授权/);
  assert.equal(sent.length,1);
  items.useCamera.checked=true;
  await items.useCamera.onchange();
  assert.match(prompts.at(-1),/摄像头.*\n.*授权/);
  assert.equal(sent.length,1);
  assert.equal(items.useCamera.checked,false);
  consent=true;
  data.info.requestedRoute="system";
  api.show(data);
  items.useMic.checked=true;
  await items.useMic.onchange();
  await next();
  assert.equal(sent[1].channel,"mic");
  assert.equal(sent[1].settings.mic,true);
  items.useCamera.checked=true;
  await items.useCamera.onchange();
  await next();
  assert.equal(sent[2].action,"channels");
  assert.equal(sent[2].pair,"000000");
  assert.equal(sent[2].channel,"camera");
  assert.deepEqual(sent[2].settings,{...data.opt,camera:true});
  data.switching=true;
  api.show(data);
  assert.equal(items.useMic.disabled,true);
  data.switching=false;data.opt.camera=true;
  api.show(data);
  assert.equal(items.useCamera.checked,true);
  items.mirror.checked=true;
  data.info.mirror=true;
  await items.mirror.onchange();
  await next();
  assert.deepEqual(sent.at(-1),{action:"control",pair:"000000",name:"mirror",value:true});
  assert.equal(items.mirror.checked,true);
  data.info.mirror=false;
  api.show(data);
  assert.equal(items.mirror.checked,false);
  assert.equal(sockets.length,0);
  items.showPreview.checked=true;
  items.showPreview.onchange();
  api.syncPreview();
  await next();
  assert.equal(sockets.length,1);
  const first=sockets[0];
  assert.equal(first.url,"ws://127.0.0.1:18765/api/preview?fps=30");
  assert.equal(first.binaryType,"blob");
  assert.ok(requests.includes("/api/status"));
  assert.equal(first.sent.length,0);
  first.open();
  assert.deepEqual(first.sent,["mock.000000"]);
  const pendingTimers=timers.size;
  first.frame(new Blob());
  assert.equal(urls.length,0);
  first.frame(jpeg("first"));
  assert.equal(items.preview.src,"blob:0");
  first.frame(jpeg("superseded"));
  first.frame(jpeg("latest"));
  assert.deepEqual(first.sent,["mock.000000","n","n","n","n"]);
  assert.equal(timers.size,pendingTimers);
  assert.equal(urls.length,1);
  imageEvents.load();
  assert.equal(await shown.at(-1).text(),"latest");
  assert.deepEqual(revoked,["blob:0"]);
  const staleMessage=first.onmessage;
  items.previewFps.value="12";
  items.previewFps.onchange();
  assert.equal(first.readyState,3);
  const eco=sockets.at(-1);
  assert.equal(eco.url,"ws://127.0.0.1:18765/api/preview?fps=12");
  eco.open();
  staleMessage({data:jpeg("stale")});
  assert.equal(urls.length,2);
  eco.frame(jpeg("eco"));
  assert.equal(items.preview.src,"blob:2");
  assert.deepEqual(eco.sent,["mock.000000","n"]);
  eco.close();
  api.syncPreview();
  assert.equal(sockets.length,2);
  const retry=[...timers].find(([,v])=>v.delay===500);
  assert.ok(retry);
  timers.delete(retry[0]);
  retry[1].fn();
  assert.equal(sockets.length,3);
  const resumed=sockets.at(-1);
  resumed.open();
  assert.deepEqual(resumed.sent,["mock.000000"]);
  resumed.frame(jpeg("resume"));
  document.hidden=true;
  events.visibilitychange();
  assert.equal(resumed.readyState,3);
  await next();
  assert.equal(items.preview.hidden,true);
  assert.equal(sockets.length,3);
  assert.deepEqual(revoked,urls);
  document.hidden=false;
  events.visibilitychange();
  await next();
  assert.equal(sockets.length,4);
  const other=sockets.at(-1);
  other.open();
  data.pair="111111";
  api.show(data);
  assert.equal(other.readyState,3);
  assert.equal(items.showPreview.checked,false);
  items.showPreview.checked=true;
  items.showPreview.onchange();
  await next();
  const last=sockets.at(-1);
  last.open();
  assert.deepEqual(last.sent,["mock.111111"]);
  items.showPreview.checked=false;
  items.showPreview.onchange();
  assert.equal(last.readyState,3);
  await next();
  assert.equal(sockets.length,5);
  assert.equal(urls.length,4);
  assert.ok(requests.every(r=>r==="/api/action" || r==="/api/status"));
  data.canSwitch=false;
  api.show(data);
  assert.equal(items.useCamera.disabled,true);
  console.log("PASS: route, channel consent, mirror, authenticated 30/12 fps socket, latest frame, retry, session and preview cleanup");

  sent.length=0;
  const {systemVolume:volume,systemRow,systemVal,routeNote}=items;
  data.canSwitch=true;
  Object.assign(data.info,{route:"system",requestedRoute:"phone",systemVolume:24,volumeLinked:true});
  api.show(data);
  assert.equal(items.route.value,"phone");
  assert.match(items.speaker.textContent,/VB-Audio.*手机/);
  assert.match(routeNote.textContent,/Win \+ Ctrl \+ V.*耳机/);
  assert.equal(items.volumeLabel.textContent,"手机音量");
  assert.doesNotMatch(routeNote.textContent,/同步|静音/);
  assert.equal(systemRow.hidden,false);
  assert.equal(systemVal.textContent,"24%");
  items.useMic.checked=true;
  consent=false;
  await items.useMic.onchange();
  assert.match(prompts.at(-1),/VB-CABLE.*仅手机/);
  volume.onpointerdown();
  volume.value="50"; volume.oninput();
  data.info.route="pc";
  api.show(data);
  assert.equal(items.route.value,"pc");
  assert.equal(systemRow.hidden,true);
  assert.equal(volume.disabled,true);
  assert.match(routeNote.textContent,/CABLE Input/);
  await volume.onchange();
  assert.equal(sent.length,0);
  data.info.blocked=true;api.show(data);
  assert.equal(items.route.value,"pc");
  assert.equal(items.phoneRoute.disabled,true);
  data.info.blocked=false;api.show(data);
  items.route.value="phone";
  await items.route.onchange();await next();
  assert.deepEqual(sent.splice(0),[{action:"control",name:"route",pair:"111111",value:"phone"}]);
  data.info.requestedRoute="system";data.info.route="system";api.show(data);
  assert.equal(items.route.value,"phone");
  assert.equal(items.volumeLabel.textContent,"手机音量");
  assert.equal(systemVal.textContent,"24%");
  data.info.routeError="测试输出不可用";api.show(data);
  assert.equal(routeNote.textContent,data.info.routeError);
  delete data.info.routeError;
  data.info.outputName="TriLink 手机";
  api.show(data);
  assert.match(routeNote.textContent,/TriLink 手机/);
  volume.onpointerdown();volume.value="70";volume.oninput();
  data.info.outputName="CABLE In 16ch";
  api.show(data);
  assert.match(routeNote.textContent,/CABLE In 16ch/);
  assert.equal(items.route.value,"phone");
  await volume.onchange();
  assert.equal(sent.length,0);
  items.route.value="pc";
  await items.route.onchange();await next();
  assert.deepEqual(sent.splice(0),[{action:"control",name:"route",pair:"111111",value:"pc"}]);
  Object.assign(data.info,{requestedRoute:"pc",route:"pc",outputName:"Display Audio"});
  api.show(data);
  assert.match(routeNote.textContent,/Display Audio/);
  assert.equal(items.route.value,"pc");
  assert.equal(systemRow.hidden,true);
  Object.assign(data.info,{route:"system",outputName:"TriLink 手机"});
  api.show(data);
  assert.equal(items.route.value,"phone");
  assert.equal(systemRow.hidden,false);
  assert.equal(sent.length,0);
  delete data.info.outputName;
  volume.onpointerdown();volume.value="70";volume.oninput();
  Object.assign(data.info,{requestedRoute:"both",route:"both",systemVolume:28});
  api.show(data);
  assert.equal(items.volumeLabel.textContent,"同步音量");
  assert.equal(systemVal.textContent,"28%");
  await volume.onchange();
  assert.equal(sent.length,0);
  let finishSwitch;
  holdVolume=new Promise(resolve=>{finishSwitch=resolve;});
  volume.value="29";volume.oninput();const oldWrite=volume.onchange();
  volume.value="30";volume.oninput();await volume.onchange();
  Object.assign(data.info,{requestedRoute:"phone",route:"system",systemVolume:23});
  api.show(data);
  assert.equal(systemVal.textContent,"23%");
  finishSwitch();await oldWrite;await next();holdVolume=null;
  assert.deepEqual(sent.splice(0).map(s=>s.value),[29]);
  console.log("PASS: independent phone output, manual Windows switch, no stale slider or automatic write");
  data.opt.mic=true;
  Object.assign(data.info,{route:"phone",requestedRoute:"phone",systemVolume:27,
    volumeLinked:true,speakerMuted:true,muted:false});
  api.show(data);
  assert.equal(systemRow.hidden,false);
  assert.equal(items.route.value,"phone");
  assert.equal(items.systemRoute.disabled,true);
  assert.match(routeNote.textContent,/键盘/);
  assert.match(routeNote.textContent,/耳机.*静音/);
  assert.equal(Number(volume.value),27);
  assert.match(systemVal.textContent,/静音/);
  assert.match(systemVal.textContent,/27%/);
  assert.equal(items.mute.textContent,"静音麦克风");
  const input=value=>{ volume.value=String(value);volume.oninput(); };
  volume.onpointerdown();
  input(31);
  data.info.systemVolume=28;
  api.show(data);
  assert.equal(Number(volume.value),31);
  assert.equal(systemVal.textContent,"31%");
  const previousRequests=requests.length;
  data.info.systemVolume=31;
  data.info.speakerMuted=false;
  await volume.onchange();
  await next();
  assert.deepEqual(sent.splice(0),[{action:"control",pair:"111111",name:"systemVolume",value:31}]);
  assert.deepEqual(requests.slice(previousRequests),["/api/action","/api/status"]);
  Object.assign(data.info,{route:"both",requestedRoute:"both",systemVolume:32,muted:true});
  api.show(data);
  assert.match(routeNote.textContent,/同步/);
  assert.equal(systemVal.textContent,"32%");
  assert.equal(items.mute.textContent,"打开麦克风");

  let release;
  holdVolume=new Promise(resolve=>{release=resolve;});
  input(33);const firstWrite=volume.onchange();
  input(34);volume.onchange();
  input(35);volume.onchange();
  api.show(data);
  assert.equal(Number(volume.value),35);
  assert.deepEqual(sent.map(s=>s.value),[33]);
  data.info.systemVolume=35;
  release();await firstWrite;await next();
  assert.deepEqual(sent.splice(0).map(s=>s.value),[33,35]);
  assert.equal(systemVal.textContent,"35%");
  volume.onpointerdown();
  input(37);input(35);
  volume.onpointerup(); // Returning to the start need not trigger change.
  data.info.systemVolume=36;
  api.show(data);
  assert.equal(systemVal.textContent,"36%");
  volume.onpointerdown();
  input(43);
  volume.onpointercancel();
  assert.equal(systemVal.textContent,"36%");
  holdVolume=new Promise(resolve=>{release=resolve;});
  input(38);const pendingWrite=volume.onchange();
  input(39);volume.onchange();
  volume.onpointerdown();
  input(40);
  data.pair="222222";
  data.info.systemVolume=12;
  api.show(data);
  input(41);
  await volume.onchange();
  release();await pendingWrite;await next();
  assert.deepEqual(sent.splice(0),[{action:"control",pair:"111111",name:"systemVolume",value:38}]);
  api.show(data);
  assert.equal(Number(volume.value),12);
  data.info.route=data.info.requestedRoute="pc";
  api.show(data);
  assert.equal(systemRow.hidden,true);
  input(55);await volume.onchange();
  assert.equal(sent.length,0);
  data.info.route=data.info.requestedRoute="phone";
  delete data.info.volumeLinked;
  delete data.info.speakerMuted;
  api.show(data);
  assert.equal(systemRow.hidden,false);
  assert.doesNotMatch(routeNote.textContent,/键盘|同步/);
  assert.equal(systemVal.textContent,"12%");
  data.native=false;
  api.show(data);
  assert.equal(systemRow.hidden,true);
  console.log("PASS: linked playback volume, mute, ordered writes, drag/session isolation and legacy clients");
}

async function switching() {
  const elements={}, requests=[], responses=[], timers=new Set();
  const el=id=>elements[id]??={};
  Object.assign(el("video"),{play:async()=>{},requestVideoFrameCallback:()=>1,cancelVideoFrameCallback(){}});
  let deny=false, late=false, finishPermission, wakes=0, released=0;
  class Stream {
    constructor(tracks) {this.tracks=tracks;}
    getTracks(){return this.tracks;}
    getAudioTracks(){return this.tracks.filter(t=>t.kind==="audio");}
    getVideoTracks(){return this.tracks.filter(t=>t.kind==="video");}
  }
  const track=kind=>({kind,enabled:true,stop(){this.stopped=true;}});
  const navigator={
    wakeLock:{async request(){wakes++;return {async release(){released++;}};}},
    mediaDevices:{async getUserMedia(options){
      requests.push(options);
      if(deny) throw Object.assign(Error(),{name:"NotAllowedError"});
      if(late) return new Promise(resolve=>{finishPermission=resolve;});
      return new Stream(["audio","video"].filter(kind=>options[kind]).map(track));
    }}
  };
  class Audio {
    constructor(){
      this.sampleRate=48000; this.state="running";
      this.audioWorklet={addModule:async()=>{this.loaded=true;}};
    }
    async resume(){}
    async close(){this.state="closed";}
    createMediaStreamSource(stream){
      assert.equal(stream.getAudioTracks().length,1);
      return {connect(){},disconnect(){}};
    }
  }
  class Node {
    constructor(audio,name,opt){
      assert.equal(audio.loaded,true);
      this.opt=opt.processorOptions;
      this.port={close(){}};
    }
    connect(){}
    disconnect(){this.disconnected=true;}
  }
  const s={opt:{camera:false,mic:false,speaker:true,hd:false},maxFps:30,
    ws:{readyState:1,bufferedAmount:0,send(v){responses.push(JSON.parse(v));},close(){}}};
  const ctx=vm.createContext({s,navigator,document:{body:{classList:{toggle(){},remove(){}}},
    getElementById:el,addEventListener(){}},location:{hash:""},WebSocket:{OPEN:1},MediaStream:Stream,
    AudioContext:Audio,AudioWorkletNode:Node,addEventListener(){},setInterval(){},clearInterval(){},
    setTimeout(fn,ms){assert.equal(ms,40000);timers.add(fn);return fn;},clearTimeout(fn){timers.delete(fn);}});
  ctx.window=ctx;
  const api=vm.runInContext(script+'\nactive=s; ({ready,changeChannels,setMute,stop})',ctx);
  await api.ready(s,{meterOnly:false});
  let id=0;
  const change=async (patch,ok=true)=>{
    const message={...s.opt,type:"channels",lens:"environment",meterOnly:false,muted:false,
      aec:true,eco:false,stable:true,id:++id,...patch};
    await api.changeChannels(s,message);
    const reply=responses.find(m=>m.type==="channels" && m.id===message.id);
    assert.equal(reply?.ok,ok);
    if(!ok) assert.ok(reply.notice);
    assert.equal(timers.size,0);
  };
  const initial=s.node, audio=s.audio;
  deny=true;
  await change({camera:true},false);
  assert.equal(s.opt.camera,false);
  assert.equal(s.node,initial);
  deny=false;late=true;
  const denied=change({mic:true},false);
  for(const timeout of timers) timeout();
  await denied;
  const delayed=track("audio");
  finishPermission(new Stream([delayed]));
  await new Promise(resolve=>setImmediate(resolve));
  assert.equal(delayed.stopped,true);
  assert.equal(s.node,initial);
  late=false;
  await change({mic:true});
  assert.equal(s.audio,audio);
  assert.equal(initial.disconnected,true);
  assert.equal(s.node.opt.mic,true);
  api.setMute(true);
  const duplex=s.node,mic=s.stream.getAudioTracks()[0];
  await change({camera:true,hd:true,eco:true});
  assert.equal(requests.at(-1).audio,false);
  assert.equal(requests.at(-1).video.frameRate.max,15);
  assert.equal(s.node,duplex);
  assert.equal(s.stream.getAudioTracks()[0],mic);
  assert.equal(mic.enabled,false);
  const camera=s.videoTrack;
  await change({speaker:false});
  assert.equal(s.node.opt.speaker,false);
  assert.equal(s.videoTrack,camera);
  await change({mic:false});
  assert.equal(audio.state,"closed");
  assert.equal(mic.stopped,true);
  assert.equal(s.videoTrack,camera);
  assert.equal(s.node,null);
  await change({speaker:true});
  assert.notEqual(s.audio,audio);
  const second=s.node;
  await change({camera:false});
  assert.equal(camera.stopped,true);
  assert.equal(s.node,second);
  assert.equal(wakes,1);
  api.stop("done");
  assert.equal(released,1);
  assert.equal(second.disconnected,true);
  console.log("PASS: live channel changes, denial, late permission, audio continuity, track and wake lock release");
}

(async()=>{
  const p=await phone({hd:true});
  assert.equal(p.configs[0].hardwareAcceleration,"prefer-hardware");
  assert.equal(p.configs[0].bitrate,12000000);
  assert.equal(p.configs[0].framerate,20);
  assert.equal(p.constraints.video.frameRate.max,30);
  assert.equal(p.constraints.video.facingMode.ideal,"environment");
  p.draw(0);
  assert.equal(p.canvases.length,0);
  assert.equal(p.encodes[0].direct,true);
  p.video.videoWidth=p.h; p.video.videoHeight=p.w;
  p.draw(50); p.draw(100);
  assert.equal(p.canvases.length,1);
  assert.equal(p.canvases[0].ctx.fills,1);
  assert.equal(p.canvases[0].ctx.draws,2);
  p.video.videoWidth=p.w; p.video.videoHeight=p.h;
  p.draw(150);
  assert.equal(p.encodes.at(-1).direct,true);
  assert.equal(p.canvases[0].width,0);
  p.assertClosed();

  const rotated=await phone();
  rotated.video.rotation=90;
  rotated.draw(0);rotated.draw(50);
  assert.equal(rotated.encodes.length,2);
  assert(rotated.encodes.every(x=>!x.direct));
  rotated.assertClosed();

  const steady=await phone({cameraFps:30});
  for(let i=0;i<30;i++) steady.draw(1000*i/30+(i%2?-3:0));
  assert.equal(steady.encodes.length,30);
  steady.assertClosed();

  const eco=await phone({fps:15});
  assert.equal(eco.constraints.video.frameRate.max,15);
  for(let i=0;i<20;i++) eco.draw(i*50,i*50+(i%2)*10);
  assert.equal(eco.encodes.length,15);
  eco.s.ws.bufferedAmount=400000;
  eco.draw(1000);
  assert.equal(eco.encodes.length,15);
  eco.s.ws.bufferedAmount=0;
  eco.draw(5000); eco.draw(5000); eco.draw(5010); eco.draw(0);
  assert.equal(eco.encodes.length,17);
  eco.assertClosed();

  const preview=await phone();
  preview.s.setDemand(6);
  for(let i=0;i<20;i++) preview.draw(i*50);
  assert.equal(preview.encodes.length,6);
  preview.s.setDemand(0);
  assert.equal(preview.s.videoTrack.enabled,false);
  preview.draw(1000);
  assert.equal(preview.encodes.length,6);
  preview.s.setDemand(6);
  assert.equal(preview.s.videoTrack.enabled,true);
  preview.draw(1200);
  assert.equal(preview.encodes.at(-1).key,true);
  preview.s.setDemand(null);
  preview.draw(1250);
  assert.equal(preview.encodes.length,8);
  preview.assertClosed();
  const fastPreview=await phone({cameraFps:30});
  fastPreview.s.setDemand(12);
  for(let i=0;i<30;i++) fastPreview.draw(i*1000/30);
  assert.equal(fastPreview.encodes.length,12);
  fastPreview.assertClosed();

  const jpeg=await phone({jpeg:true});
  assert.equal(jpeg.constraints.video.frameRate.max,20);
  assert.equal(jpeg.configs.length,0);
  jpeg.draw(0);
  assert.deepEqual(jpeg.jpegQuality,[.9]);

  const recovery=await phone();
  recovery.draw(0);
  for(const [i,format] of ["H.264","MJPEG"].entries()){
    recovery.s.encoder.callbacks.error();
    await new Promise(resolve=>setImmediate(resolve));
    assert.equal(recovery.s.format,format);
    recovery.draw((i+1)*50);
  }
  assert.equal(recovery.configs.length,2);
  assert(recovery.configs.every(config=>config.codec.startsWith("avc1.")));
  assert.equal(recovery.configs[1].hardwareAcceleration,undefined);
  assert.equal(recovery.encodes.length,2);
  assert(recovery.encodes.every(x=>x.key));
  assert.deepEqual(recovery.jpegQuality,[.9]);
  recovery.assertClosed();
  console.log("PASS: direct and rotated video, canvas reuse, pacing, congestion, encoder fallback and JPEG cap");
  await switching();
  await hostConsole();
})().catch(err=>{console.error(err);process.exitCode=1;});
