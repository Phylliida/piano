// The page's sound. This runs where a browser makes sound (an audio
// worklet), sample for sample with the loudspeaker, and so does the
// instrument: sound.wasm, which is synth/ as the Makefile builds it for a
// browser (pianotool/sound/). Nothing that the network or the page is busy
// with is between the two. What comes here from the page are lines, the
// ones that tests/synthsim.c -p takes:
//
//   on KEY NOTE [VELOCITY]   off KEY   press KEY PRESSURE   alloff
//   patch NAME-OR-NUMBER   volume X   match X   base NOTE
//   tuning none   tuning equal STEPS [CENTS]
//
// and what goes back are {patches: [names]} once, {level: PEAK} twenty
// times a second, and {wrong: WHY, line: LINE} for a line that is not one.
//
// tests/test_sound.py runs the class below in node, with no browser.
"use strict";

const NUMBER = /^[-+]?(\d+\.?\d*|\.\d+)(e[-+]?\d+)?$/i;

class Sound {
  // `wasm` is sound.wasm's bytes, `rate` the samples in a second.
  constructor(wasm, rate) {
    this.c = new WebAssembly.Instance(new WebAssembly.Module(wasm), {}).exports;
    if (!this.c.begin(rate))
      throw new Error("no sound can be made at " + rate + " samples a second");
    this.most = this.c.most();
    this.names = [];
    for (let n = 0; n < this.c.patches(); n++) {
      const bytes = new Uint8Array(this.c.memory.buffer);
      let name = "";
      for (let at = this.c.name(n); bytes[at]; at++) name += String.fromCharCode(bytes[at]);
      this.names.push(name);
    }
  }

  // What a line says happens, now. null, or what is wrong with the line.
  line(text) {
    const cut = /^\s*(\S+)\s*(.*?)\s*$/.exec(text.replace(/[#\n][^]*$/, ""));
    if (!cut) return null;                      // nothing on it
    const what = cut[1], rest = cut[2], c = this.c;
    const words = rest === "" ? [] : rest.split(/\s+/);
    const all = words.every(w => NUMBER.test(w));
    const n = words.map(Number);
    const count = (least, most) => all && n.length >= least && n.length <= most;

    switch (what) {
    case "on":
      return count(2, 3) && c.on(n[0], n[1], n.length > 2 ? n[2] : 100) ? null
        : "on: a key and a note, and perhaps a velocity";
    case "off":
      return count(1, 1) && c.off(n[0]) ? null : "off: a key";
    case "press":
      return count(2, 2) && c.press(n[0], n[1]) ? null : "press: a key and a pressure";
    case "alloff":
      return count(0, 0) && c.alloff() ? null : "alloff: and no more";
    case "volume":
      return count(1, 1) && c.volume(n[0]) ? null : "volume: a number";
    case "base":
      return count(1, 1) && c.base(n[0]) ? null : "base: a note";
    case "match":
      return count(1, 1) && c.match(n[0]) ? null : "match: 0 to 1";
    case "patch": {                             // a name may have spaces in it
      const at = /^\d+$/.test(rest) ? Number(rest) : this.names.indexOf(rest);
      return at >= 0 && at < this.names.length && c.patch(at) ? null : "patch: no such patch";
    }
    case "tuning":
      if (rest === "none")
        return c.tuning_none() ? null : "the tuning is not taken";
      if (words[0] === "equal") {
        const of = words.slice(1);
        return of.length >= 1 && of.length <= 2 && of.every(w => NUMBER.test(w)) &&
          c.tuning_equal(Number(of[0]), of.length > 1 ? Number(of[1]) : 1200) ? null
          : "tuning equal: 1 to 256 steps, and perhaps the period in cents";
      }
      return "tuning: equal and how many steps, or none";
    default:
      return "on, off, press, patch, volume, tuning, base, match or alloff";
    }
  }

  // The next samples: as many as `into`, a Float32Array, holds.
  render(into) {
    for (let done = 0; done < into.length; ) {
      const some = Math.min(into.length - done, this.most);
      this.c.render(some);
      into.set(new Float32Array(this.c.memory.buffer, this.c.where(), some), done);
      done += some;
    }
  }

  // How many notes still sound.
  active() { return this.c.active(); }
}

if (typeof registerProcessor === "function") {
  registerProcessor("piano-sound", class extends AudioWorkletProcessor {
    constructor(options) {
      super();
      this.sound = new Sound(options.processorOptions.wasm, sampleRate);
      this.peak = 0;
      this.since = 0;
      this.port.onmessage = message => {
        for (const line of String(message.data).split("\n")) {
          const wrong = this.sound.line(line);
          if (wrong) this.port.postMessage({wrong, line});
        }
      };
      this.port.postMessage({patches: this.sound.names});
    }

    process(inputs, outputs) {
      const out = outputs[0];
      if (!out.length) return true;
      const samples = out[0];
      this.sound.render(samples);
      for (let c = 1; c < out.length; c++) out[c].set(samples);
      for (let i = 0; i < samples.length; i++) {
        const s = samples[i] < 0 ? -samples[i] : samples[i];
        if (s > this.peak) this.peak = s;
      }
      this.since += samples.length;
      if (this.since >= sampleRate / 20) {
        this.port.postMessage({level: this.peak});
        this.peak = 0;
        this.since = 0;
      }
      return true;
    }
  });
}
