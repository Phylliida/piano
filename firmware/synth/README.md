# The instrument

A synthesiser for this keyboard, so that one day it can be played without a
computer: sixteen voices of six-operator FM, in the terms of Yamaha's DX7.
It is meant for a sound module that does not exist yet, not even as a
drawing: a second kind of hub with a chip for sound, an audio output and a
display. What is here is the part that can be written before there is a
board, the part that turns keys into samples.

**It runs on a PC and nowhere else.** Nothing here is in the tile's or the
hub's program, and `make tile` and `make hub` do not look at this
directory. The four pieces under "Hear it" have been listened to once
(2026-11-29) and sounded good. Beyond that, what is said below about how it
sounds was measured, not judged by ear.

```
fm.h, fm.c       one voice: six sine oscillators, their envelopes, the 32 algorithms
synth.h, synth.c the instrument: voices given to keys, taken away again, the output
patches.c        four patches of our own
LICENSE-Apache-2.0.txt   for two tables in fm.c ("Where its numbers come from")
```

and around it

```
tests/test_synth.c      its tests; part of `make test`
tests/synthsim.c        plays a score, a text file, into a WAV file
tools/synth_demo.py     writes four scores and has them played
tests/synthbench.c      measures what a voice costs
tests/arm/              what synthbench needs to run as a Cortex-M4F or -M7 in QEMU
tests/test_synthsim.py  tests for synthsim and synth_demo.py; part of `make test-tools`
```

## Hear it

```
make synth-demo
pw-play build/synth/tine.wav         (or aplay, or any player)
```

makes four files in `build/synth/`, each with its score beside it:

