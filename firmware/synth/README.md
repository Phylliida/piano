# The instrument

A synthesiser for this keyboard, so that one day it can be played without a
computer: sixteen voices of six-operator FM, in the terms of Yamaha's DX7,
and it reads the DX7's voice files. It is meant for a sound module that
does not exist yet, not even as a drawing: a second kind of hub with a chip
for sound, an audio output and a display. What is here is the part that can
be written before there is a board, the part that turns keys into samples.

**It runs on a PC and nowhere else.** Nothing here is in the tile's or the
hub's program, and `make tile` and `make hub` do not look at this
directory. The first four pieces under "Hear it" have been listened to
(2026-11-29): they sounded good, no click or pop was heard in any of them,
and SWELL opens far enough under a key. The fifth, `reed.wav`, and the
voices read from a DX7 file had been listened to by nobody when this was
written (2026-11-30). Beyond that, what is said below about how it sounds
was measured, not judged by ear.

```
fm.h, fm.c       one voice: six sine oscillators, their envelopes, the 32 algorithms,
                 keyboard level scaling, the pitch envelope; and the LFO
synth.h, synth.c the instrument: voices given to keys, taken away again, the output
patches.c        five patches of our own
syx.h, syx.c     DX7 voice files (.syx) read into patches
LICENSE-Apache-2.0.txt   for five tables in fm.c ("Where its numbers come from")
```

and around it

```
tests/test_synth.c      its tests; part of `make test`
tests/test_syx.c        the tests of syx.c; part of `make test`
tests/synthsim.c        plays a score, a text file, into a WAV file
tools/synth_demo.py     writes five scores and has them played
tools/synth_bank.py     has every voice of a DX7 voice file played
tests/synthbench.c      measures what a voice costs
tests/arm/              what synthbench needs to run as a Cortex-M4F or -M7 in QEMU
tests/test_synthsim.py  tests for synthsim and the two tools; part of `make test-tools`
```

## Hear it

```
make synth-demo
pw-play build/synth/tine.wav         (or aplay, or any player)
```

makes five files in `build/synth/`, each with its score beside it:

| file | patch | what happens | what to listen for |
|---|---|---|---|
| `tine.wav` | TINE EP | one chord struck five times, harder each time, then five bars | a harder strike is brighter, not only louder |
| `swell.wav` | SWELL | a chord is held; each key in turn is pressed further down and let up, then all together | the note of the key that is pressed opens up; nothing jumps or clicks |
| `tunings.wav` | SINES | the same four chords with the octave in 12 equal steps, in 19, in 31, then with pure intervals | the wavering inside a held chord. The first chord's third beats five times a second in 12, under three times in 19, once in three seconds in 31, and stands still when pure |
| `crowd.wav` | SINES | forty keys go down and stay down | from the seventeenth on, each new note takes the oldest one's voice, and that does not click |
| `reed.wav` | REED | a tune, one note at a time; then one figure from the low keys to the high ones; then two keys are held and pressed further down, one after the other and together | every note comes up to its pitch from just under it; a third of a second into a note that lasts, a vibrato begins to come; the low keys are reedy and the high ones nearly pure; pressure opens a note |

A score is a time and what happens then, one event a line; the top of
`tests/synthsim.c` has the whole of it:

```
0.0   patch SWELL
0.5   on 7 60.0 100        key 7 down: note 60.0, velocity 100
0.9   press 7 0.6          key 7 is 0.6 of the way further down
1.5   off 7
```

```
build/host/synthsim out.wav < score.txt
build/host/synthsim -l               the patches there are
build/host/synthsim -s REED          one patch's numbers
```

Change a score in `build/synth/` and play it again; `make synth-demo`
writes them anew. To try a patch, change `patches.c` and do the same.

There is no way yet to play it from the keyboard as the keys move. That
needs a small program that reads the hub's console (`depth on`, as
`tools/monitor.py` does) and gives what it reads to the instrument, and a
keyboard to try it with.

### DX7 voices

The sounds people have made for the DX7 are kept in voice files (`.syx`),
32 voices to a file or one, and there are thousands of them. Given one,

