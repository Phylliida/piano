// The page's sound. This runs where a browser makes sound (an audio
// worklet), sample for sample with the loudspeaker, and so does the
// instrument: sound.wasm, which is synth/ as the Makefile builds it for a
// browser (pianotool/sound/). Nothing that the network or the page is busy
// with is between the two. What comes here from the page are lines, the
// ones that tests/synthsim.c -p takes:
//
//   on KEY NOTE [VELOCITY]   off KEY   press KEY PRESSURE   alloff
//   patch NAME-OR-NUMBER   volume X   match X   base NOTE
//   tuning none   tuning equal STEPS [CENTS]   tuning notes CENTS ...
//
// and what goes back are {level: PEAK} twenty times a second, and {wrong:
// WHY, line: LINE} for a line that is not one.
// The page may hand on a port ({port: PORT}) for lines to come over as well.
//
// The page starts this file a second time, as a worker: the end of it is
// what listens to pianotool for the lines, and has the other end of that
// port.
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
      if (words[0] === "notes") {               // each in cents above the first
        const of = words.slice(1), at = c.notes(of.length);
        if (at && of.every(w => NUMBER.test(w))) {
          new Float32Array(c.memory.buffer, at, of.length).set(of.map(Number));
          if (c.tuning_notes(of.length)) return null;
        }
        return "tuning notes: 1 to 256 of them, each in cents above the first, and the " +
          "last of them the period";
      }
      return "tuning: equal and how many steps, notes and their cents, or none";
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

// The click, count-in, capture and playback all count the samples the
// worklet renders. A take contains only the live instrument's output.
// Each frame uses one float in the worklet and one in the page's copy.
const LOOP_FRAMES_MAX = (64 * 1024 * 1024) / (2 * Float32Array.BYTES_PER_ELEMENT);

// The first beat of each group after the downbeat, or null for a bad grouping.
function groupStarts(text, beats) {
  const starts = new Set();
  if (text.trim() === "") return starts;
  let at = 0;
  for (const part of text.split("+")) {
    if (!/^\d+$/.test(part.trim()) || +part < 1) return null;
    if (at !== 0) starts.add(at);
    at += +part;
    if (at > beats) return null;
  }
  return at === beats ? starts : null;
}

class Practice {
  constructor(rate, tell) {
    this.rate = rate;
    this.tell = tell;
    this.mode = "stopped";
    this.take = null;
    this.previous = null;
    this.capture = null;
    this.backup = null;
    this.at = 0;
    this.beats = 4;
    this.groups = new Set();
    this.click = true;
    this.edge = Math.max(1, Math.round(rate * 0.004));
    this.ticks = [1700, 1050, 1350].map((hz, i) => {
      const tick = new Float32Array(Math.round(rate * 0.025));
      for (let i = 0; i < tick.length; i++) {
        const t = i / rate;
        tick[i] = (i === 2 ? 0.105 : 0.13) * Math.sin(2 * Math.PI * hz * t) * Math.exp(-200 * t) *
          Math.min(1, t / 0.001, (tick.length - 1 - i) / (rate * 0.002));
      }
      return tick;
    });
  }

  restartClock() {
    this.at = 0;
    this.beat = 0;
    this.beatAt = 0;
    this.nextBeatAt = Math.round(this.beatFrames);
  }

  report(beat = 0, bar = 0) {
    this.tell({practice: {mode: this.mode, beat, bar, beats: this.beats,
      group: this.groups.has(beat - 1), stored: this.take !== null, undo: this.previous !== null}});
  }

  startCapture(frames) {
    const samples = new Float32Array(frames);
    this.capture = {rate: this.rate, beatFrames: this.beatFrames, beats: this.beats,
      groups: this.groups, samples};
    // Transfer the page's copy while the worklet keeps playing its own.
    this.backup = new Float32Array(frames);
  }

  finishCapture(overdub) {
    this.previous = this.take;
    this.take = this.capture;
    this.capture = null;
    this.mode = "playing";
    this.tell({take: {...this.take, samples: this.backup}, overdub}, [this.backup.buffer]);
    this.backup = null;
  }

