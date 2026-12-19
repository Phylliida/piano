// pianotool's sound without a browser, for tests/test_sound.py: what is in
// pianotool/sound.js, and sound.wasm, in node.
//
//   node tests/sound_node.js score sound.js sound.wasm RATE out.raw [CHUNK] < score
//       plays a score as tests/synthsim.c does (a time, then a line; at the
//       end every key goes up and the sound dies away) and writes the
//       samples: 16 bits each, the low byte first, one channel. CHUNK is
//       how many samples are asked for at once, 256 as synthsim has it.
//   node tests/sound_node.js lines sound.js sound.wasm RATE < lines.json
//       says what each line of a JSON list is taken for: null, or what is
//       wrong with it; and after them the patches' names, and what the
//       program needs of a page and gives it
//   node tests/sound_node.js worklet sound.js sound.wasm RATE out.raw < steps.json
//       is to the script what a browser's audio thread is: the script's
//       processor is made, and the steps, a JSON list, happen to it one
//       after the other:
//         {"say": TEXT}                    the page sends this
//         {"run": N, "channels": C, "size": S}
//                                          N times, S samples of C channels are wanted
//       The answer is a JSON list with one entry for each: what the
//       processor has sent to the page since the step before, and for a
//       "run" whether process() said every time to go on, and whether the
//       channels all got the same. The samples of the first channel go to
//       out.raw. Before the steps' answers comes what was sent as it began.
//   node tests/sound_node.js worker sound.js sound.wasm RATE < steps.json
//       is to the script what a page is that starts it as a worker, and
//       what pianotool is to that one. The steps, a JSON list, happen one
//       after the other:
//         {"page": MESSAGE}    the page sends this. A "port" in it that is
//                              true is a port, a new one
//         {"stream": WHAT}     pianotool says this, to what listened last
//         {"lost": true}       and is heard no more
//       The answer is a JSON list with one entry for each: "ports", for
//       every port there is what it got since the step before; "page",
//       what the page was sent; and "asked", for every time pianotool was
//       asked for what it says, what was asked for and whether that still
//       listens.
"use strict";

const fs = require("fs"), vm = require("vm");

const [mode, script, wasm, rate, out, chunk] = process.argv.slice(2);
const bytes = fs.readFileSync(wasm);
const source = fs.readFileSync(script, "utf8");
const given = fs.readFileSync(0, "utf8");
const parts = [];
let frames = 0;

// lrintf(): to the nearest whole number, and of two as near the even one.
function nearest(x) {
  const down = Math.floor(x), over = x - down;
  return over > 0.5 || (over === 0.5 && down % 2 !== 0) ? down + 1 : down;
}

// llround(), of what is not below 0.
function rounded(x) {
  const down = Math.floor(x);
  return x - down >= 0.5 ? down + 1 : down;
}

// The samples as tests/synthsim.c writes them.
function keep(samples) {
  const raw = Buffer.alloc(2 * samples.length);
  for (let i = 0; i < samples.length; i++)
    raw.writeInt16LE(nearest(Math.fround(samples[i] * 32767)), 2 * i);
  parts.push(raw);
  frames += samples.length;
}

if (mode === "worklet") {
  let made = null, sent = [];
  class AudioWorkletProcessor {
    constructor() {
      this.port = {onmessage: null, postMessage(message) {
        const {take} = message;
        sent.push(take ? {take: {rate: take.rate, frames: take.samples.length}} : message);
      }};
    }
  }
  vm.runInNewContext(source, {
    WebAssembly, Float32Array, Uint8Array, AudioWorkletProcessor, sampleRate: Number(rate),
    registerProcessor(name, processor) { made = {name, processor}; },
  });
  const it = new made.processor({processorOptions: {wasm: bytes}});
  const answers = [{name: made.name, sent}];
  for (const step of JSON.parse(given)) {
    const answer = {};
    sent = [];
    if (step.say !== undefined) {
      it.port.onmessage({data: step.say});
    } else {
      answer.on = true;
      answer.same = true;
      for (let n = 0; n < step.run; n++) {
        const channels = [];
        for (let c = 0; c < step.channels; c++) channels.push(new Float32Array(step.size));
        if (it.process([], [channels], {}) !== true) answer.on = false;
        for (const channel of channels)
          if (!channel.every((s, i) => s === channels[0][i])) answer.same = false;
        if (channels.length) keep(channels[0]);
      }
    }
    answer.sent = sent;
    answers.push(answer);
  }
  fs.writeFileSync(out, Buffer.concat(parts));
  process.stdout.write(JSON.stringify(answers));
  process.exit(0);
}

if (mode === "worker") {
  let page = [];
  const ports = [], asked = [];
  class EventSource {
    constructor(what) {
      this.what = what;
      this.open = true;
      asked.push(this);
    }
    close() { this.open = false; }
  }
  const self = {postMessage(message) { page.push(message); }};
  vm.runInNewContext(source, {self, EventSource, importScripts() {}});
  const answers = [];
  for (const step of JSON.parse(given)) {
    const last = asked[asked.length - 1];
    page = [];
    for (const port of ports) port.got = [];
    if (step.page) {
      const message = {...step.page};
      if (message.port === true) {
        message.port = {got: [], postMessage(text) { this.got.push(text); }};
        ports.push(message.port);
      }
      self.onmessage({data: message});
    } else if (step.stream) {
      last.onmessage({data: JSON.stringify(step.stream)});
    } else {
      last.onerror({});
    }
    answers.push({
      ports: ports.map(port => port.got),
      page,
      asked: asked.map(one => [one.what, one.open]),
    });
  }
  process.stdout.write(JSON.stringify(answers));
  process.exit(0);
}

const Sound = vm.runInNewContext(source + "\nSound;", {WebAssembly, Float32Array, Uint8Array});
const sound = new Sound(bytes, Number(rate));

if (mode === "lines") {
  const module = new WebAssembly.Module(bytes);
  process.stdout.write(JSON.stringify({
    lines: JSON.parse(given).map(line => sound.line(line)),
    names: sound.names,
    needs: WebAssembly.Module.imports(module).map(e => e.name),
    gives: WebAssembly.Module.exports(module).map(e => e.name),
  }));
  process.exit(0);
}

const CHUNK = Number(chunk || 256);

function play(n) {
  while (n > 0) {
    const samples = new Float32Array(Math.min(n, CHUNK));
    sound.render(samples);
    keep(samples);
    n -= samples.length;
  }
}

function die(why, line) {
  process.stderr.write("line " + line + ": " + why + "\n");
  process.exit(1);
}

let last = 0;
given.split("\n").forEach((text, at) => {
  const line = text.replace(/#.*$/, "");
  const cut = /^\s*(\S+)\s+(.*)$/.exec(line);
  if (!cut) {
    if (line.trim() !== "") die("a time, then what happens", at + 1);
    return;
  }
  const t = Number(cut[1]);
  if (!(t >= last) || t > 3600) die("the times must not go backwards (nor past an hour)", at + 1);
  last = t;
  play(rounded(t * Number(rate)) - frames);
  const wrong = sound.line(cut[2]);
  if (wrong) die(wrong, at + 1);
});

sound.line("alloff");
for (const limit = frames + rounded(30 * Number(rate)); sound.active() && frames < limit; )
  play(CHUNK);
play(rounded(0.05 * Number(rate)));
fs.writeFileSync(out, Buffer.concat(parts));
