#!/usr/bin/env python3
"""Things to hear from the instrument in synth/, as WAV files.

    python3 tools/synth_demo.py build/host/synthsim build/synth
    (or: make synth-demo)

    python3 tools/synth_demo.py build/host/synthsim build/synth 19 slendro.scl
    (or: make synth-tuning TUNING="19 slendro.scl")

For each piece it writes a score, which is what tests/synthsim.c reads (a
time, and what happens then), and has synthsim play it into a WAV file
beside it:

  tine      TINE EP. One chord struck five times, harder each time, then a
            few bars: how hard a key is struck is how bright the note is.
  swell     SWELL. A chord is held, and one key after another is pressed
            further down and let up again, then all of them together: what
            a key's depth does to a note that already sounds.
  tunings   SINES. The same four chords with the octave in 12 equal steps,
            in 19, in 31, and last with the intervals pure. The slow or
            fast wavering in a held chord is how far its thirds and fifths
            are from pure.
  crowd     SINES. Forty keys go down and stay down, which is more than
            there are voices: from the seventeenth on, each new note takes
            the oldest one's voice. That should not click.
  reed      REED. A tune, one note at a time: every note comes up to its
            pitch from just under it, and a third of a second into a note
            that lasts, a vibrato begins to come. Then one figure from the
            low keys to the high ones: reedy at the bottom, nearly pure at
            the top. Last, two keys are held and pressed further down, one
            after the other and then together.
  fit-5, fit-7, fit-13
            PIPES and KEYS, with the octave in 5, in 7 and in 13 equal
            steps. Four chords are held, and then there is a tune over
            the same four. Each of the two comes twice: first with the
            partials of every note where a string or a pipe has them,
            and then with them moved to pitches of the tuning (`match 1`
            in the score). The notes are the same both times; what
            changes is how the chords sit. The chords are of the notes
            the tuning has nearest to a pure fifth, octave and third.

With more on the command line, those pieces are written and no others:
the same chords and tune as in fit-5, in any tuning. A number is that many
equal steps to the octave (fit-19); a Scala scale file (.scl) is its
scale (fit-slendro), and there are thousands of those to be had:
synth/README.md says where.

The scores are text: change one and play it again with
build/host/synthsim out.wav < score.txt

Needs Python 3.8 and nothing else.
"""

import math
import os
import re
import subprocess
import sys

NAMES = {"C": 0, "D": 2, "E": 4, "F": 5, "G": 7, "A": 9, "B": 11}


def note(name):
    """"F#3" as a number: 69 is the A of 440 Hz, a semitone is 1."""
    step = NAMES[name[0]]
    rest = name[1:]
    while rest[0] in "#b":
        step += 1 if rest[0] == "#" else -1
        rest = rest[1:]
    return 12 * (int(rest) + 1) + step


class Score:
    """What happens when. Keys are numbered as they are first pressed."""

    def __init__(self, patch, volume=1.0):
        self.events = []
        self.keys = 0
        self.at(0.0, "patch %s" % patch)
        self.at(0.0, "volume %g" % volume)

    def at(self, time, what):
        self.events.append((round(time, 4), len(self.events), what))

    def down(self, time, pitch, velocity=100):
        """A key goes down; the key's number comes back, for press() and up()."""
        self.keys += 1
        self.at(time, "on %d %.4f %d" % (self.keys, pitch, velocity))
        return self.keys

    def press(self, time, key, pressure):
        self.at(time, "press %d %.3f" % (key, pressure))

    def up(self, time, key):
        self.at(time, "off %d" % key)

    def play(self, time, pitch, length, velocity=100):
        self.up(time + length, self.down(time, pitch, velocity))

    def glide(self, key, start, end, low, high, step=0.01):
        """The key's pressure from `low` to `high`, between two times."""
        count = max(1, int(round((end - start) / step)))
        for i in range(count + 1):
            self.press(start + (end - start) * i / count, key, low + (high - low) * i / count)

    def down_at(self, time, degree, velocity=100):
        """As down(), on a note of the score's tuning: so many notes from its base."""
        self.keys += 1
        self.at(time, "deg %d %d %d" % (self.keys, degree, velocity))
        return self.keys

    def play_at(self, time, degree, length, velocity=100):
        self.up(time + length, self.down_at(time, degree, velocity))

    def text(self):
        return "".join("%.4f %s\n" % (time, what) for time, _, what in sorted(self.events))