```
make synth-bank BANK=path/to/voices.syx
```

plays every voice in it into a file of its own,
`build/synth/voices/00_NAME.wav` and so on, twelve seconds each and the
same for all, so that one voice can be told from another: middle C struck
softly, harder and hard; C and G in turn through four octaves; and a chord
held for three and a half seconds and let go, long enough for a slow
vibrato to come in. The score is beside each file here too.

```
python3 tools/synth_bank.py build/host/synthsim voices.syx build/synth 10 "E.PIANO 1"
                                     only these voices, by number or by name
build/host/synthsim -b voices.syx -l             the voices in the file
build/host/synthsim -b voices.syx -s 10          one voice's numbers
build/host/synthsim -b voices.syx out.wav < score.txt
                                     a score played with them: `patch 10`, `patch E.PIANO 1`
```

**No voice file comes with this repository.** The voices are other
people's work, Yamaha's own among them, and not ours to hand on; git is
told to ignore `*.syx` so that none gets in by accident. A file is not
trusted either: `syx.c` reads nothing beyond its length and brings every
number into its range, and a wrong checksum is reported and the voices
taken as they are.

A voice from a file is struck harder or softer as the keys are, but does
nothing when a key is pressed further down: a DX7 voice has no number for
that (`press`, below, is ours).

## What it does

A note is a number: 69.0 is 440 Hz and a semitone is 1.0, with any
fraction. The instrument knows nothing of tunings; whoever calls it works
out each key's note, the way `core/notes.c` does for MIDI, and 19 or 31
steps to the octave are no more work than 12.

A key gives three things, and the keys of this keyboard have all three:

- **the note begins** (`synth_note_on`), with a velocity of 0..127;
- **how far down the key is held after that** (`synth_pressure`, 0..1),
  for as long as the note lasts and for each key by itself;
- **the note ends** (`synth_note_off`).

A patch is a DX7 voice, every number of it. For each of six operators:
four rates and four levels of the envelope, output level, velocity
sensitivity, rate scaling, ratio or fixed frequency, detune, keyboard
level scaling and how much of the LFO its level takes. For the voice: an
algorithm of the 32, the feedback, key sync, transpose, the pitch envelope
and the LFO. One number is not the DX7's: each operator's `press`, which
is what full pressure adds to its output level. On a modulator that makes
the note brighter, on a carrier louder.

- **Keyboard level scaling** changes an operator's output level with how
  far the key is from a break point: a depth and one of four curves for
  the keys below it, and for those above. On a modulator that is a sound
  that is brighter at one end of the keyboard than at the other.
- **The pitch envelope** is four rates and four levels like an operator's,
  but what they move is the pitch of the note, up to four octaves either
  way. A note begins at the last level, goes to the first three while the
  key is down and back to the last when it is up.
- **The LFO** is a slow wave, one of six shapes, from a cycle in sixteen
  seconds to 49 cycles a second. It moves the pitch of all the operators
  (vibrato) and the level of those that are set to take it (tremolo on a
  carrier, a wavering brightness on a modulator). With a delay it stays
  away for a while after a key goes down and then comes gradually. There
  is **one LFO for all the notes**, as on a DX7, not one for each: every
  key that goes down sends a delayed LFO away again, for the notes that
  are already held too.

There are sixteen voices (`SYNTH_VOICES`). When all are busy and another
key goes down, a voice is taken away: the quietest whose key is already up;
else one that is still held but has died away; else the oldest. It is faded
out over 4 ms and the new note begins in its place after that. A change of
patch fades out what sounds in the same way first. However many notes
sound, the output stays inside -1..1: above three quarters it is rounded
off, not cut off.

Sound is made 32 samples at a time, and what a call changes is heard from
the next 32 on: at 48000 samples a second that is two thirds of a
millisecond. Single-precision floats, no memory allocated, nothing but
table look-ups, multiplications and additions in the loop.

## What it leaves out of a DX7

