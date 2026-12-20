// Run the unmodified worklet against synthetic render quanta without audio hardware.
const fs = require("node:fs");
const path = require("node:path");
const vm = require("node:vm");
const assert = require("node:assert/strict");
const mic = [];
class FakeProcessor {
  constructor() {
    this.port = {postMessage: data => { if (data.byteLength) mic.push(data); }};
  }
}
function loadWorklet(file) {
  // Run DSP and the fake processor in the same V8 context as the input arrays.
  let Worklet;
  const load = vm.compileFunction(fs.readFileSync(file, "utf8"), ["AudioWorkletProcessor","registerProcessor"]);
  load(FakeProcessor, (name, api) => { Worklet = api; });
  return Worklet;
}
const Worklet = loadWorklet(path.join(__dirname, "../web/audio.js"));
const node = new Worklet({processorOptions:{mic:true,speaker:true,stable:false,hd:false}});
function processBlock() {
  const l = new Float32Array(128), r = new Float32Array(128);
  const input = new Float32Array(128).fill(0.25);
  assert.equal(node.process([[input]], [[l,r]]),true);
  return [l,r];
}
for (let i=0; i<4; ++i) {
  const [l,r] = processBlock();
  assert.ok(l.every(x=>x===0) && r.every(x=>x===0), "mic must not leak to speaker");
}
assert.equal(mic.length,1);
assert.equal(new Uint8Array(mic[0])[0],4);
assert.equal(mic[0].byteLength,961);
assert.equal(new DataView(mic[0]).getInt16(1,true),8192);
const packet = new Int16Array(960);
for (let i=0;i<960;i+=2) { packet[i]=16384; packet[i+1]=-8192; }
for (let i=0;i<5;++i) node.port.onmessage({data:packet.buffer});
for (let i=0;i<18;++i) {
  const [l,r] = processBlock();
  assert.ok(l.every(x=>x===0.5) && r.every(x=>x===-0.25), "preserve stereo polarity");
}
// The final quantum contains 96 real samples and 32 samples of silence per channel.
const [tailL,tailR] = processBlock();
assert.ok(tailL.every((x,i)=>x===(i<96 ? 0.5 : 0)));
assert.ok(tailR.every((x,i)=>x===(i<96 ? -0.25 : 0)));
assert.equal(node.underruns,1);
assert.equal(node.played,2400);
assert.equal(node.lostSamples,32);
assert.equal(node.ring.byteLength,61440);
assert.equal(node.target,2880);
for (let i=0;i<1000;++i) node.port.onmessage({data:packet.buffer});
assert.ok(node.queued<=node.size);
console.log("PASS: unattenuated stereo PCM, silent underrun padding, microphone samples, no local echo, bounded buffering");

// Real transfers detach the sender's buffer. Check the packet boundary, sign,
// clipping, and output silence with variable-size quanta in microphone-only mode.
{
  const capture = new Worklet({processorOptions:{mic:true,speaker:false}});
  assert.equal(capture.ring,null);
  const packets = [];
  capture.port.postMessage = (data,transfer) => {
    if (data.byteLength) packets.push(new DataView(structuredClone(data,{transfer})));
  };
  const samples = Float32Array.from({length:1440},(_,i)=>1.25*Math.sin(2*Math.PI*i/97));
  let offset = 0;
  for (const n of [128,352,17,943]) {
    const out = [new Float32Array(n).fill(1),new Float32Array(n).fill(1)];
    capture.process([[samples.subarray(offset,offset+n)]],[out]);
    assert.ok(out.every(channel=>channel.every(x=>x===0)));
    offset += n;
  }
  assert.equal(packets.length,3);
  for (const [index,view] of packets.entries()) {
    assert.equal(view.byteLength,961);
    assert.equal(view.getUint8(0),4);
    for (let i=0;i<480;i++) {
      const sample = Math.max(-1,Math.min(1,samples[480*index+i]));
      assert.equal(view.getInt16(1+2*i,true),Math.round(sample*32767)||0);
    }
  }
}

// Without a microphone sink, report peaks without sending raw samples.
{
  const w = new Worklet({processorOptions:{mic:true,meterOnly:true,speaker:false}});
  const reports=[];
  w.port.postMessage=data=>reports.push(data);
  const signal = new Float32Array(128).fill(-.625);
  for(let i=0;i<375;i++) w.process([[signal]],[[new Float32Array(128),new Float32Array(128)]]);
  assert.ok(reports.length>=3 && reports.length<=4);
  assert.ok(reports.every(r=>!r.byteLength && r.level===.625));
  assert.equal(w.micBlock,null);
  assert.equal(w.ring,null);
}

