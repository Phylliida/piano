# The instrument

A synthesiser for this keyboard, so that one day it can be played without a
computer: sixteen voices, either of six-operator FM in the terms of
Yamaha's DX7 or of sines added up, and it reads the DX7's voice files and
Scala's scale files. A tone of sines can be made to fit the tuning that is
played in, whichever it is: its partials are moved onto pitches of that
tuning, and its chords grate less ("A sound that fits the tuning"). It is
meant for a sound module that does not exist yet, not even as a drawing:
a second kind of hub with a chip for sound, an audio output and a
display. What is here is the part that can be written before there is a
board, the part that turns keys into samples.

**It runs on a PC and nowhere else.** Nothing here is in the tile's or the
hub's program, and `make tile` and `make hub` do not look at this
directory. The first four pieces under "Hear it" have been listened to
(2026-11-29): they sounded good, no click or pop was heard in any of them,
and SWELL opens far enough under a key. So have the `fit` pieces, in 5, 7
and 13 steps and in one more tuning (2026-12-01): they sounded really
nice, each tuning with a flavour of its own, and the tone a little nasal.
Which half of a piece is the smoother one to the ear was not said, so
that a fitted chord is smoother is still a measurement and nothing more.
`reed.wav`, the voices read from a DX7 file and the patches of sines that
the `fit` pieces do not use (PLUCK, HOLLOW, BELL) had been listened to by
nobody on 2026-11-30, and nothing has been said of them since. Beyond
that, what is said below about how it sounds was measured, not judged by
ear.

```
fm.h, fm.c          one FM voice: six sine oscillators, their envelopes, the 32
                    algorithms, keyboard level scaling, the pitch envelope; and the LFO
add.h, add.c        one voice of sines: up to sixteen partials, each put where it is wanted
tuning.h, tuning.c  a tuning: the pitches it has, Scala scale files (.scl) read into
                    one, and the pitch of it that is nearest to a partial
common.h, common.c  the sine table and 2^x, for both kinds of voice
synth.h, synth.c    the instrument: voices given to keys, taken away again, the output,
                    and the tuning that the sound is fitted to
patches.c           five FM patches of our own, and five of sines
syx.h, syx.c        DX7 voice files (.syx) read into patches
LICENSE-Apache-2.0.txt   for five tables in fm.c ("Where its numbers come from")
```

and around it

```
tests/test_synth.c      the FM voice and the instrument      \
tests/test_add.c        the voice of sines                    |
tests/test_synth_add.c  patches of sines in the instrument    |
tests/test_tuning.c     tunings and the scale file reader     |  part of `make test`
tests/test_fm_tuning.c  FM patches moved to a tuning          |
tests/test_fit.c        how rough a chord is, fitted and not  |
tests/test_syx.c        the voice file reader                /
tests/synthsim.c        plays a score, a text file, into a WAV file, or lines as they come
tools/synth_demo.py     writes eight scores and has them played, or one for any tuning
tools/synth_bank.py     has every voice of a DX7 voice file played
tools/play.py           the keyboard played through synthsim and this PC's sound
tests/synthbench.c      measures what a voice costs
tests/arm/              what synthbench needs to run as a Cortex-M4F or -M7 in QEMU
tests/test_synthsim.py  tests for synthsim and the two tools  \  part of
tests/test_play.py      tests for play.py                     /  `make test-tools`
```

## Hear it

```
make synth-demo
pw-play build/synth/tine.wav         (or aplay, or any player)
```

makes eight files in `build/synth/`, each with its score beside it:

