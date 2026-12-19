#!/usr/bin/env python3
"""pianotool's sound, without a browser.

What a page of pianotool plays is the instrument of synth/ built as
WebAssembly (the Makefile's sound.wasm, from pianotool/sound/), and around
it pianotool/sound.js, which takes the lines that say what is played. Here
node runs the two (tests/sound_node.js). tests/synthsim.c is the same
instrument as a program of this PC and takes the same lines, so it plays
every score as well, and what the two make must be the same: sample for
sample, or all but (`NEAR`). The script is the page's worker as well, which
has the lines from pianotool and hands them on: that end of it is run here
too, with a page and a pianotool that are made up.

    python3 tests/test_sound.py         (or: make test-sound)

SOUND_WASM and SOUND_JS in the environment name another sound.wasm and
sound.js than the ones here. Without node nothing is tried. What a browser
makes of the script (that it takes it for an audio worklet at all, and when
it lets it run) nothing here can say: tests/test_page.py has a browser.
"""

import array
import json
import math
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
import wave

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
SYNTHSIM = os.path.join(ROOT, "build", "host", "synthsim")
WASM = os.environ.get("SOUND_WASM", os.path.join(ROOT, "build", "pianotool", "sound.wasm"))
SCRIPT = os.environ.get("SOUND_JS", os.path.join(ROOT, "pianotool", "sound.js"))
HELPER = os.path.join(HERE, "sound_node.js")
NODE = shutil.which("node")

# The two are compiled by different compilers and get sin() and 2^x from
# different libraries, so a sample may come out the other side of a
# rounding. On the PC this was written on they are the same to the last bit.
NEAR = 1

PATCHES = ("TINE EP", "SWELL", "SINES", "SINE", "REED", "KEYS", "PLUCK", "PIPES", "HOLLOW",
           "BELL", "KICK", "TOM", "SNARE", "HI-HAT")


def samples(raw):
    a = array.array("h")
    a.frombytes(raw)
    if sys.byteorder != "little":
        a.byteswap()
    return a