  command({action, bpm, beats = 4, unit = 4, bars, grouping = "", click, take, previous}) {
    if (typeof click === "boolean") this.click = click;
    if (action === "restore" && take && take.rate === this.rate) {
      this.take = take;
      this.previous = previous?.rate === this.rate ? previous : null;
    }
    if (action === "stop") {
      this.mode = "stopped";
      this.capture = this.backup = null;
    }
    if (action === "clear" && this.mode === "stopped") this.take = this.previous = null;
    if (action === "play" && (this.mode === "stopped" || this.mode === "click") && this.take) {
      this.beatFrames = this.take.beatFrames;
      this.beats = this.take.beats ?? 4;
      this.groups = this.take.groups ?? new Set();
      this.restartClock();
      this.mode = "playing";
    }
    if (action === "overdub" && this.mode === "playing") {
      this.startCapture(this.take.samples.length);
      this.mode = "armed";
    }
    if (action === "cancel-overdub" && (this.mode === "armed" || this.mode === "overdubbing")) {
      this.capture = this.backup = null;
      this.mode = "playing";
    }
    if (action === "undo" && this.previous && (this.mode === "stopped" || this.mode === "playing")) {
      this.take = this.previous;
      this.previous = null;
      this.tell({undone: true});
    }
    if ((action === "start" || action === "record") &&
        (this.mode === "stopped" || this.mode === "click")) {
      const record = action === "record";
      if (record && this.take) return;
      if (!Number.isInteger(bpm) || bpm < 40 || bpm > 240 ||
          !Number.isSafeInteger(beats) || beats < 1 || ![1, 2, 4, 8, 16, 32, 64].includes(unit) ||
          (record && (!Number.isSafeInteger(bars) || bars < 1))) {
        this.tell({practiceError: "Enter a valid tempo, time signature and loop length."});
        return;
      }
      const groups = groupStarts(grouping, beats);
      if (!groups) {
        this.tell({practiceError: `Beat groups must add up to ${beats}. Use + between groups.`});
        return;
      }
      // Tempo counts quarter notes. The time signature sets the click's note value.
      const beatFrames = this.rate * 60 * 4 / (bpm * unit);
      const barFrames = beatFrames * beats;
      const frames = record ? Math.round(barFrames * bars) : 0;
      if (frames > LOOP_FRAMES_MAX) {
        const barsMax = Math.floor(LOOP_FRAMES_MAX / barFrames);
        const limit = `${barsMax} ${barsMax === 1 ? "bar" : "bars"}`;
        this.tell({practiceError: barsMax === 0
          ? "One bar exceeds the recording buffer at this tempo and time signature."
          : `At this tempo and time signature, the loop can be up to ${limit}.`});
        return;
      }
      this.beatFrames = beatFrames;
      this.beats = beats;
      this.groups = groups;
      this.restartClock();
      this.mode = "click";
      if (record) {
        this.countInFrames = Math.round(barFrames);
        this.startCapture(frames);
        this.mode = "count-in";
      }
    }
    if (action !== "click") this.report();
  }

  mix(samples) {
    if (this.mode === "stopped") return;
    let dryPeak = 0;
    for (let i = 0; i < samples.length; i++, this.at++) {
      if (this.mode === "count-in" && this.at === this.countInFrames) {
        this.restartClock();
        this.mode = "recording";
      }
      if (this.mode === "recording" && this.at === this.capture.samples.length) {
        this.finishCapture(false);
        this.restartClock();
      }
      if (this.take && this.mode !== "click" && this.at === this.take.samples.length) {
        if (this.mode === "armed") this.mode = "overdubbing";
        else if (this.mode === "overdubbing") this.finishCapture(true);
        this.restartClock();
      }
      // Round each beat's position from the start so fractional frames do not accumulate.
      if (this.at === this.nextBeatAt) {
        this.beat++;
        this.beatAt = this.nextBeatAt;
        this.nextBeatAt = Math.round((this.beat + 1) * this.beatFrames);
      }
      const inBeat = this.at - this.beatAt;
      const inBar = this.beat % this.beats;
      if (inBeat === 0) this.report(inBar + 1, Math.floor(this.beat / this.beats) + 1);

      let sample = samples[i];
      dryPeak = Math.max(dryPeak, Math.abs(sample));
      if (this.mode === "recording" || this.mode === "overdubbing") {
        const captured = this.mode === "recording" ? sample
          : Math.max(-1, Math.min(1, sample + this.take.samples[this.at]));
        this.capture.samples[this.at] = captured;
        this.backup[this.at] = captured;
      }
      if (this.take && this.mode !== "click") {
        const loop = this.take.samples;
        const fade = Math.min(1, this.at / this.edge, (loop.length - 1 - this.at) / this.edge);
        sample = 0.58 * (sample + fade * loop[this.at]);
      }
      if (this.click || this.mode === "count-in" || this.mode === "click") {
        const tick = this.ticks[inBar === 0 ? 0 : this.groups.has(inBar) ? 2 : 1];
        if (inBeat < tick.length) sample += tick[inBeat];
      }
      samples[i] = Math.max(-1, Math.min(1, sample));
    }
    return dryPeak;
  }
}