class Tuning:
    """The pitches a tuning has: `cents` are its notes above the first, as a
    Scala scale file has them, and the last of them is where it begins again."""

    def __init__(self, cents):
        self.notes = [0.0] + list(cents[:-1])
        self.period = cents[-1]

    @classmethod
    def equal(cls, steps, period=1200.0):
        return cls([period * (i + 1) / steps for i in range(steps)])

    def cents(self, degree):
        periods, i = divmod(degree, len(self.notes))
        return periods * self.period + self.notes[i]

    def nearest(self, cents):
        """The note that is nearest to so many cents above the first."""
        best = None
        for i, c in enumerate(self.notes):
            degree = round((cents - c) / self.period) * len(self.notes) + i
            if best is None or abs(self.cents(degree) - cents) < abs(self.cents(best) - cents) - 1e-9:
                best = degree
        return best

    def above(self, degree, cents):
        """The note nearest to so many cents above another."""
        return self.nearest(self.cents(degree) + cents)


def tine():
    s = Score("TINE EP")
    chord = [note(n) for n in ("E3", "B3", "D4", "G4")]
    t = 0.0
    for velocity in (30, 55, 80, 105, 127):
        for pitch in chord:
            s.play(t, pitch, 0.9, velocity)
        t += 1.1
    t += 0.4

    beat = 0.5
    bars = [
        (("C3", "G3"), ("E4", "G4", "B4"), (("E5", 0, 1.5, 96), ("D5", 1.5, 0.5, 80), ("C5", 2, 1, 88), ("G4", 3, 1, 76))),
        (("A2", "E3"), ("C4", "E4", "G4"), (("A4", 0, 1.5, 92), ("C5", 1.5, 0.5, 84), ("E5", 2, 2, 104))),
        (("F2", "C3"), ("A3", "C4", "E4"), (("F5", 0, 1, 110), ("E5", 1, 1, 90), ("C5", 2, 1, 84), ("A4", 3, 1, 78))),
        (("G2", "D3"), ("B3", "D4", "F4"), (("B4", 0, 1, 88), ("D5", 1, 1, 96), ("G5", 2, 2, 118))),
        (("C3", "G3"), ("E4", "G4", "C5"), (("E5", 0, 4, 70),)),
    ]
    for low, middle, tune in bars:
        for i, name in enumerate(low):
            s.play(t + 0.02 * i, note(name), 3.8 * beat, 78)
        for i, name in enumerate(middle):
            s.play(t + 0.01 * i, note(name), 1.8 * beat, 62)
            s.play(t + 2 * beat + 0.01 * i, note(name), 1.8 * beat, 54)
        for name, start, length, velocity in tune:
            s.play(t + start * beat, note(name), length * beat * 0.95, velocity)
        t += 4 * beat
    return s


def swell():
    s = Score("SWELL")
    keys = [s.down(0.6 * i, note(n), 70) for i, n in enumerate(("D3", "A3", "F#4", "A4", "E5"))]
    t = 3.6
    for key in keys:                    # each in turn
        s.glide(key, t, t + 0.9, 0.0, 1.0)
        s.glide(key, t + 0.9, t + 1.8, 1.0, 0.0)
        t += 1.5
    t += 1.0
    for key in keys:                    # all together, slowly, then quickly three times
        s.glide(key, t, t + 2.5, 0.0, 1.0)
        s.glide(key, t + 2.5, t + 4.0, 1.0, 0.1)
        for i in range(3):
            s.glide(key, t + 4.0 + 0.5 * i, t + 4.15 + 0.5 * i, 0.1, 0.9)
            s.glide(key, t + 4.15 + 0.5 * i, t + 4.5 + 0.5 * i, 0.9, 0.1)
    t += 6.0
    for i, key in enumerate(keys):
        s.up(t + 0.05 * i, key)
    return s