| file | patch | what happens | what to listen for |
|---|---|---|---|
| `tine.wav` | TINE EP | one chord struck five times, harder each time, then five bars | a harder strike is brighter, not only louder |
| `swell.wav` | SWELL | a chord is held; each key in turn is pressed further down and let up, then all together | the note of the key that is pressed opens up; nothing jumps or clicks |
| `tunings.wav` | SINES | the same four chords with the octave in 12 equal steps, in 19, in 31, then with pure intervals | the wavering inside a held chord. The first chord's third beats five times a second in 12, under three times in 19, once in three seconds in 31, and stands still when pure |
| `crowd.wav` | SINES | forty keys go down and stay down | from the seventeenth on, each new note takes the oldest one's voice, and that does not click |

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
build/host/synthsim -l               the patches
```

Change a score in `build/synth/` and play it again; `make synth-demo`
writes them anew. To try a patch, change `patches.c` and do the same.

There is no way yet to play it from the keyboard as the keys move. That
needs a small program that reads the hub's console (`depth on`, as
`tools/monitor.py` does) and gives what it reads to the instrument, and a
keyboard to try it with.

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

A patch is the DX7's numbers for six operators (four rates and four levels
of the envelope, output level, velocity sensitivity, rate scaling, ratio or
fixed frequency, detune), an algorithm of the 32, the feedback, key sync
and transpose. One number is not the DX7's: each operator's `press`, which
is what full pressure adds to its output level. On a modulator that makes
the note brighter, on a carrier louder.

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

The LFO (vibrato and tremolo, and each operator's sensitivity to it), the
pitch envelope and keyboard level scaling. A DX7 voice that uses none of
these should sound much as it does on a DX7; that is the intent and **it
has not been checked** against a DX7 or against an emulation of one,
sample for sample or by ear.

A note keeps the pitch it began with: there is no pitch bend and no glide.

Nothing reads a DX7 voice file (`.syx`) yet.

Both channels carry the same signal, and there are no effects: no chorus,
no reverb, no delay.

## Where its numbers come from

What makes it behave like a DX7 (how an output level becomes a loudness,
how fast an envelope's rate is, the velocity curve, what each algorithm
connects) is taken from public descriptions of the instrument. The most
thorough is Google's
[music-synthesizer-for-android](https://github.com/google/music-synthesizer-for-android)
(Copyright 2012 Google Inc., Apache License 2.0), the engine inside Dexed.
Two small tables of measured numbers in `fm.c` are that project's, as it
has them, and the envelope follows its arithmetic; the code is written
anew, in floats where that one uses fixed point. Its licence is
`LICENSE-Apache-2.0.txt` in this directory. The rest of the repository is
MIT, and so is everything else here.

The depth of modulation (a modulator at output level 99 moves its
carrier's phase two cycles either way, and half as far for every 8 less)
and of feedback (a cycle at 7) are the commonly given figures, and the
tests hold the code to them; whether they are the DX7's own to the last
decibel is part of what has not been checked.

## What it costs

```
make synth-bench                     on this PC: a time
make synth-bench-arm CROSS=...       as a Cortex-M4F and a Cortex-M7 in QEMU: instructions
```

hold sixteen notes and measure the work for one voice's one sample, which
a chip must afford 48000 times a second for every note that sounds.
Measured on 2026-11-29 (gcc 14.3, `-O2`, hardware floating point):

| | Cortex-M4F, instructions | Cortex-M7, instructions | PC, ns |
|---|---|---|---|
| TINE EP | 172.5 | 165.3 | 20 |
| SWELL | 171.8 | 164.1 | 21 |
| SINES | 153.9 | 140.8 | 12 |
| SINE (five operators silent) | 48.1 | 36.9 | 3 |
| all six operators at full level, feedback 7: least | 171.3 | 157.3 | 20 |
| the same: most (algorithm 4) | 182.9 | 177.1 | 36 |

On the PC that is about a thousand voices on one core.

The ARM numbers are **instructions, not time**: QEMU runs what a Cortex-M
runs but does not know how long the real one takes over it. For a guess, a
Cortex-M4 needs about one and a half cycles of its clock for an
instruction of this kind and a Cortex-M7 a little under one. With those
rules of thumb:

| chip | cycles for a sample at 48 kHz | a voice takes | voices, if sound may have two thirds of the chip |
|---|---|---|---|
| AT32F405, the tile's and the hub's (Cortex-M4F, 216 MHz) | 4500 | about 260 cycles, 6 % | about 11 |
| a Cortex-M7 at 480 MHz (STM32H743, H750) | 10000 | 115 to 165 cycles, 1.2 to 1.7 % | 40 to 55 |

So the hub's chip could just carry a dozen voices and nothing beside them,
and has 102 KB of RAM, where one second of delay in stereo is 192 KB. A
Cortex-M7 carries several dozen voices and leaves room for effects. Only a
real chip can say what the true numbers are.

Nothing has been done yet to make the loop faster than its first plain
form.

## How it is tested

`tests/test_synth.c` (27 tests, in `make test`, with the address and
undefined-behaviour sanitizers): the sine table and the gain against libm;
every algorithm's wiring against a table written out by hand; pitch to a
hundredth of a cent, for notes between a piano's keys, for ratios, fixed
frequencies, detune and other sample rates; the envelope's times and
levels; one modulator's sidebands, and feedback's, against the Bessel
functions that FM theory gives; velocity and pressure;
and for the instrument, who loses a voice when there are too many notes,
that taking one away is a straight fade and not a cut, that a key that goes
up at once is still heard, that a change of patch does not click, that the
output never passes one, and that the samples are the same however many
are asked for at a time.

The tests of `synth.c` were themselves tried: twenty deliberate mistakes
were put into it one at a time, and each made a test fail.

`tests/test_synthsim.py` (in `make test-tools`) has synthsim read scores,
right ones and wrong ones, and looks at the files that come out.

## Not yet

- Listening for particular things. The pieces have been heard and liked;
  nobody has yet listened closely for a click when a voice is taken away,
  or judged how far SWELL should open under a key.
- Playing it from the keyboard as the keys move (above).
- The LFO, the pitch envelope, keyboard level scaling; reading `.syx`
  files; a comparison with an emulation of the DX7.
- Two channels that differ, and effects.
- A faster loop, when there is a chip to measure it on.
- The module: its chip, its audio output, its display and knobs.