if (typeof registerProcessor === "function") {
  registerProcessor("piano-sound", class extends AudioWorkletProcessor {
    constructor(options) {
      super();
      this.sound = new Sound(options.processorOptions.wasm, sampleRate);
      this.peak = 0;
      this.dryPeak = 0;
      this.since = 0;
      this.practice = new Practice(sampleRate,
        (message, transfer = []) => this.port.postMessage(message, transfer));
      const take = message => {
        if (message.data && message.data.port) {
          message.data.port.onmessage = take;
          return;
        }
        if (message.data && message.data.practice) {
          this.practice.command(message.data.practice);
          return;
        }
        for (const line of String(message.data).split("\n")) {
          const wrong = this.sound.line(line);
          if (wrong) this.port.postMessage({wrong, line});
        }
      };
      this.port.onmessage = take;
    }

    process(inputs, outputs) {
      const out = outputs[0];
      if (!out.length) return true;
      const samples = out[0];
      this.sound.render(samples);
      const dry = this.practice.mix(samples);
      for (let c = 1; c < out.length; c++) out[c].set(samples);
      let peak = 0;
      for (let i = 0; i < samples.length; i++) peak = Math.max(peak, Math.abs(samples[i]));
      this.peak = Math.max(this.peak, peak);
      this.dryPeak = Math.max(this.dryPeak, dry ?? peak);
      this.since += samples.length;
      if (this.since >= sampleRate / 20) {
        const levels = {level: this.peak};
        if (this.dryPeak !== this.peak) levels.dryLevel = this.dryPeak;
        this.port.postMessage(levels);
        this.peak = this.dryPeak = 0;
        this.since = 0;
      }
      return true;
    }
  });
}

// As a worker of the page: what pianotool says the keys play (GET /sound)
// comes here and goes on to the instrument over the port, from this thread
// to that one. So a note does not wait for whatever the page is busy
// drawing. The page says {listen: true} to begin, and again when there is
// a new instrument: whoever begins to listen is told how things are from
// the start. With {port: PORT} it says where the lines go, with {port:
// null} that they go nowhere. All that comes goes to the page too, as it
// came: the page shows it. When pianotool is heard no more, no note is left
// to sound on for ever (the browser then asks for it again by itself).
//
// The page has lines of its own as well, for a scale that is heard before
// it is chosen: {say: LINES} are notes of it, and they go the same way, in
// one row with pianotool's. {tried: LINES} is its tuning, which the
// instrument has for as long as it is tried, whatever pianotool says of a
// tuning meanwhile; {tried: null} ends that, and the instrument is told
// again what pianotool said last.
if (typeof importScripts === "function") {
  let source = null, port = null;
  let own = {};         // the tuning and the base, as pianotool said them last
  let tried = null;     // the lines of a tuning that the page tries, if it does
  const tell = lines => {
    if (port && lines.length) port.postMessage(lines.join("\n"));
  };
  const take = got => {
    let tuned = false;
    for (const line of got.lines || []) {
      const word = line.split(" ", 1)[0];
      if (word === "tuning" || word === "base") {
        own[word] = line;
        tuned = true;
      }
    }
    if (got.lines) tell(tried && tuned ? got.lines.concat(tried) : got.lines);
    self.postMessage(got);
  };
  self.onmessage = message => {
    const told = message.data;
    if ("port" in told) port = told.port;
    if ("tried" in told) {
      tried = told.tried;
      tell(tried || [own.tuning || "tuning none", own.base || "base 60"]);
    }
    if (told.say) tell(told.say);
    if (!told.listen) return;
    own = {};           // a new instrument has no tuning, and is told all again
    tried = null;
    if (source) source.close();
    source = new EventSource("sound");
    source.onmessage = event => take(JSON.parse(event.data));
    source.onerror = () => take({lines: ["alloff"]});
  };
}