def tunings():
    s = Score("SINES")
    low = note("C3")
    t = 0.0

    def chords(third, fifth, octave):
        nonlocal t
        fourth = octave - fifth
        for root in (0.0, fourth, fifth, 0.0):
            for interval in (0.0, fifth, octave, octave + third):
                s.play(t, low + root + interval, 1.5, 84)
            t += 1.6
        t += 0.7

    for divisions in (12, 19, 31):
        step = 12.0 / divisions         # in semitones
        chords(step * round(divisions * math.log2(5 / 4)),
               step * round(divisions * math.log2(3 / 2)), 12.0)
    chords(12 * math.log2(5 / 4), 12 * math.log2(3 / 2), 12.0)
    return s


def crowd():
    s = Score("SINES", 0.8)
    keys = []
    for i in range(40):
        keys.append(s.down(0.3 + 0.12 * i, note("C2") + 2 * i - 9 * (i // 6), 72))
    for i, key in enumerate(keys):
        s.up(6.0 + 0.01 * i, key)
    return s


def reed():
    s = Score("REED", 2.0)
    beat = 0.5
    tune = [
        ("D4", 1, 84), ("F4", 1, 88), ("A4", 2, 96),
        ("G4", 1, 86), ("E4", 1, 82), ("F4", 2, 90),
        ("D4", 1, 86), ("F4", 1, 90), ("A4", 1, 96), ("D5", 1, 104),
        ("C5", 3, 98), (None, 1, 0),
        ("D5", 1, 102), ("C5", 1, 94), ("A4", 2, 96),
        ("Bb4", 1, 90), ("G4", 1, 84), ("A4", 2, 92),
        ("F4", 1, 86), ("E4", 1, 82), ("D4", 1, 80), ("C#4", 1, 76),
        ("D4", 4, 84),
    ]
    t = 0.0
    for name, beats, velocity in tune:
        if name:
            s.play(t, note(name), beats * beat * 0.92, velocity)
        t += beats * beat
    t += 0.6

    for octave in range(2, 6):          # from the low keys to the high ones
        for name in ("D", "F", "A"):
            s.play(t, note(name + str(octave)), 0.27, 92)
            t += 0.3
    s.play(t, note("D6"), 1.5, 92)
    t += 2.2

    low = s.down(t, note("D3"), 80)     # two keys, and what each one's depth does
    high = s.down(t + 0.3, note("A4"), 80)
    t += 1.2
    for keys in ((low,), (high,), (low, high)):
        for key in keys:
            s.glide(key, t, t + 1.0, 0.0, 1.0)
            s.glide(key, t + 1.0, t + 2.0, 1.0, 0.0)
        t += 2.3
    s.up(t, low)
    s.up(t + 0.05, high)
    return s


FOURTH, FIFTH, THIRD = (1200 * math.log2(r) for r in (4 / 3, 3 / 2, 5 / 4))
OCTAVE = 1200.0


def fit(tuning, t):
    """Four chords and a tune in a tuning, each as the patch is and then with
    its partials moved to the tuning. `tuning` is what the score calls the
    tuning and `t` the notes it has."""
    s = Score("PIPES", 0.7)
    s.at(0.0, "tuning " + tuning)
    s.at(0.0, "base 48")
    roots = (0, t.nearest(FOURTH), t.nearest(FIFTH), 0)
    now = 0.0

    for match in (0, 1):                # the chords, held
        s.at(now, "match %d" % match)
        for root in roots:
            for cents in (0.0, FIFTH, OCTAVE, OCTAVE + THIRD):
                s.play_at(now, t.above(root, cents), 2.25, 84)
            now += 2.4
        now += 1.0

    s.at(now, "patch KEYS")
    home = t.above(t.above(0, OCTAVE), THIRD)
    for match in (0, 1):                # the tune: a bar to a chord, eight notes to a bar
        s.at(now, "match %d" % match)
        for bar, root in enumerate(roots):
            low = t.above(root, OCTAVE)
            third, fifth = t.above(low, THIRD), t.above(low, FIFTH)
            between = low + (third - low) // 2
            notes = ((low, between, third, fifth, third, between, low, None),
                     (low, low - 1, low, third, fifth, third, low, None),
                     (low, between, third, fifth, third, between, low, home),
                     (low, third, fifth, third, low, None, None, None))[bar]
            s.play_at(now, root, 2.3, 76)
            s.play_at(now + 1.2, t.above(root, FIFTH), 1.1, 68)
            for i, degree in enumerate(notes):
                if degree is not None:
                    rests = 0           # a note before a rest lasts through it
                    while i + rests + 1 < len(notes) and notes[i + rests + 1] is None:
                        rests += 1
                    s.play_at(now + 0.3 * i, degree, 0.3 * (1 + rests) - 0.02, 98)
            now += 2.4
        now += 1.2
    return s


def scale_notes(synthsim, path):
    """A Scala scale file's notes in cents, as synthsim reads them, or None
    (and synthsim has said why)."""
    done = subprocess.run([synthsim, "-t", path], universal_newlines=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if done.returncode:
        sys.stderr.write(done.stderr)
        return None
    return [float(line.split()[1]) for line in done.stdout.splitlines()[2:]]


def asked(synthsim, what):
    """The piece for a tuning named on the command line: (name, piece), or None."""
    if what.isdigit():
        steps = int(what)
        if not 1 <= steps <= 256:
            sys.stderr.write("%s: 1 to 256 equal steps\n" % what)
            return None
        return "fit-%d" % steps, lambda: fit("equal %d" % steps, Tuning.equal(steps))
    path = os.path.abspath(what)
    if "#" in path or "\n" in path or "\r" in path or path != path.strip():
        sys.stderr.write("%s: a score cannot name this file\n" % what)
        return None
    notes = scale_notes(synthsim, path)
    if notes is None:
        return None
    name = re.sub(r"[^A-Za-z0-9_+-]+", "_", os.path.splitext(os.path.basename(path))[0])
    return "fit-%s" % (name or "scale"), lambda: fit("scale " + path, Tuning(notes))


PIECES = (("tine", tine), ("swell", swell), ("tunings", tunings), ("crowd", crowd), ("reed", reed),
          ("fit-5", lambda: fit("equal 5", Tuning.equal(5))),
          ("fit-7", lambda: fit("equal 7", Tuning.equal(7))),
          ("fit-13", lambda: fit("equal 13", Tuning.equal(13))))


def main(argv):
    if len(argv) < 3:
        sys.stderr.write(__doc__)
        return 2
    synthsim, out = argv[1], argv[2]
    pieces = PIECES
    if len(argv) > 3:
        pieces = [asked(synthsim, what) for what in argv[3:]]
        if None in pieces:
            return 1
    os.makedirs(out, exist_ok=True)
    for name, piece in pieces:
        score = os.path.join(out, name + ".txt")
        wav = os.path.join(out, name + ".wav")
        text = piece().text()
        with open(score, "w") as f:
            f.write(text)
        done = subprocess.run([synthsim, wav], input=text, universal_newlines=True,
                              stderr=subprocess.PIPE)
        if done.returncode:
            sys.stderr.write("%s: %s" % (score, done.stderr))
            return 1
        print("%-34s %s" % (wav, done.stderr.strip().replace("synthsim: ", "")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