| file | patch | what happens | what to listen for |
|---|---|---|---|
| `tine.wav` | TINE EP | one chord struck five times, harder each time, then five bars | a harder strike is brighter, not only louder |
| `swell.wav` | SWELL | a chord is held; each key in turn is pressed further down and let up, then all together | the note of the key that is pressed opens up; nothing jumps or clicks |
| `tunings.wav` | SINES | the same four chords with the octave in 12 equal steps, in 19, in 31, then with pure intervals | the wavering inside a held chord. The first chord's third beats five times a second in 12, under three times in 19, once in three seconds in 31, and stands still when pure |
| `crowd.wav` | SINES | forty keys go down and stay down | from the seventeenth on, each new note takes the oldest one's voice, and that does not click |
| `reed.wav` | REED | a tune, one note at a time; then one figure from the low keys to the high ones; then two keys are held and pressed further down, one after the other and together | every note comes up to its pitch from just under it; a third of a second into a note that lasts, a vibrato begins to come; the low keys are reedy and the high ones nearly pure; pressure opens a note |
| `fit-5.wav`, `fit-7.wav`, `fit-13.wav` | PIPES, then KEYS | the octave in 5, in 7 and in 13 equal steps. Four chords are held (to 9.6 s), then the same four again with the sound fitted to the tuning (10.6 to 20.2 s); then a tune over them (21.2 to 30.8 s), and the tune again, fitted (32.0 to 41.6 s) | the same notes both times, so the pitch of nothing changes: what should change is that a held chord grates less and stands stiller. And whether the fitted tone is one you like: it is not the tone of a pipe any more |

A score is a time and what happens then, one event a line; the top of
`tests/synthsim.c` has the whole of it:

```
0.0   patch SWELL
0.5   on 7 60.0 100        key 7 down: note 60.0, velocity 100
0.9   press 7 0.6          key 7 is 0.6 of the way further down
1.5   off 7
```

and to play in a tuning, with the sound fitted to it or not:

```
0.0   tuning equal 13      the octave in 13 equal steps
0.0   base 48              note 0 of the tuning is the C below middle C
0.0   match 1              move the partials onto the tuning: 0 not at all, 0.5 half way
0.5   deg 7 8 100          key 7 down on note 8 of the tuning, velocity 100
```

```
build/host/synthsim out.wav < score.txt
build/host/synthsim -l               the patches there are
build/host/synthsim -s REED          one patch's numbers
```

Change a score in `build/synth/` and play it again; `make synth-demo`
writes them anew. To try a patch, change `patches.c` and do the same.

To play it from the keyboard as the keys move: `make play`, under "From
the keyboard" below.

### Any tuning

```
make synth-tuning TUNING="19 path/to/slendro.scl"
```

writes the same piece as `fit-5.wav` for each tuning it is given, as
`build/synth/fit-19.wav` and `build/synth/fit-slendro.wav` here. A number
is that many equal steps to the octave, 1 to 256; anything else is a Scala
scale file. The chords are made of whatever notes the tuning has nearest
to a pure fifth, octave and third, so in a tuning that has nothing near
them the chords are strange ones, and that is the tuning's doing.