Everything a DX7 has that is not in a voice. Its wheels for pitch bend and
modulation, the breath and foot controllers and aftertouch are set for the
whole instrument, as are glide from one note to the next and playing one
note at a time; none of that is here. A note keeps the pitch its key gives
it, moved only by the patch's own pitch envelope and LFO.

The DX7's coarseness is not imitated. Its envelopes move in steps and its
output passes through a twelve-bit converter, and some of what people like
in its sound is said to be that. Here everything is floats and a level
changes in a straight line.

Both channels carry the same signal, and there are no effects: no chorus,
no reverb, no delay.

## Where its numbers come from

What makes it behave like a DX7 (how an output level becomes a loudness,
how fast an envelope's rate is, the velocity curve, what each algorithm
connects) is taken from public descriptions of the instrument. The most
thorough is Google's
[music-synthesizer-for-android](https://github.com/google/music-synthesizer-for-android)
(Copyright 2012 Google Inc., Apache License 2.0), the engine inside Dexed.
Five small tables of the DX7's numbers in `fm.c` are that project's, as it
has them: output levels under 20, the velocity curve, the pitch envelope's
levels and its rates, and the pitch's sensitivities to the LFO. The
envelope follows its arithmetic, and where each number stands in a voice
file was taken from how it reads one. The code is written anew, in floats
where that one uses fixed point. Its licence is `LICENSE-Apache-2.0.txt`
in this directory. The rest of the repository is MIT, and so is everything
else here.

Keyboard level scaling, the pitch envelope and the LFO are worked out the
way the DX7's own program does them, which
[ajxs's annotated disassembly](https://github.com/ajxs/yamaha_dx7_rom_disassembly)
of that program makes readable. What is taken from there is how the
instrument calculates; none of its text and none of its tables is here.
Nothing is taken from Dexed itself or from hexter, which are GPL.

Where this is known to differ from a DX7, or is a guess:

- **The timer.** The DX7 moves its LFO and its pitch envelope on a timer.
  From how its program sets that timer it is taken as 371 ticks a second
  here; music-synthesizer-for-android's constants come to 384. So LFO
  speeds and pitch envelope times may be a few per cent off, one way or
  the other.
- **How much of the LFO an operator's level takes** at sensitivities 1
  and 2 is the sound chip's doing, not the program's, and is a guess: a
  quarter and a half of the full effect, counted in dB. Sensitivity 3,
  all of it, follows the program.
- **Which operators the pitch reaches.** The LFO moves all six; the pitch
  envelope moves those that follow the key and leaves those at a fixed
  frequency alone. That is how other emulations have it; it was not
  checked on a DX7.
- **The two curves of level scaling** are formulas, not the DX7's tables.
  They differ from those by at most one step of the level, 0.75 dB.
- **How often things move.** The LFO and the pitch envelope are moved
  once for every 32 samples, 1500 times a second, where the DX7 moves
  them 371 and 185 times: the same course, in finer steps.
- **The depth of modulation** (a modulator at output level 99 moves its
  carrier's phase two cycles either way, and half as far for every 8
  less) and of feedback (a cycle at 7) are the commonly given figures,
  and the tests hold the code to them; whether they are the DX7's own to
  the last decibel has not been checked.

**None of it has been compared with a DX7, or with an emulation of one,**
sample for sample or by ear. What has been done: the reader was tried on
the DX7's first factory cartridge (not in this repository). Its 32 names
came out, E.PIANO 1 and BRASS 1 came out with the algorithm and feedback
those voices are known to have, and each voice's loudness over its twelve
seconds is what its name promises: the marimba is gone in half a second,
the pianos die away, the strings come slowly and ring on after the keys
are up, the organ holds. That shows the numbers are read from the right
places and the envelopes are roughly right. It does not show that a voice
sounds as it does on a DX7.

## What it costs

```
make synth-bench                     on this PC: a time
make synth-bench-arm CROSS=...       as a Cortex-M4F and a Cortex-M7 in QEMU: instructions
```

hold sixteen notes and measure the work for one voice's one sample, which
a chip must afford 48000 times a second for every note that sounds.
Measured on 2026-11-30 (gcc 14.3, `-O2`, hardware floating point):

| | Cortex-M4F, instructions | Cortex-M7, instructions | PC, ns |
|---|---|---|---|
| TINE EP | 174.7 | 167.7 | 16 |
| SWELL | 174.0 | 166.5 | 22 |
| SINES | 156.0 | 143.0 | 12 |
| SINE (five operators silent) | 50.2 | 38.8 | 4 |
| REED | 178.6 | 171.1 | 22 |
| all six operators at full level, feedback 7: least | 173.5 | 159.6 | 21 |
| the same: most (algorithm 4) | 185.2 | 179.5 | 37 |

On the PC that is about a thousand voices on one core. Level scaling costs
nothing while a note sounds. The pitch envelope and the LFO are worked out
once for 32 samples, and with them a voice's sample takes about two
instructions more than it did without.

The ARM numbers are **instructions, not time**: QEMU runs what a Cortex-M
runs but does not know how long the real one takes over it. For a guess, a
Cortex-M4 needs about one and a half cycles of its clock for an
instruction of this kind and a Cortex-M7 a little under one. With those
rules of thumb:

| chip | cycles for a sample at 48 kHz | a voice takes | voices, if sound may have two thirds of the chip |
|---|---|---|---|
| AT32F405, the tile's and the hub's (Cortex-M4F, 216 MHz) | 4500 | about 270 cycles, 6 % | about 11 |
| a Cortex-M7 at 480 MHz (STM32H743, H750) | 10000 | 115 to 170 cycles, 1.2 to 1.7 % | 40 to 55 |

So the hub's chip could just carry a dozen voices and nothing beside them,
and has 102 KB of RAM, where one second of delay in stereo is 192 KB. A
Cortex-M7 carries several dozen voices and leaves room for effects. Only a
real chip can say what the true numbers are.

Nothing has been done yet to make the loop faster than its first plain
form.

## How it is tested

`tests/test_synth.c` (42 tests, in `make test`, with the address and
undefined-behaviour sanitizers): the sine table and the gain against libm;
every algorithm's wiring against a table written out by hand; pitch to a
hundredth of a cent, for notes between a piano's keys, for ratios, fixed
frequencies, detune and other sample rates; the envelope's times and
levels; one modulator's sidebands, and feedback's, against the Bessel
functions that FM theory gives; velocity and pressure; level scaling at
keys, break points, depths and curves whose answer was worked out by hand;
the pitch envelope followed block by block through its stages, and a
glide's cycles counted; the LFO against the DX7's whole-number arithmetic
written out, tick for tick, with its speeds, delay, waves and depths;
and for the instrument, who loses a voice when there are too many notes,
that taking one away is a straight fade and not a cut, that a key that goes
up at once is still heard, that a change of patch does not click, that the
output never passes one, and that the samples are the same however many
are asked for at a time.

`tests/test_syx.c` (10 tests, the same way): every number of a voice read
from where it stands, in both kinds of file; several lots in one file;
files that end early, have a wrong checksum or none; and 3000 files of
changed and of random bytes, each read from a buffer of exactly its
length, so that a byte read beyond it stops the test.

The tests were themselves tried. Deliberate mistakes were put into the
code one at a time, to see that each makes a test fail: 20 into `synth.c`,
33 into the pitch envelope, 76 into the LFO, 90 into `syx.c`, 37 into
`synth_bank.py`. Where one got through, a test was added that catches it;
two of those in `syx.c` changed nothing that can be seen from outside.

`tests/test_synthsim.py` (28 tests, in `make test-tools`) has synthsim
read scores and voice files, right ones and wrong ones, and looks at the
files that come out of it and of the two tools.

## Not yet

- Playing it from the keyboard as the keys move (above).
- A comparison with an emulation of the DX7: the same voice and the same
  notes through music-synthesizer-for-android and through this, and the
  two laid side by side. That would settle most of what is marked as
  unchecked above.
- What a DX7 has outside its voices (pitch bend, glide), and a way for a
  voice from a file to answer a key that is pressed further down.
- Two channels that differ, and effects.
- A faster loop, when there is a chip to measure it on.
- The module: its chip, its audio output, its display and knobs.
