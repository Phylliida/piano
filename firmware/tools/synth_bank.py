#!/usr/bin/env python3
"""The voices of a DX7 voice file (.syx), each played into a WAV file.

    python3 tools/synth_bank.py build/host/synthsim voices.syx build/synth
    (or: make synth-bank BANK=voices.syx)

    python3 tools/synth_bank.py build/host/synthsim voices.syx build/synth 10 "BRASS   1"
                                        only these voices, by number or by name

The files go into a directory named after the voice file, inside the one
that is given: build/synth/voices/00_BRASS_1.wav, and beside each the score
it was played from, which is what tests/synthsim.c reads.

Every voice plays the same, so that one can be told from another:

  - middle C three times, struck softly, then harder, then hard: what the
    voice makes of how a key is struck;
  - C and G in turn from two octaves below middle C to two above: how it
    changes from the low keys to the high ones;
  - a chord, held for three and a half seconds and let go: what it does in
    a note that lasts, where a slow vibrato has time to come in, and how it
    dies away. What still sounds two and a half seconds after that is faded
    out.

Needs Python 3.8 and nothing else.
"""

import os
import subprocess
import sys

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from synth_demo import Score, note  # noqa: E402


def audition(patch):
    """The score that every voice is played from."""
    s = Score(patch)
    t = 0.0
    for velocity in (45, 85, 125):
        s.play(t, note("C4"), 0.8, velocity)
        t += 1.1
    for i in range(9):
        s.play(t, note("C2") + 12 * (i // 2) + 7 * (i % 2), 0.22)
        t += 0.25
    t += 0.5
    for i, name in enumerate(("C3", "G3", "E4", "C5")):
        s.play(t + 0.02 * i, note(name), 3.5, 90)
    t += 3.5 + 2.5
    # a change of patch fades what sounds in a few milliseconds: no click
    s.at(t, "patch %s" % patch)
    s.at(t + 0.05, "end")
    return s


def safe(name):
    """A voice's name, or a file's, as part of a file name."""
    kept = "".join(c if c.isascii() and (c.isalnum() or c in "-.+") else " " for c in name)
    return "_".join(kept.split()).strip(".") or "voice"


def voices(synthsim, bank):
    """The file's voices, as synthsim lists them: [(number, name)]."""
    done = subprocess.run([synthsim, "-b", bank, "-l"], universal_newlines=True,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    sys.stderr.write(done.stderr)       # a wrong checksum is said and no more
    if done.returncode:
        return None
    found = []
    for line in done.stdout.splitlines():
        number, _, name = line.partition(" ")
        found.append((int(number), name))
    return found


def main(argv):
    if len(argv) < 4 or not argv[2]:
        sys.stderr.write(__doc__)
        return 2
    synthsim, bank, out = argv[1:4]
    found = voices(synthsim, bank)
    if found is None:
        return 1

    chosen = []
    for which in argv[4:]:
        if which.isdigit():
            match = [v for v in found if v[0] == int(which)]
        else:                           # "BRASS 1" will do for "BRASS   1"
            match = [v for v in found if which in (v[1], " ".join(v[1].split()))]
        if not match:
            sys.stderr.write("%s: there is no voice %s in it (%d voices, from 0)\n"
                             % (bank, which, len(found)))
            return 1
        chosen += match
    chosen = chosen or found

    out = os.path.join(out, safe(os.path.splitext(os.path.basename(bank))[0]))
    os.makedirs(out, exist_ok=True)
    width = max(2, len(str(len(found) - 1)))
    for number, name in chosen:
        base = os.path.join(out, "%0*d_%s" % (width, number, safe(name)))
        text = audition(number).text()
        with open(base + ".txt", "w") as f:
            f.write(text)
        done = subprocess.run([synthsim, "-b", bank, base + ".wav"], input=text,
                              universal_newlines=True, stderr=subprocess.PIPE)
        if done.returncode:
            sys.stderr.write("%s.txt: %s" % (base, done.stderr))
            return 1
        said = [line for line in done.stderr.splitlines() if "checksum" not in line]
        print("%-40s %s" % (base + ".wav", " ".join(said).replace("synthsim: ", "")))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