A scale file (`.scl`) is a few lines of text: what the scale is, how many
notes it has, and each note as cents or as a ratio.
[The format](https://www.huygens-fokker.org/scala/scl_format.html) is
Scala's, and the Scala archive has more than five thousand scales in it,
gathered mainly by John Chalmers and Manuel Op de Coul:
[scales.zip](https://www.huygens-fokker.org/docs/scales.zip), from the
[downloads page](https://www.huygens-fokker.org/scala/downloads.html).

```
build/host/synthsim -t path/to/slendro.scl       what a scale file holds
```

In a score a file is named by `tuning scale path/to/slendro.scl`, and
other periods than the octave by a second number: `tuning equal 13
1901.955` is thirteen equal steps to an octave and a fifth. A scale's
notes can be said without its file as well, each in cents above the
first and the last of them the period: `tuning notes 701.955 1200` is a
fifth and an octave. That is the line of a program that has read the
file itself, as `pianotool`'s page has to: the instrument in a browser
has no files to open.

**The archive's scales come with this repository, as one file.**
`pianotool/scales.pack` is the archive's scale files as they were on
2026-12-13 (version 94), one after another and unchanged, under a line
that says whose they are: "Scala scale archive © Manuel Op de Coul,
huygens-fokker.org/scala". They are not this project's own and its
licence is not for them. The archive's pages give it freely to download
and to use for analysis and for making music, and do not say on what
terms it may be passed on; it is here, with its credit, by the decision
of the repository's owner (2026-12-14). Every `pianotool` is built with
that file inside and says the same line on its page wherever it shows
the scales. `make scales` fetches the archive as it is now, to `deps/`,
and makes the file of it again (`tools/scales_pack.py`).

No single scale file is here beside that: git is told to ignore `*.scl`
(a scale of your own goes in with `git add -f`).

The reader was tried on all 5 401 files of the archive as it was on
2026-11-30 (version 94): it takes 5 389 of them, and for every one of
those a second reader, written separately in Python, gets the same
pitches. Ten are refused for having
more than 256 notes to a period, and two because their last note is not
above their first (`chimes.scl`, `harmf16.scl`). `pianotool` reads the
scale files its page is given with a reader of its own, and on 2026-12-13
the two were held together over the archive: they take and refuse the
same files and say the same notes of every one, and `play.py`'s voice and
`pianotool`'s lay the 5 389 out and play them alike. A file is not
trusted: nothing is read beyond its length, and what is not a scale is
refused, with the line that is wrong.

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

### From the keyboard

```
make play
make play ARGS="--patch PIPES --equal 13"
python3 tools/play.py --scale path/to/slendro.scl --wav take.wav
```

plays the keyboard through the computer, with no sound module:
`tools/play.py` reads the hub's console for every key as it goes down,
moves and goes up, and tells the instrument, which runs on the computer
as `synthsim -p` and gives its sound to `pw-cat`, or to `aplay` where
there is no `pw-cat`. **It has met the simulated keyboard only.** There is
no keyboard yet, and nobody has heard a key through it.

- **Which note a key has** is what the hub's settings give it
  (`divisions`, `period`, `base`, `tune` and the layout), unless a tuning
  is chosen here: `--equal 13`, `--equal 13 --period 1901.955`, or
  `--scale` and a Scala scale file, whose steps may be of any sizes. A
  choice made here holds in this program only: no setting of the hub is
  touched, and its MIDI goes on as it was.
- **The layout** follows the tuning. A named one (`--layout harmonic`,
  `janko`, `wicki`, `fifths`; the hub's own unless told) is worked out
  for the tuning that plays as the hub's `layout` command does it, from
  the steps of the tuning that come nearest to a pure fifth, third and
  octave. `--steps A B` gives the two steps themselves: how many steps
  of the tuning it is to the next key up and to the right, and to the
  one straight up. `--base` is the note of the first key.
- **The sound is fitted to the tuning that plays**, all the way unless
  `--match` says less ("A sound that fits the tuning"). `--patch` names
  the sound, KEYS unless told, and `--bank voices.syx` has a DX7 voice
  file's voices in place of ours.
- **How far down a key is** goes to the instrument as pressure, counted
  from where the tile's notes begin (its `hi`) to the bottom. SWELL,
  REED, PIPES and HOLLOW answer to it; KEYS and the others do not.
- **Typed while it plays**, a line each: `patch PIPES`, `match 0.5`,
  `volume 0.7`, `equal 19`, `scale FILE`, `layout wicki`, `steps 2 5`,
  `base 48`, `hub` (everything as the hub has it again), `pressure off`,
  `panic`, `show`, `quit`; `help` lists them. One word changes one thing:
  typed steps stay through a change of tuning until a layout is named. A
  change of what the keys play silences the keys that are down, and they
  sound again when they are struck again.
- `--wav take.wav` writes what is played to a file as well. `--no-sound`
  has nobody take the sound, so the two together record on a computer
  without loudspeakers. `--page` serves `tools/monitor.py`'s page from the
  same talk with the hub: the console is one line of talk, and the two
  programs cannot run side by side.

What it does to the keyboard is what the monitor does
(`firmware/README.md`, "Monitor"): every tile's `posmode` is 2 and the
`events` and `depth` streams are on while it runs, nothing is saved, and
Ctrl-C or `quit` leaves all of it as it was found. With `set aftertouch
1` the hub's own aftertouch is counted from where a key is up meanwhile.

**The sound is later than a sound module's would be, and by how much has
not been measured**: that needs a key to strike. What is known is where
the time goes. synthsim keeps the pipe to the player as short as Linux
has one, and at most 21 ms of sound wait in it; the player is asked for a
small buffer of its own (`pw-cat --latency 256`, `aplay
--buffer-size=1024`); and the computer's sound server adds what it adds.
Before that, a key's line from the hub is acted on when it has come:
nothing is gathered up on the way to the synth. If the sound is too late
to play by, the next step is a program that talks to the sound card
itself.

`synthsim -p` by itself takes a score's lines without their times, each
happening when it comes:

```
(echo "patch PIPES"; echo "on 1 60 100"; sleep 2; echo "off 1") | \
    build/host/synthsim -p | aplay -q -t raw -f S16_LE -c 2 -r 48000 -
```

## What it does

A note is a number: 69.0 is 440 Hz and a semitone is 1.0, with any
fraction. Which note a key has is not the instrument's business: whoever
calls it works that out, the way `core/notes.c` does for MIDI, and 19 or
31 steps to the octave are no more work than 12. What the instrument can
be told of the tuning is for the sound, and that is the next section.

A key gives three things, and the keys of this keyboard have all three:

- **the note begins** (`synth_note_on`), with a velocity of 0..127;
- **how far down the key is held after that** (`synth_pressure`, 0..1),
  for as long as the note lasts and for each key by itself;
- **the note ends** (`synth_note_off`).

A patch is of one of two kinds, and the voices are of the kind the patch
is. The one is FM and the other is sines added up; the second comes after
the first here.

An FM patch is a DX7 voice, every number of it. For each of six operators:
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

A patch of sines is up to sixteen partials, each a sine with a frequency
(so many times the note's, and not only whole numbers) and a level.
Nothing modulates anything, so a partial is where it is put and can be
put anywhere: that is what the next section needs, and what FM cannot
give. The rest of such a patch is few numbers:

- **The tilt**, which is how bright the tone is: so many dB that a partial
  loses for each octave it is above the note. A harder strike makes the
  tilt less, and so does a key that is pressed further down, so the tone
  opens under the finger. The tilt changes the brightness alone: however
  it stands, the partials together have the power of one sine, and how
  loud a strike or a pressed key is has numbers of its own.
- **How the note goes**: a time to come up, a fall in dB a second while
  the key is down, a level where the fall stops (or none, for a string),
  and a fall for when the key is up. A higher partial can fall faster
  than a lower one, so that a note grows rounder as it dies, and a higher
  note faster than a lower one, as the strings of a piano do.

Five come with it, and they are first guesses that nobody has heard:

| patch | partials | what it is meant as |
|---|---|---|
| KEYS | 12, whole multiples | a string that a hammer strikes: bright when struck hard, round and quieter when not, ringing for some seconds |
| PLUCK | 16, whole multiples | a string that is plucked: bright for a moment, soon gone |
| PIPES | 16, whole multiples | organ pipes, for chords that are held: it stays as it is while the key is down, and pressure opens it. The one to hear a tuning with |
| HOLLOW | 12, the odd multiples | a clarinet's hollow tone, for tunings that count in twelfths and have no octave, as Bohlen and Pierce's does |
| BELL | 11, not multiples of anything | a bell, with the hum under the note and the minor third over it, ringing on after the key is up |

A voice of sines has no LFO and no pitch envelope yet.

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

## A sound that fits the tuning

A chord is smooth when the partials of its notes either fall on one
another or stay well apart, and it grates when two of them are near and
do not meet. The partials of a string or a pipe are whole multiples of
its note, and the tunings that sound sweet on such a tone are the ones
whose notes are about where those partials are: fifths and thirds that
are nearly pure. Five, seven or thirteen equal steps to the octave have
no such notes, and much of why a chord in them sounds sour is that the
tone was made for other tunings. It is the pair that matters. Give the
tone partials that stand on pitches of the tuning, and that tuning's
chords are the smooth ones. That is William Sethares's finding ("Local
consonance and the relationship between timbre and scale", J. Acoust.
Soc. Am. 94, 1993, and his book "Tuning, Timbre, Spectrum, Scale"), and
it is what the instruments of a gamelan are to its tunings.

```
tuning_equal(&t, 13, 1200.0f);                  or tuning_scl() for a scale file
synth_tuning(&synth, &t, 60.0f, 1.0f);          the tuning, the note its note 0 is, how far
```

From then on, when a note begins, each of its partials is moved to the
pitch of the tuning that is nearest to where the patch has it, counted
from where the note itself is in the tuning. The last number is how far:
1 puts the partials there, 0 leaves them, and anything between goes that
part of the way.

- **The pitch of a key does not change.** The note is what it was, and
  so is the partial that is the note; only the tone above it is made
  over.
- **Every note is fitted by itself**, to the pitches the tuning has above
  that note. So a scale whose steps are not all alike, a gamelan's or
  one of pure intervals, gets a tone for each of its notes. In equal
  steps every note gets the same tone.
- **Partials that come to one pitch are one sine**, with the power of
  them all. In a tuning of few notes many do: in a chord of four notes
  on PIPES 56 sines can be found as it is, and 23 when it is fitted to
  five equal steps.
- **It is another tone.** With its partials off the whole multiples a
  tone is no pipe's any more: in five or seven steps it goes toward a
  metal bar or a bell. In twelve steps little moves, most of all the
  seventh, eleventh and thirteenth partials.
- **Notes that sound already stay as they are**; a tuning is for the
  notes that begin after it.

The nearest pitch is the plainest rule there is. Another is Dynamic
Tonality's (A. Milne, W. Sethares and J. Plamondon), which moves each
partial by where the tuning puts the prime numbers it is made of. Both
were tried in a first sketch, with the same kind of measure as below. In
5, 7, 12 and 19 equal steps the two put every one of twelve partials in
the same place. In 11 and in 13 they differ in the ninth, and
there the nearest pitch was the smoother; in Bohlen and Pierce's tuning
they came out about even. And the nearest pitch needs nothing but the
list of pitches, which is all a scale file has.

### What FM can and cannot have of it

An FM tone's partials are not put anywhere: they come of how its
operators stand to one another, a modulator's frequency apart on either
side of the carrier. Move a modulator alone and the whole tone changes
into another. So what is moved in an FM patch is each lot of operators
that the algorithm wires together, as one, by what puts the lowest
carrier of the lot on the tuning. The tone of each lot stays what it was,
and the lots are fitted to one another.

| patch | fitted to a tuning |
|---|---|
| SINES (six carriers side by side) | all of it, as a patch of sines is |
| SWELL | only in a tuning that has no octave |
| TINE EP, REED, SINE | not at all, bit for bit: their carriers are at the note itself |

A DX7 voice whose carriers are all at the note itself is of the last
kind, and many are. For a tone that fits a tuning, take a patch of sines.

### How much smoother, measured

`tests/test_fit.c` plays a chord through the instrument, finds the sines
in what comes out with a Fourier transform, and adds up for every pair
of them how rough the two are together, by the curve that Sethares
fitted to what R. Plomp and W. Levelt's listeners heard. The chord is
the notes the tuning has nearest to a pure fifth, octave, and third above
that, over the C below middle C. Roughness when fitted, as so much of
what it is with the partials where the patch has them:

| tuning | PIPES | HOLLOW | FM SINES |
|---|---|---|---|
| 5 equal steps | 39 % | 59 % | 62 % |
| 7 equal steps | 50 % | 70 % | |
| 13 equal steps | 59 % | 81 % | 66 % |
| 12 equal steps | 65 % | | |
| 19 equal steps | 72 % | | |
| five steps that are not equal | 36 % | | |
| 13 equal steps to an octave and a fifth | 37 % | | |

TINE EP in 13 steps is 100 %: nothing of it moves. Even twelve steps
gain, because their third is 14 cents from the fifth partial and fitting
puts that partial on the third.

**This is arithmetic about beats, not a judgement of sound.** The curve
says how rough two sines are together. It does not say whether the tone
that comes of fitting is one a person wants to play, and nobody has
heard these yet. Part of what is gained is partials that now meet and
are counted once.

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
| TINE EP | 174.6 | 167.7 | 15 |
| SWELL | 173.8 | 166.4 | 22 |
| SINES | 155.8 | 142.9 | 12 |
| SINE (five operators silent) | 50.0 | 38.6 | 3 |
| REED | 178.5 | 171.1 | 21 |
| all six operators at full level, feedback 7: least | 173.4 | 159.5 | 21 |
| the same: most (algorithm 4) | 185.1 | 179.4 | 37 |

On the PC that is about a thousand voices on one core. Level scaling costs
nothing while a note sounds. The pitch envelope and the LFO are worked out
once for 32 samples, and with them a voice's sample takes about two
instructions more than it did without.

A voice of sines costs by the partial: about 22 instructions for one
partial's one sample and 6 more for the voice, on either chip. Fitting it
to a tuning costs nothing while a note sounds, since the partials are
moved once, when the note begins; partials that came to one pitch are one
sine and make it cheaper.

| | partials | Cortex-M4F, instructions | Cortex-M7, instructions | PC, ns |
|---|---|---|---|---|
| KEYS | 12 | 275.1 | 275.0 | 21 |
| PLUCK | 16 | 364.7 | 364.6 | 28 |
| PIPES | 16 | 364.7 | 364.6 | 29 |
| HOLLOW | 12 | 275.1 | 275.1 | 22 |
| BELL | 11 | 252.7 | 252.6 | 20 |

So a tone of sixteen sines is about two FM voices.

The ARM numbers are **instructions, not time**: QEMU runs what a Cortex-M
runs but does not know how long the real one takes over it. For a guess, a
Cortex-M4 needs about one and a half cycles of its clock for an
instruction of this kind and a Cortex-M7 a little under one. With those
rules of thumb:

| chip | cycles for a sample at 48 kHz | a voice takes | voices, if sound may have two thirds of the chip |
|---|---|---|---|
| AT32F405, the tile's and the hub's (Cortex-M4F, 216 MHz) | 4500 | about 270 cycles, 6 % | about 11 |
| a Cortex-M7 at 480 MHz (STM32H743, H750) | 10000 | 115 to 170 cycles, 1.2 to 1.7 % | 40 to 55 |

So the hub's chip could just carry a dozen FM voices and nothing beside
them, and has 102 KB of RAM, where one second of delay in stereo is
192 KB. A Cortex-M7 carries several dozen FM voices and leaves room for
effects. Only a real chip can say what the true numbers are.

By the same rules of thumb a voice of sixteen sines is about 550 cycles on
the AT32F405, 12 % of it, which is five voices; and about 350 on the
Cortex-M7, 3.5 %, which is eighteen or so, the sixteen there are and
little to spare.

Nothing has been done yet to make either loop faster than its first plain
form. For the sines there is a known way: a sine that is kept turning by
two multiplications a sample needs no table and no phase, and should come
to about half the work. That is an estimate, and it is left until there
is a chip to measure on.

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

`tests/test_tuning.c` (10 tests): equal steps and lists of notes, note by
note; the nearest pitch, and where a partial is moved to, against
answers worked out by hand; scale files in every form the format allows,
and files that are refused, each with the line that is wrong; and files
of changed and of random bytes read from a buffer of exactly their
length.

`tests/test_add.c` (19 tests): a sine's frequency and level; partials
where the patch asks for them; what the tilt, the strike and the
pressure do, in dB; the times of the note's coming, falling and going;
higher partials and higher notes dying sooner; partials moved to a
tuning; partials on one pitch being one sine of their power; a tone as
loud as one sine however it is tilted; no click anywhere; and patches of
random numbers.

`tests/test_synth_add.c` (13 tests) and `tests/test_fm_tuning.c` (7): a
patch of sines in the instrument, and one kind of patch after the other;
partials going to the tuning, how far, and each note by its place in it;
the note itself staying where it is; notes that sound already staying as
they are; for FM, which operators each of the 32 algorithms wires
together, which carrier a lot moves with, that a lot stays whole, and
that a patch on the note is the same to the bit.

`tests/test_fit.c` (7 tests) is the measurement of "How much smoother":
its curve against the figures Sethares gives, its finding of sines
against sines that were put there, and then the chords. It fails if a
fitted chord is not smoother by a good margin.

The tests were themselves tried. Deliberate mistakes were put into the
code one at a time, to see that each makes a test fail: 20 into `synth.c`,
33 into the pitch envelope, 76 into the LFO, 90 into `syx.c`, 37 into
`synth_bank.py`; then 113 into `tuning.c`, 232 into `add.c`, 103 into
what `synth.c` does with sines and tunings, 94 into the moving of FM
patches, 82 into `synthsim.c` and 88 into `synth_demo.py`. Where one got
through, a test was added that catches it. Sixteen changed nothing that
can be seen from outside and are still there: two in `syx.c`, six in
`tuning.c`, two in `add.c`, four in `synth.c`, one in the moving of FM
patches and one in `synthsim.c`. And four were tried against `test_fit.c`
alone: fitting switched off, done by half, turned round, and left out for
FM. It caught each.

`tests/test_synthsim.py` (62 tests, in `make test-tools`) has synthsim
read scores, voice files and scale files, right ones and wrong ones, and
looks at the files that come out of it and of the two tools. Fourteen of
them are of `synthsim -p`: lines given to it one at a time and the sound
read back from its pipe, with readers that are slow, stop or go away,
and what is in the pipe at most. 57 more deliberate mistakes went into
that part of `synthsim.c`, and each failed a test.

`tests/test_play.py` (74 tests, in `make test-tools`) is the player's.
The arithmetic by itself: steps, layouts, where a key lies. The player
given the console's lines as the hub prints them, with a list in place
of the synth: the notes, the pressure, what a retune does to keys that
are down, what is done when a line does not get to the synth, and every
word that can be typed. The player towards the real synthsim and towards
small programs that take its sound, go away, or do not read. And the
whole of it against `tests/hubsim.c`, the hub's and the tiles' own
programs: one test plays every key of three tiles in six tunings with
the hub in MPE and holds each pitch the player gives against the note
and bend the hub gave, and another plays a key into a WAV file through
the real synth and measures the pitch that is in the file. 365
deliberate mistakes were tried in `tools/play.py`; 361 fail a test, and
four change nothing that can be seen. `pw-cat` and `aplay` are not run
by the tests. Each was given the player's command line once by hand,
with the volume at nothing, and took it.

## Not yet

- A real keyboard under `make play`, and how late its sound is.
- Ears. The five patches of sines are numbers that seemed right, and
  the first listening found the tone a little nasal: they want setting
  by ear. That a fitted chord is smoother is a measurement, and nobody
  has said yet that it is heard.
- An LFO and a pitch envelope for the voice of sines.
- Tunings from scale files in the hub's own program. It gives keys their
  notes in equal steps (`firmware/README.md`, "Tunings and MPE"); a scale
  file is read by the instrument and by synthsim, and not by the hub yet.
- A comparison with an emulation of the DX7: the same voice and the same
  notes through music-synthesizer-for-android and through this, and the
  two laid side by side. That would settle most of what is marked as
  unchecked above.
- What a DX7 has outside its voices (pitch bend, glide), and a way for a
  voice from a file to answer a key that is pressed further down.
- Two channels that differ, and effects.
- A faster loop, when there is a chip to measure it on.
- The module: its chip, its audio output, its display and knobs.