// A write is always one packet, but a read can straddle the ring boundary.
{
  const w = new Worklet({processorOptions:{mic:false,speaker:true,stable:false}});
  w.port.onmessage({data:new ArrayBuffer(192)});
  assert.equal(w.queued,0);
  const source = Int16Array.from({length:480*2*65},(_,i)=>i*31-32768);
  let sent = 0;
  const feed = () => {
    w.port.onmessage({data:source.slice(sent*2,(sent+480)*2).buffer});
    sent += 480;
  };
  for(let i=0;i<64;i++) {
    while(sent-w.played<1920) feed();
    const left=new Float32Array(397),right=new Float32Array(397);
    const start = 2*w.played;
    w.process([[]],[[left,right]]);
    for(let j=0;j<397;j++) {
      assert.equal(left[j],source[start+2*j]/32768);
      assert.equal(right[j],source[start+2*j+1]/32768);
    }
  }
  assert.equal(w.underruns+w.overruns,0);
}
console.log("PASS: microphone packet transfer, clipping, split reads and exact stereo PCM");

// Simulate three minutes per direction at a 1000 ppm differential, with
// deterministic packet jitter. No hardware or accelerated wall clock needed.
for (const drift of [-0.001, 0, 0.001]) {
  const w = new Worklet({processorOptions:{mic:false,speaker:true,stable:true,camera:true}});
  const tone = new Int16Array(960);
  for (let i=0; i<480; i++) {
    tone[2*i] = Math.round(16384*Math.sin(2*Math.PI*1000*i/48000));
    tone[2*i+1] = -tone[2*i];
  }
  let credit = 0, energy = 0, count = 0, maxTrim = 0;
  const a = new Float32Array(128), b = new Float32Array(128);
  for (let n=0; n<67500; ++n) {
    credit += 128 * (1+drift);
    if (n%45>2) while (credit>=480) {
      w.port.onmessage({data:tone.buffer});
      credit -= 480;
    }
    w.process([[]],[[a,b]]);
    maxTrim = Math.max(maxTrim, Math.abs(w.trim));
    if (n>1000) {
      for (let i=0; i<a.length; ++i) {
        assert.ok(Math.abs(a[i]+b[i])<1e-6);
        energy += a[i]*a[i];
        count++;
      }
    }
  }
  assert.equal(w.underruns,0);
  assert.equal(w.overruns,0);
  assert.ok(Math.abs(w.queued-w.target)<2000);
  assert.ok(Math.abs(energy/count-.125)<.001);
  assert.ok(maxTrim <= .005);
  if (drift === 0) assert.equal(maxTrim,0);
  console.log("PASS: clock",drift,"peak correction",maxTrim,"end queue",w.queued);
}

// Optional comparison with a trusted local previous version of web/audio.js.
// This measures the processor code only, excluding browser transport and audio I/O.
if (process.argv[2] === "--bench") {
  const versions = [loadWorklet(process.argv[3]),Worklet];
  const source = Float32Array.from({length:128},(_,i)=>Math.sin(2*Math.PI*750*i/48000));
  const stereo = Int16Array.from({length:960},(_,i)=>Math.round(16000*Math.sin(i*2*Math.PI/96)));
  const message = {data:stereo.buffer};
  function measure(Processor,mode) {
    const mic = mode==="mic"||mode==="duplex", speaker = mode!=="mic";
    const w = new Processor({processorOptions:{mic,speaker,stable:true,camera:false}});
    let packets=0, credit=0;
    w.port.postMessage = data => { if(data.byteLength) packets++; };
    const inputs = mic?[[source]]:[[]], outputs = [[new Float32Array(128),new Float32Array(128)]];
    const step = mode==="drift" ? 128*1.003 : 128;
    const start = performance.now();
    for(let i=0;i<7500;i++) {
      credit += step;
      if(speaker && credit>=480) { w.port.onmessage(message); credit-=480; }
      w.process(inputs,outputs);
    }
    const time = (performance.now()-start)*1000/7500;
    assert.equal(packets,mic?2000:0);
    assert.equal(w.underruns+w.overruns,0);
    return time;
  }
  for (const mode of ["speaker","mic","duplex","drift"]) {
    const samples=[[],[]];
    for(let r=0;r<9;r++) {
      for(const j of [r%2,1-r%2]) {
        const elapsed=measure(versions[j],mode);
        if(r>=2) samples[j].push(elapsed);
      }
    }
    const [a,b]=samples.map(times=>times.sort((x,y)=>x-y)[3]);
    console.log(mode,"median microseconds/128 frames",a.toFixed(3),"->",b.toFixed(3));
  }
}