def native(score, rate=48000):
    """The left channel of what tests/synthsim.c makes of a score."""
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "out.wav")
        done = subprocess.run([SYNTHSIM, "-r", str(rate), path], input=score.encode(),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        if done.returncode:
            raise AssertionError("synthsim: " + done.stderr.decode())
        with wave.open(path, "rb") as w:
            assert (w.getnchannels(), w.getsampwidth(), w.getframerate()) == (2, 2, rate)
            return samples(w.readframes(w.getnframes()))[0::2]


def node(mode, given, rate=48000, *more, raw=False):
    """tests/sound_node.js: what it says, and what it wrote if it writes."""
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "out.raw")
        args = [NODE, HELPER, mode, SCRIPT, WASM, str(rate)] + ([path] if raw else [])
        done = subprocess.run(args + [str(m) for m in more], input=given.encode(),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        if done.returncode:
            raise AssertionError("node: " + done.stderr.decode())
        said = json.loads(done.stdout) if done.stdout else None
        if not raw:
            return said
        with open(path, "rb") as f:
            return said, samples(f.read())


def played(score, rate=48000, chunk=256):
    return node("score", score, rate, chunk, raw=True)[1]


def loudest(x):
    return max(abs(s) for s in x) if x else 0


def apart(a, b):
    """The most that two lots of samples differ by, as far as both go."""
    return max((abs(x - y) for x, y in zip(a, b)), default=0)


def made_up(seed, patch, seconds=2.5):
    """A score that nobody would play: of everything a line can say, at
    odd times, the same for the same seed."""
    r = random.Random(seed)
    lines = ["0 patch %s" % patch]
    held = []
    t, new = 0.0, 0
    while t < seconds:
        t += r.choice((0.0, 0.0, 0.003, 0.02, 0.05, 0.11))
        what = r.random()
        if what < 0.45:
            new += 1
            key = r.choice((new, new, r.choice(held) if held else 7, 4294967295))
            note = r.choice((r.randint(24, 100), round(r.uniform(20.0, 110.0), 4)))
            velocity = r.choice(("", " %d" % r.randint(1, 127), " %.2f" % r.uniform(0.0, 127.0)))
            line = "on %d %s%s" % (key, note, velocity)
            held.append(key)
        elif what < 0.68 and held:
            line = "off %d" % held.pop(r.randrange(len(held)))
        elif what < 0.84 and held:
            line = "press %d %.3f" % (r.choice(held), r.random())
        elif what < 0.88:
            line = "volume %.2f" % r.uniform(0.2, 3.0)
        elif what < 0.93:
            notes = sorted(r.uniform(-50.0, 1900.0) for _ in range(r.choice((1, 2, 5, 12, 31))))
            line = r.choice(("tuning none", "tuning equal %d" % r.choice((5, 7, 12, 13, 19, 256)),
                             "tuning equal %d %.3f" % (r.randint(1, 40), r.uniform(300.0, 2400.0)),
                             "tuning notes " + " ".join("%.3f" % c for c in notes + [1200.0])))
        elif what < 0.96:
            line = "base %.2f" % r.uniform(30.0, 70.0)
        elif what < 0.98:
            line = "match %.2f" % r.random()
        elif what < 0.99:
            line = "patch %s" % r.choice((r.choice(PATCHES), str(r.randrange(len(PATCHES)))))
        else:
            line = "alloff"
            held = []
        lines.append("%.4f %s" % (t, line))
    return "\n".join(lines) + "\n"


class Both(unittest.TestCase):
    def same(self, score, rate=48000):
        """Both play it, and it is the same sound: which is given back."""
        there, here = native(score, rate), played(score, rate)
        self.assertEqual(len(here), len(there))
        self.assertLessEqual(apart(here, there), NEAR)
        return here


@unittest.skipUnless(NODE, "node is not installed")
class ScoreTest(Both):
    def test_every_patch(self):
        for at, patch in enumerate(PATCHES):
            with self.subTest(patch=patch):
                self.assertGreater(loudest(self.same(made_up(at, patch))), 2000)

    def test_a_tune(self):
        score = ("0 patch KEYS\n0 on 1 60\n0.2 on 2 64 60\n0.4 on 3 67 120\n0.5 press 1 0.8\n"
                 "1 off 1\n1 off 2\n1.2 off 3\n")
        got = self.same(score)
        self.assertGreater(loudest(got[:48000]), 3000)
        self.assertEqual(loudest(got[-1000:]), 0)       # and it has died away

    def test_the_rates(self):
        for at, rate in enumerate((8000, 44100, 96000, 192000)):
            with self.subTest(rate=rate):
                got = self.same(made_up(100 + at, PATCHES[at], 1.0), rate)
                self.assertGreater(loudest(got), 2000)

    def test_more_keys_than_voices(self):
        lines = ["0 patch PIPES", "0 tuning equal 19", "0 match 1"]
        lines += ["%.3f on %d %d" % (0.01 * k, k, 40 + k) for k in range(40)]
        lines += ["0.5 press %d 0.%d" % (k, k) for k in range(30, 40)]
        lines += ["%.3f off %d" % (0.8 + 0.01 * k, k) for k in range(40)]
        self.assertGreater(loudest(self.same("\n".join(lines) + "\n")), 5000)

    def test_tuned_and_not(self):
        """The tuning is heard, so the lines that set it are not just taken."""
        notes = "0 patch SINES\n0.1 on 1 50\n0.1 on 2 57.3\n1 off 1\n1 off 2\n"
        plain = self.same(notes)
        fifths = "0 tuning notes 701.955 1200\n0 match 1\n"
        heard = {}
        for lines in ("0 tuning equal 5\n0 match 1\n", "0 tuning equal 5\n0 match 0.5\n",
                      "0 tuning equal 5 1100\n0 match 1\n", "0 tuning equal 5\n0 match 1\n0 base 50.5\n",
                      fifths, fifths + "0 base 52.98\n", "0 tuning notes 386.314 701.955 1200\n0 match 1\n"):
            with self.subTest(lines=lines):
                heard[lines] = self.same(lines + notes)
                self.assertGreater(apart(heard[lines], plain), 500)
        # Which note a tuning begins at makes no difference to the sound while its steps are
        # all the same. Where they are not it does, and so do the notes themselves.
        self.assertGreater(apart(heard[fifths], heard[fifths + "0 base 52.98\n"]), 500)
        self.assertGreater(apart(heard[fifths], heard["0 tuning notes 386.314 701.955 1200\n0 match 1\n"]),
                           500)
        self.assertEqual(self.same(fifths + "0 base 62\n" + notes), heard[fifths])
        # and without a tuning there is nothing to be moved to
        self.assertEqual(self.same("0 tuning equal 5\n0 match 1\n0 tuning none\n" + notes), plain)
        self.assertEqual(self.same(fifths + "0 tuning none\n" + notes), plain)

    def test_how_hard_and_how_deep(self):
        """A key struck harder is louder, and so is one pressed further down
        in the patches that are held ones: what a line says of that gets to
        the instrument. (SINE is the one patch that is the same however it
        is played.)"""
        def level(score, begin, end):
            got = self.same(score)[begin:end]
            return sum(x * x for x in got) ** 0.5

        for patch in PATCHES:
            if patch == "SINE":
                continue
            with self.subTest(patch=patch):
                struck = [level("0 patch %s\n0 on 1 60 %d\n0.5 off 1\n" % (patch, v), 0, 24000)
                          for v in (1, 20, 64, 100, 127)]
                for softer, harder in zip(struck, struck[1:]):
                    self.assertGreater(harder, 1.05 * softer)
                self.assertGreater(struck[-1], 3 * struck[0])
        plain = "0 patch KEYS\n0 on 1 60\n0.5 off 1\n"
        self.assertEqual(self.same(plain), self.same(plain.replace("60\n", "60 100\n")))
        for patch in ("SWELL", "SINES", "REED", "PIPES", "HOLLOW"):
            with self.subTest(patch=patch):
                held = [level("0 patch %s\n0 on 1 60 64\n0.3 press 1 %s\n1 off 1\n" % (patch, p),
                              24000, 48000) for p in ("0", "0.5", "1")]
                self.assertGreater(held[1], 1.1 * held[0])
                self.assertGreater(held[2], 1.1 * held[1])

    def test_drum_tails_and_pitch(self):
        for patch in ("KICK", "TOM", "SNARE", "HI-HAT"):
            with self.subTest(patch=patch):
                start = f"0 patch {patch}\n0 tuning equal 19\n0 match 1\n0 on 1 48.63 120\n"
                long = self.same(start + "1 off 1\n")
                short = self.same(start + "0.015 off 1\n1 off 2\n")
                self.assertEqual(long[:48000], short[:48000])
                self.assertGreater(loudest(short[:4800]), 1000)
                self.assertEqual(loudest(short[-1000:]), 0)
                higher = self.same(start.replace("48.63", "49.26") + "1 off 1\n")
                self.assertGreater(apart(short, higher), 50)

    def test_asked_for_in_other_pieces(self):
        """However many samples are asked for at once, they are the same
        ones: also more than the program makes in one go."""
        score = made_up(7, "REED", 1.5)
        usual = played(score)
        for chunk in (1, 128, 4096, 4097, 10000):
            with self.subTest(chunk=chunk):
                got = played(score, 48000, chunk)
                self.assertLess(abs(len(got) - len(usual)), max(chunk, 256))
                self.assertGreater(min(len(got), len(usual)), 70000)
                self.assertEqual(apart(got, usual), 0)

    def test_a_score_that_is_wrong(self):
        with self.assertRaises(AssertionError) as caught:
            played("0 on 1 60\n0.1 on 2\n")
        self.assertIn("line 2: on: a key and a note", str(caught.exception))


# A line, and whether it is one: of these the two must think the same.
LINES = (
    ("on 1 60", True), ("on 1 60 127", True), ("on 4294967295 60.25 0", True),
    ("  on   1    60  ", True), ("on 1 60 # the first", True), ("on 1 6e1", True),
    ("on 1 -3.5", True), ("on +1 60", True), ("on 1 .5", True), ("on 1 60.", True),
    ("on", False), ("on 1", False), ("on -1 60", False), ("on 1.5 60", False),
    ("on 4294967296 60", False), ("on x 60", False), ("on 1 x", False),
    ("off 1", True), ("off 99", True), ("off", False), ("off 1.5", False), ("off -1", False),
    ("press 1 0.5", True), ("press 1 2", True), ("press 1", False), ("press x 1", False),
    ("alloff", True),
    ("patch KEYS", True), ("patch TINE EP", True), ("patch 0", True), ("patch 9", True),
    ("patch 13", True), ("patch 14", False), ("patch keys", False), ("patch", False), ("patch -1", False),
    ("patch TINE  EP", False),
    ("volume 1", True), ("volume 0", True), ("volume", False), ("volume loud", False),
    ("base 60", True), ("base -1000", True), ("base 1000", True), ("base 1000.5", False),
    ("base -1001", False), ("base", False),
    ("match 0", True), ("match 1", True), ("match 0.25", True), ("match 1.01", False),
    ("match -0.1", False), ("match", False),
    ("tuning none", True), ("tuning equal 12", True), ("tuning equal 1", True),
    ("tuning equal 256", True), ("tuning equal 13 1200.5", True), ("tuning equal 5 0.01", True),
    ("tuning equal 5 100000", True), ("tuning equal 5 1.2e3", True),
    ("tuning equal 0", False), ("tuning equal 257", False), ("tuning equal 12.5", False),
    ("tuning equal", False), ("tuning equal 5 0.001", False), ("tuning equal 5 100001", False),
    ("tuning equal 5 -1200", False), ("tuning", False), ("tuning odd", False),
    ("tuning notes 701.955 1200", True), ("tuning notes 1200", True), ("tuning notes 0.01", True),
    ("tuning notes -50 1300.5 1.2e3", True), ("tuning   notes  700\t1200  # fifths", True),
    ("tuning notes 100000 -100000 100000", True), ("tuning notes " + "5 " * 255 + "1200", True),
    ("tuning notes", False), ("tuning notes 0", False), ("tuning notes 0.009", False),
    ("tuning notes -1200", False), ("tuning notes 700 x 1200", False),
    ("tuning notes 700 1200x", False), ("tuning notes 700,1200", False),
    ("tuning notes nan", False), ("tuning notes 700 nan 1200", False),
    ("tuning notes 100001 1200", False), ("tuning notes 700 100001", False),
    ("tuning notes 1e40 1200", False), ("tuning notes 1e400 1200", False),
    ("tuning notes " + "5 " * 256 + "1200", False), ("tuning notes 700 0", False),
    ("louder", False), ("ON 1 60", False),
)

# Where this is the stricter of the two, or has less: a score may have what
# is not a number after its numbers, notes by their place in the tuning,
# scales from files, and an end before its last line.
ONLY_THERE = ("on 1 60 100 more", "on 1 60 100 5", "off 1 2", "press 1 0.5 x", "press 1 0.5 1",
              "alloff now", "alloff 1", "volume 1 2", "base 60 x", "base 60 61", "match 1 1",
              "tuning none at all", "tuning equal 12 1200 x", "tuning equal 12 1200 5",
              "on 1 nan", "on 1 60 inf", "volume nan", "press 1 nan", "on 0x10 60",
              "tuning equal 0x10", "tuning equal 12 0x4b0", "tuning notes 0x2be 1200",
              "deg 1 3", "end")


@unittest.skipUnless(NODE, "node is not installed")
class LinesTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.said = node("lines", json.dumps([line for line, _ in LINES] + list(ONLY_THERE)))

    def there(self, line):
        """Whether tests/synthsim.c takes the line."""
        done = subprocess.run([SYNTHSIM, os.devnull], input=("0 %s\n" % line).encode(),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        return done.returncode == 0

    def test_lines_that_are_and_are_not(self):
        for (line, right), got in zip(LINES, self.said["lines"]):
            with self.subTest(line=line):
                self.assertEqual(got is None, right, got)
                self.assertEqual(self.there(line), right)

    def test_what_only_a_score_may_have(self):
        for line, got in zip(ONLY_THERE, self.said["lines"][len(LINES):]):
            with self.subTest(line=line):
                self.assertIsNotNone(got)
                self.assertTrue(self.there(line))

    def test_what_is_wrong_with_a_line(self):
        why = dict(zip([line for line, _ in LINES], self.said["lines"]))
        self.assertEqual(why["on 1"], "on: a key and a note, and perhaps a velocity")
        self.assertEqual(why["off"], "off: a key")
        self.assertEqual(why["press 1"], "press: a key and a pressure")
        self.assertEqual(why["patch 14"], "patch: no such patch")
        self.assertEqual(why["volume"], "volume: a number")
        self.assertEqual(why["base"], "base: a note")
        self.assertEqual(why["match 1.01"], "match: 0 to 1")
        self.assertEqual(why["tuning equal 0"],
                         "tuning equal: 1 to 256 steps, and perhaps the period in cents")
        self.assertEqual(why["tuning odd"],
                         "tuning: equal and how many steps, notes and their cents, or none")
        for line in ("tuning notes", "tuning notes 700 x 1200", "tuning notes 700 0",
                     "tuning notes " + "5 " * 256 + "1200"):
            self.assertEqual(why[line], "tuning notes: 1 to 256 of them, each in cents above the "
                                        "first, and the last of them the period")
        self.assertEqual(why["louder"], "on, off, press, patch, volume, tuning, base, match or alloff")

    def test_nothing_on_a_line(self):
        self.assertEqual(node("lines", json.dumps(["", "   ", "# on 1 60", " \t# x", "\n"]))["lines"],
                         [None] * 5)

    def test_the_patches(self):
        listed = subprocess.run([SYNTHSIM, "-l"], stdout=subprocess.PIPE, timeout=60, check=True)
        names = [line.split(" ", 1)[1] for line in listed.stdout.decode().splitlines()]
        self.assertEqual(self.said["names"], names)
        self.assertEqual(tuple(names), PATCHES)

    def test_a_rate_that_no_sound_is_made_at(self):
        for rate in (7999, 192001):
            with self.subTest(rate=rate):
                with self.assertRaises(AssertionError) as caught:
                    node("lines", "[]", rate)
                self.assertIn("no sound can be made at %d samples a second" % rate,
                              str(caught.exception))
        self.assertEqual(node("lines", '["on 1 60"]', 192000)["lines"], [None])

    def test_it_needs_nothing_of_the_page(self):
        self.assertEqual(self.said["needs"], [])

    def test_what_the_script_calls_is_there(self):
        with open(SCRIPT) as f:
            called = set(re.findall(r"\bc\.(\w+)", f.read()))
        self.assertGreater(len(called), 12)
        self.assertLessEqual(called, set(self.said["gives"]))


QUANTUM = 128       # the samples a browser wants at once


def float32(x):
    return struct.unpack("f", struct.pack("f", x))[0]


@unittest.skipUnless(NODE, "node is not installed")
class WorkletTest(unittest.TestCase):
    """The script as a browser's audio thread has it."""

    def run_steps(self, steps, rate=48000):
        said, raw = node("worklet", json.dumps(steps), rate, raw=True)
        return said[0], said[1:], raw

    def as_score(self, steps, rate=48000):
        """The steps as a score: a line is said at the sample that the
        runs before it have come to. A score's keys all go up after its
        last line, so the last line of this one comes when the steps are
        over, and is one that does nothing: up goes a key that is not down."""
        lines, frames = [], 0
        for step in steps:
            if "say" in step:
                lines += ["%.9f %s" % (frames / rate, line) for line in step["say"].split("\n")
                          if line.strip() and not step.get("wrong")]
            elif step["channels"]:
                frames += step["run"] * step["size"]
        lines.append("%.9f off 4000000000" % (frames / rate))
        return "\n".join(lines) + "\n", frames

    def test_how_it_begins(self):
        first, _, raw = self.run_steps([])
        self.assertEqual(first, {"name": "piano-sound", "sent": []})
        self.assertEqual(len(raw), 0)

    def test_what_is_said_is_played(self):
        steps = [{"run": 10, "channels": 2, "size": QUANTUM},
                 {"say": "patch PLUCK"}, {"say": "on 1 60\non 2 67.02 90"},
                 {"run": 100, "channels": 2, "size": QUANTUM},
                 {"say": "tuning equal 7\nmatch 1\nbase 57"}, {"say": "press 1 0.7\n\non 3 52\n"},
                 {"run": 150, "channels": 2, "size": QUANTUM},
                 {"say": "volume 0.5\noff 1"}, {"say": "patch SINES"}, {"say": "on 4 72"},
                 {"run": 200, "channels": 2, "size": QUANTUM},
                 {"say": "alloff"},
                 {"run": 40, "channels": 2, "size": QUANTUM}]
        _, answers, raw = self.run_steps(steps)
        score, frames = self.as_score(steps)
        self.assertEqual(len(raw), frames)
        there = native(score)
        self.assertGreater(len(there), frames)
        self.assertLessEqual(apart(raw, there), NEAR)
        self.assertGreater(loudest(raw), 3000)
        for step, answer in zip(steps, answers):
            if "run" in step:
                self.assertEqual((answer["on"], answer["same"]), (True, True))
            self.assertEqual([m for m in answer["sent"] if "level" not in m], [])

    def test_the_level(self):
        """Twenty times a second: the loudest sample since the last time."""
        for rate, every in ((48000, 19), (44100, 18), (8000, 4)):
            with self.subTest(rate=rate):
                steps = [{"run": every - 1, "channels": 1, "size": QUANTUM},
                         {"run": 1, "channels": 1, "size": QUANTUM},
                         {"say": "on 1 60"},
                         {"run": 10 * every + 3, "channels": 1, "size": QUANTUM}]
                _, answers, raw = self.run_steps(steps, rate)
                self.assertEqual(answers[0]["sent"], [])
                self.assertEqual(answers[1]["sent"], [{"level": 0}])
                levels = [m["level"] for m in answers[3]["sent"]]
                self.assertEqual(len(levels), 10)
                for at, level in enumerate(levels):
                    span = raw[(at + 1) * every * QUANTUM:(at + 2) * every * QUANTUM]
                    self.assertEqual(round(float32(level * 32767)), loudest(span))
                self.assertGreater(max(levels), 0.05)

    def test_a_line_that_is_not_one(self):
        steps = [{"say": "on 1 60"}, {"run": 30, "channels": 2, "size": QUANTUM},
                 {"say": "on 2", "wrong": True}, {"say": "louder\n\noff 1.5\n", "wrong": True},
                 {"say": "tuning equal 300", "wrong": True}, {"say": "patch 44", "wrong": True},
                 {"say": "match 2", "wrong": True}, {"say": "base 2000", "wrong": True},
                 {"run": 60, "channels": 2, "size": QUANTUM},
                 {"say": "on 5 66\nnope\non 6 69"},
                 {"run": 60, "channels": 2, "size": QUANTUM}]
        _, answers, raw = self.run_steps(steps)
        self.assertEqual(answers[2]["sent"],
                         [{"wrong": "on: a key and a note, and perhaps a velocity", "line": "on 2"}])
        self.assertEqual([m["line"] for m in answers[3]["sent"]], ["louder", "off 1.5"])
        self.assertEqual([len(a["sent"]) for a in answers[4:8]], [1, 1, 1, 1])
        self.assertEqual([m["line"] for m in answers[9]["sent"]], ["nope"])
        # and nothing came of them: the sound is that of the lines that are right
        steps[9] = {"say": "on 5 66\non 6 69"}
        score, frames = self.as_score(steps)
        self.assertEqual(len(raw), frames)
        self.assertLessEqual(apart(raw, native(score)), NEAR)
        self.assertGreater(loudest(raw[-2000:]), 3000)

    def test_channels(self):
        """One, or many: each gets the sound. None: then none is made."""
        for channels in (1, 2, 6):
            with self.subTest(channels=channels):
                steps = [{"say": "on 1 60"}, {"run": 50, "channels": channels, "size": QUANTUM},
                         {"run": 7, "channels": 0, "size": QUANTUM}, {"say": "on 2 64"},
                         {"run": 50, "channels": channels, "size": QUANTUM}]
                _, answers, raw = self.run_steps(steps)
                self.assertEqual([(a["on"], a["same"]) for a in answers if "on" in a],
                                 [(True, True)] * 3)
                self.assertEqual(answers[2]["sent"], [])
                score, frames = self.as_score(steps)
                self.assertEqual((len(raw), frames), (100 * QUANTUM, 100 * QUANTUM))
                self.assertLessEqual(apart(raw, native(score)), NEAR)

    def test_another_size(self):
        """A browser may want other than 128 at once."""
        steps = [{"say": "patch REED\non 1 60"}, {"run": 3, "channels": 2, "size": 5000},
                 {"say": "on 2 67"}, {"run": 40, "channels": 2, "size": 512}]
        _, answers, raw = self.run_steps(steps)
        score, frames = self.as_score(steps)
        self.assertEqual(len(raw), frames)
        self.assertLessEqual(apart(raw, native(score)), NEAR)
        self.assertEqual(len(answers[1]["sent"]), 3)        # 5000 is more than a twentieth of a second

    def test_practice_metronome(self):
        start = {"practice": {"action": "start", "bpm": 240, "bars": 1, "click": False}}
        steps = [{"say": start}, {"run": 16, "channels": 2, "size": 500},
                 {"say": {"practice": {"action": "stop"}}}, {"run": 1, "channels": 2, "size": 20}]
        _, answers, raw = self.run_steps(steps, rate=8000)
        beats = [m["practice"]["beat"] for m in answers[1]["sent"] if "practice" in m]
        self.assertEqual(beats, [1, 2, 3, 4])
        for start in range(0, 8000, 2000):
            self.assertGreater(loudest(raw[start:start + 200]), 1500)
            self.assertEqual(loudest(raw[start + 200:start + 2000]), 0)
        self.assertNotEqual(raw[:200], raw[2000:2200])   # beat one is accented
        self.assertEqual(loudest(raw[8000:]), 0)

    def test_a_loop_repeats_only_the_live_sound(self):
        record = {"action": "record", "bpm": 240, "bars": 1, "click": False}
        def run(size):
            return {"run": 1, "channels": 2, "size": size}
        steps = [{"say": {"practice": record}}, run(8000), run(2000),
                 {"say": "patch HI-HAT\non 1 48.63 127"}, run(6000),
                 run(8000), run(8000), {"say": {"practice": {"action": "stop"}}}, run(20)]
        _, answers, wave = self.run_steps(steps, rate=8000)
        self.assertGreater(loudest(wave[:200]), 1500)                 # count-in even with click off
        self.assertEqual(loudest(wave[8000:10000]), 0)
        self.assertGreater(loudest(wave[10000:11000]), 1000)
        # The playback comes back at a little over half the original level.
        self.assertLessEqual(apart(wave[16000:24000], [round(0.58 * x) for x in wave[8000:16000]]), 1)
        self.assertEqual(wave[16000:24000], wave[24000:32000])
        self.assertEqual(loudest(wave[32000:]), 0)
        self.assertIn({"take": {"rate": 8000, "frames": 8000}}, answers[5]["sent"])
        self.assertTrue(answers[7]["sent"][0]["practice"]["stored"])

    def test_five_bars_in_seven_eight(self):
        rate, bpm = 8000, 137
        beat_frames = rate * 60 * 4 / (bpm * 8)

        def frame(beat):
            return math.floor(beat * beat_frames + 0.5)

        def run(frames):
            return {"run": 1, "channels": 2, "size": frames}

        count_in, take = frame(7), frame(35)
        record = {"action": "record", "bpm": bpm, "beats": 7, "unit": 8, "bars": 5}
        steps = [{"say": {"practice": record}}, run(count_in), run(take), run(take), run(1)]
        _, answers, wave = self.run_steps(steps, rate=rate)
        seen = [[(p["mode"], p["beat"], p["bar"]) for p in
                 (m["practice"] for m in answer["sent"] if "practice" in m)]
                for answer in answers[1:]]
        self.assertEqual(seen[0], [("count-in", beat, 1) for beat in range(1, 8)])
        for mode, beats in zip(("recording", "playing"), seen[1:3]):
            self.assertEqual(beats, [(mode, beat, bar) for bar in range(1, 6) for beat in range(1, 8)])
        self.assertEqual(seen[3], [("playing", 1, 1)])
        self.assertIn({"take": {"rate": rate, "frames": take}}, answers[3]["sent"])
        self.assertEqual(wave[count_in:count_in + take], wave[count_in + take:count_in + 2 * take])
        accent, tap = wave[:200], wave[frame(1):frame(1) + 200]
        self.assertGreater(loudest(accent), 1500)
        self.assertNotEqual(accent, tap)
        for beat in range(35):
            start = count_in + frame(beat)
            self.assertEqual(wave[start:start + 200], accent if beat % 7 == 0 else tap)

    def test_grouped_accents_and_invalid_grouping(self):
        start = {"action": "start", "bpm": 240, "beats": 7, "unit": 8, "grouping": "2+2+3"}
        bad = dict(start, grouping="3+3")
        steps = [{"say": {"practice": bad}}, {"say": {"practice": start}},
                 {"run": 2, "channels": 1, "size": 7000}]
        _, answers, wave = self.run_steps(steps, rate=8000)
        self.assertIn("add up to 7", answers[0]["sent"][0]["practiceError"])
        beats = [m["practice"] for m in answers[2]["sent"] if "practice" in m]
        self.assertEqual([b["beat"] for b in beats if b["group"]], [3, 5, 3, 5])
        accent, tap, group = (wave[at:at + 200] for at in (0, 1000, 2000))
        self.assertNotIn(group, [tap, accent])
        self.assertEqual(wave[4000:4200], group)
        self.assertEqual(wave[:7000], wave[7000:])

    def test_overdub_adds_one_pass_and_undo_restores_the_take(self):
        def run(frames):
            return {"run": 1, "channels": 2, "size": frames}

        def practice(action, **options):
            return {"say": {"practice": {"action": action, **options}}}

        steps = [practice("record", bpm=240, bars=1, click=False), run(8000), run(1000),
                 {"say": "patch HI-HAT\non 1 48.63 127"}, run(7000), run(1000),
                 practice("overdub"), run(7000), run(4000),
                 {"say": "on 2 53.63 127"}, run(4000), run(8000), practice("undo"), run(8000)]
        _, answers, wave = self.run_steps(steps, rate=8000)
        self.assertEqual(answers[6]["sent"][0]["practice"]["mode"], "armed")
        self.assertEqual(answers[8]["sent"][0]["practice"]["mode"], "overdubbing")
        self.assertTrue(next(m["practice"]["undo"] for m in answers[11]["sent"] if "practice" in m))
        old = wave[16000:24000]
        new = wave[32000:40000]
        self.assertGreater(loudest(old[1000:2000]), 500)
        self.assertEqual(old[:3000], new[:3000])
        self.assertEqual(loudest(old[4000:5000]), 0)
        self.assertGreater(loudest(new[4000:5000]), 500)
        self.assertEqual(old, wave[40000:48000])

    def test_an_oversized_take_leaves_the_metronome_running(self):
        start = {"action": "start", "bpm": 120, "beats": 7, "unit": 8}
        record = dict(start, action="record", bars=1_000_000)
        steps = [{"say": {"practice": start}}, {"say": {"practice": record}},
                 {"run": 1, "channels": 1, "size": 1}]
        _, answers, _ = self.run_steps(steps, rate=8000)
        self.assertIn("up to 599 bars", answers[1]["sent"][0]["practiceError"])
        self.assertEqual(answers[2]["sent"][0]["practice"]["mode"], "click")


TRIED = ["tuning notes 240 480 720 960 1200", "base 60"]    # a scale the page tries
OWN = ["tuning equal 12 1200", "base 48"]                   # and what the keys play


@unittest.skipUnless(NODE, "node is not installed")
class WorkerTest(unittest.TestCase):
    """The script as the page's worker has it: what pianotool says and what
    the page says, on their way to the instrument."""

    LISTEN = {"page": {"port": True, "listen": True}}

    def run_steps(self, steps):
        return node("worker", json.dumps(steps))

    def test_nothing_is_asked_for_before_it_is_told_to_listen(self):
        answers = self.run_steps([{"page": {"port": True}},
                                  {"page": {"say": ["on 1 60 90", "off 1"]}},
                                  {"page": {"port": None}}, {"page": {"say": ["on 2 60"]}}])
        self.assertEqual([a["asked"] for a in answers], [[]] * 4)
        self.assertEqual([a["ports"] for a in answers], [[[]], [["on 1 60 90\noff 1"]], [[]], [[]]])
        self.assertEqual([a["page"] for a in answers], [[]] * 4)

    def test_what_pianotool_says(self):
        """Its lines go to the instrument, all of them at once, and all it
        says goes to the page as it came."""
        first = {"lines": ["patch 3", "volume 0.5"] + OWN, "plays": "twelve steps"}
        said = [first, {"level": 3}, {"lines": []}, {"lines": ["on 7 60 100"]}]
        answers = self.run_steps([self.LISTEN] + [{"stream": each} for each in said])
        self.assertEqual([a["asked"] for a in answers], [[["sound", True]]] * 5)
        self.assertEqual([a["ports"] for a in answers],
                         [[[]], [["patch 3\nvolume 0.5\n" + "\n".join(OWN)]], [[]], [[]],
                          [["on 7 60 100"]]])
        self.assertEqual([a["page"] for a in answers], [[]] + [[each] for each in said])

    def test_where_the_lines_go(self):
        """To the port the page named last, or nowhere. The page is shown
        them wherever they go."""
        steps = [{"page": {"listen": True}}, {"stream": {"lines": ["on 1 60"]}},
                 {"page": {"port": True}}, {"stream": {"lines": ["on 2 60"]}},
                 {"page": {"port": True}}, {"stream": {"lines": ["on 3 60"]}},
                 {"page": {"port": None}}, {"stream": {"lines": ["on 4 60"]}},
                 {"page": {"say": ["on 5 60"]}}, {"page": {"tried": TRIED}}, {"lost": True}]
        answers = self.run_steps(steps)
        self.assertEqual([a["ports"] for a in answers],
                         [[], [], [[]], [["on 2 60"]], [[], []], [[], ["on 3 60"]]]
                         + [[[], []]] * 5)
        self.assertEqual([a["page"] for a in answers],
                         [[], [{"lines": ["on 1 60"]}], [], [{"lines": ["on 2 60"]}], [],
                          [{"lines": ["on 3 60"]}], [], [{"lines": ["on 4 60"]}], [], [],
                          [{"lines": ["alloff"]}]])
        self.assertEqual([a["asked"] for a in answers], [[["sound", True]]] * 11)

    def test_pianotool_is_heard_no_more(self):
        """No note is left to sound. The browser asks again by itself, so
        the script does not, and what comes then is taken as before."""
        answers = self.run_steps([self.LISTEN, {"stream": {"lines": ["on 1 60"]}}, {"lost": True},
                                  {"stream": {"lines": ["patch 2"]}}])
        self.assertEqual(answers[2], {"ports": [["alloff"]], "page": [{"lines": ["alloff"]}],
                                      "asked": [["sound", True]]})
        self.assertEqual(answers[3]["ports"], [["patch 2"]])

    def test_a_tuning_that_is_tried(self):
        """The instrument has it for as long as it is tried, whatever
        pianotool says of a tuning meanwhile, and after that what pianotool
        said last."""
        again = "\n" + "\n".join(TRIED)
        steps = [self.LISTEN, {"stream": {"lines": ["patch 3"] + OWN}},
                 {"page": {"tried": TRIED}},
                 {"page": {"say": ["on 4294967040 60 90"]}},
                 {"stream": {"lines": ["on 7 62 100"]}},         # a key: nothing of a tuning
                 {"stream": {"lines": ["alloff", "tuning notes 100 1200", "base 50"]}},
                 {"stream": {"lines": ["base 51"]}},
                 {"stream": {"lines": ["tuning equal 5"]}},
                 {"page": {"tried": ["tuning none", "base 30"]}},  # another one is tried
                 {"stream": {"lines": ["base 52", "on 7 62 100"]}},
                 {"page": {"tried": None}},
                 {"stream": {"lines": ["tuning equal 7", "base 53"]}},
                 {"page": {"tried": None}}]
        answers = self.run_steps(steps)
        self.assertEqual([a["ports"][0] for a in answers],
                         [[], ["patch 3\n" + "\n".join(OWN)], ["\n".join(TRIED)],
                          ["on 4294967040 60 90"], ["on 7 62 100"],
                          ["alloff\ntuning notes 100 1200\nbase 50" + again], ["base 51" + again],
                          ["tuning equal 5" + again], ["tuning none\nbase 30"],
                          ["base 52\non 7 62 100\ntuning none\nbase 30"],
                          ["tuning equal 5\nbase 52"], ["tuning equal 7\nbase 53"],
                          ["tuning equal 7\nbase 53"]])
        # the page is shown what pianotool said, and not what was put after it
        self.assertEqual([a["page"] for a in answers[5:8]],
                         [[step["stream"]] for step in steps[5:8]])

    def test_a_tuning_and_notes_in_one(self):
        answers = self.run_steps([self.LISTEN, {"page": {"tried": TRIED, "say": ["on 1 60"]}}])
        self.assertEqual(answers[1]["ports"], [["\n".join(TRIED), "on 1 60"]])

    def test_what_pianotool_has_not_said(self):
        """When no more is tried, a tuning or a base that pianotool did not
        say is the one an instrument begins with."""
        for said, then in (([], "tuning none\nbase 60"),
                           (["tuning equal 5"], "tuning equal 5\nbase 60"),
                           (["base 40"], "tuning none\nbase 40"),
                           (["tuned 5", "bases 40", "press 1 0.5"], "tuning none\nbase 60"),
                           (OWN + ["tuning equal 6", "base 41"], "tuning equal 6\nbase 41")):
            with self.subTest(said=said):
                answers = self.run_steps([self.LISTEN, {"stream": {"lines": ["patch 1"] + said}},
                                          {"page": {"tried": TRIED}}, {"page": {"tried": None}}])
                self.assertEqual(answers[3]["ports"], [[then]])

    def test_a_new_instrument(self):
        """Told to listen again, it asks pianotool anew, which says it all
        from the start, and listens to the old no more. Nothing is left of
        what was tried, nor of what pianotool said to the one before."""
        steps = [self.LISTEN, {"stream": {"lines": OWN}}, {"page": {"tried": TRIED}},
                 self.LISTEN, {"stream": {"lines": ["patch 1", "tuning equal 5", "base 40"]}},
                 self.LISTEN, {"stream": {"lines": ["patch 1"]}},
                 {"page": {"tried": TRIED}}, {"page": {"tried": None}}]
        answers = self.run_steps(steps)
        self.assertEqual([a["asked"] for a in answers[2:6]],
                         [[["sound", True]]] + [[["sound", False], ["sound", True]]] * 2
                         + [[["sound", False], ["sound", False], ["sound", True]]])
        self.assertEqual([a["ports"] for a in answers[3:]],
                         [[[], []], [[], ["patch 1\ntuning equal 5\nbase 40"]], [[], [], []],
                          [[], [], ["patch 1"]], [[], [], ["\n".join(TRIED)]],
                          [[], [], ["tuning none\nbase 60"]]])


if __name__ == "__main__":
    unittest.main()
