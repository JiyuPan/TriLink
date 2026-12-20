// 48 kHz mono mic uplink, stereo speaker downlink. Never monitor the local mic.
class BridgeAudio extends AudioWorkletProcessor {
  constructor(options) {
    super();
    this.mic = options.processorOptions.mic;
    this.meterOnly = options.processorOptions.meterOnly;
    this.size = 15360;
    // A larger HD pre-roll keeps video encoder startup from starving audio.
    const opt = options.processorOptions;
    this.target = opt.stable ? (opt.hd ? 5760 : (opt.camera ? 4800 : 3360)) :
      (opt.hd ? 4320 : (this.mic ? 2400 : 1920));
    this.ceiling = this.target + 1920;
    this.matchClocks = !!opt.stable;
    this.fill = this.target;
    this.phase = this.trim = 0;
    this.lostSamples = this.overruns = 0;
    this.recovering = false;
    // Retain native PCM until rendering. Each 10 ms packet fits one of 32 slots.
    this.ring = opt.speaker === false ? null : new Int16Array(this.size * 2);
    this.read = 0;
    this.queued = 0;
    this.started = false;
    this.micBlock = null;
    this.pos = 0;
    this.count = this.played = this.underruns = this.peak = 0;
    this.port.onmessage = e => {
      if (!this.ring || e.data.byteLength !== 1920) return;
      // Reading advances read and reduces queued by the same amount, so
      // the next write stays packet-aligned even with clock correction.
      const write = (this.read + this.queued) % this.size;
      this.ring.set(new Int16Array(e.data), 2 * write);
      this.queued += 480;
      if (this.queued > this.size) {
        this.overruns++;
        this.phase = this.trim = 0;
        this.fill = this.target;
        this.read = (write + 480 + this.size - this.target) % this.size;
        this.queued = this.target;
      }
    };
  }
  render(left, right) {
    if (this.queued >= this.target) {
      this.started = true;
      this.recovering = false;
    }
    // A phone and a PC have independent audio clocks. Filter packet jitter
    // before trimming playback speed. No correction inside a 15 ms dead band.
    if (this.matchClocks && this.started) {
      this.fill += (this.queued - this.fill) * Math.min(1,left.length/28800);
      const error = this.fill - this.target;
      const out = Math.sign(error) * Math.max(0, Math.abs(error) - 720);
      this.trim = Math.max(-0.005, Math.min(0.005, out/192000));
      if (!this.trim && this.phase) {
        const rem = this.phase < .5 ? -this.phase : 1-this.phase;
        this.trim = Math.max(-.0001, Math.min(.0001, rem/left.length));
      }
    }
    const scale = 1 / 32768, ring = this.ring;
    let i = 0;
    if (this.started && !this.trim && !this.phase) {
      // At equal clock rates, process contiguous runs with one cursor update.
      const count = Math.min(this.queued, left.length);
      while (i < count) {
        let k = 2*this.read;
        const length = Math.min(count-i, this.size-this.read);
        const end = i + length;
        this.read = (this.read+length) % this.size;
        for (; i < end; i++) {
          left[i] = ring[k++] * scale;
          right[i] = ring[k++] * scale;
        }
      }
      this.queued -= count;
    } else if (this.started) {
      for (; i < left.length && this.queued; i++) {
        const k = 2*this.read;
        const t = this.phase;
        if (t && this.queued >= 3) {
          // Four-point Lagrange interpolation. Both channels share one phase.
          const prev = k ? k-2 : ring.length-2;
          const next = (k+2) % ring.length;
          const end = (k+4) % ring.length;
          const a = -t*(1-t)*(2-t)/6, b = (1+t)*(1-t)*(2-t)/2;
          const c = (1+t)*t*(2-t)/2, d = -(1+t)*t*(1-t)/6;
          left[i] = (a*ring[prev] + b*ring[k] + c*ring[next] + d*ring[end])*scale;
          right[i] = (a*ring[prev+1] + b*ring[k+1] + c*ring[next+1] + d*ring[end+1])*scale;
        } else {
          left[i] = ring[k] * scale;
          right[i] = ring[k+1] * scale;
        }
        let step = 1;
        if (this.trim || t) {
          const advance = 1 + this.trim + t;
          step = Math.min(this.queued, Math.floor(advance + 1e-9));
          this.phase = advance - step;
          if (this.phase < 1e-8 || this.phase >= 1) this.phase = 0;
        }
        this.read = (this.read + step) % this.size;
        this.queued -= step;
      }
    }
    this.played += i;
    if (i < left.length) {
      if (this.started) {
        this.underruns++;
        this.recovering = true;
        this.target = Math.min(this.ceiling, this.target + 480);
        this.phase = this.trim = 0;
        this.fill = this.target;
        this.started = false;
      }
      if (this.recovering) this.lostSamples += left.length - i;
      left.fill(0, i);
      right.fill(0, i);
    }
  }
  capture(source) {
    // Write little-endian samples directly after the one-byte packet header.
    let pos = this.pos, peak = this.peak, block = this.micBlock;
    for (let i = 0; i < source.length;) {
      if (!pos) {
        block = new Uint8Array(961);
        block[0] = 4;
      }
      const end = Math.min(source.length, i+480-pos);
      for (; i < end; ++i) {
        const v = Math.min(1, Math.max(-1, source[i]));
        peak = Math.max(peak, Math.abs(v));
        const q = Math.round(v * 32767);
        block[2*pos+1] = q;
        block[2*pos+2] = q >> 8;
        pos++;
      }
      if (pos === 480) {
        const packet = block.buffer;
        this.port.postMessage(packet, [packet]);
        pos = 0;
        block = null;
      }
    }
    this.peak = peak;
    this.pos = pos;
    this.micBlock = block;
  }
  process(inputs, outputs) {
    const left = outputs[0][0], right = outputs[0][1];
    if (this.ring) this.render(left, right);
    else { left.fill(0); right.fill(0); }
    const source = inputs[0][0];
    if (this.mic && source) {
      if (this.meterOnly) {
        let peak = this.peak;
        for (let i=0; i<source.length; ++i) peak = Math.max(peak,Math.abs(source[i]));
        this.peak = Math.min(1,peak);
      } else this.capture(source);
    }
    this.count += left.length;
    if (this.count >= 12000) {
      this.port.postMessage({played:this.played, underruns:this.underruns, lostSamples:this.lostSamples, overruns:this.overruns, level:this.peak});
      this.count = this.peak = 0;
    }
    return true;
  }
}
registerProcessor("bridge-audio", BridgeAudio);
