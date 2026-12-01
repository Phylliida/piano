#!/usr/bin/env python3
"""Tests for tests/synthsim.c, tools/synth_demo.py and tools/synth_bank.py.

    python3 tests/test_synthsim.py        (or: make test-tools)

The instrument itself is tested in C (tests/test_synth.c), and so is the
reading of DX7 voice files (tests/test_syx.c). This is about what stands
around them on a PC: that synthsim reads a score as its comment says it
does, says which line is wrong when one is, and writes a WAV file a player
will take; that it takes its patches from a voice file when it is given
one, and a tuning from a score or a Scala scale file; that the scores
tools/synth_demo.py writes are scores; and that tools/synth_bank.py plays
the voices of a voice file, each into its file.

Without build/host/synthsim (`make test-tools` builds it) all is skipped.
"""

import os
import struct
import subprocess
import sys
import tempfile
import unittest
import wave

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
FIRMWARE = os.path.normpath(os.path.join(HERE, ".."))
sys.path.insert(0, os.path.join(FIRMWARE, "tools"))

import synth_demo  # noqa: E402

SYNTHSIM = os.path.join(FIRMWARE, "build", "host", "synthsim")


def run(score, *args, name="out.wav"):
    """synthsim on a score: how it ended, what it said, and the file's bytes
    (None if there is no file)."""
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, name)
        done = subprocess.run([SYNTHSIM] + list(args) + [path], input=score.encode(),
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=120)
        data = None
        if os.path.exists(path):
            with open(path, "rb") as f:
                data = f.read()
        return done.returncode, done.stderr.decode(), data


def sound(data):
    """A WAV file's rate, and its left and right channels as numbers."""
    with tempfile.TemporaryDirectory() as d:
        path = os.path.join(d, "x.wav")
        with open(path, "wb") as f:
            f.write(data)
        with wave.open(path) as w:
            assert (w.getnchannels(), w.getsampwidth()) == (2, 2)
            raw = w.readframes(w.getnframes())
            rate = w.getframerate()
    both = struct.unpack("<%dh" % (len(raw) // 2), raw)
    return rate, both[0::2], both[1::2]


def rises(x):
    """How many times the wave goes up through zero."""
    return sum(1 for a, b in zip(x, x[1:]) if a < 0 <= b)


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class SynthsimTest(unittest.TestCase):
    def good(self, score, *args):
        code, said, data = run(score, *args)
        self.assertEqual((code, said[:10]), (0, "synthsim: "), said)
        return data

    def bad(self, score, line, word):
        code, said, _ = run(score)
        self.assertEqual(code, 1, said)
        self.assertTrue(said.startswith("synthsim: line %d: " % line), said)
        self.assertIn(word, said)

    def test_lists_its_patches(self):
        done = subprocess.run([SYNTHSIM, "-l"], stdout=subprocess.PIPE, timeout=60)
        self.assertEqual(done.returncode, 0)
        lines = done.stdout.decode().splitlines()
        self.assertGreaterEqual(len(lines), 4)
        for i, line in enumerate(lines):
            number, name = line.split(" ", 1)
            self.assertEqual(int(number), i)
            self.assertTrue(name.strip())
        self.assertIn("0 TINE EP", lines)
        # the ones of sines are numbered on from the FM ones
        self.assertEqual(lines[5:], ["5 KEYS", "6 PLUCK", "7 PIPES", "8 HOLLOW", "9 BELL"])

    def test_patches_of_sines(self):
        chord = "0 on 1 48 90\n0 on 2 55 90\n0.2 press 1 0.8\n0.5 off 1\n0.5 off 2\n1 end\n"
        pipes = self.good("0 patch PIPES\n" + chord)
        _, left, right = sound(pipes)
        self.assertEqual(left, right)
        self.assertGreater(max(left[:24000]), 300)
        self.assertEqual(self.good("0 patch 7\n" + chord), pipes)
        self.assertNotEqual(self.good("0 patch KEYS\n" + chord), pipes)
        self.assertNotEqual(self.good("0 patch 6\n" + chord), pipes)
        played = [self.good("0 patch %d\n" % n + chord) for n in range(5, 10)]
        self.assertEqual(len(set(played)), 5)
        for n, name in enumerate(("KEYS", "PLUCK", "PIPES", "HOLLOW", "BELL")):
            self.assertEqual(self.good("0 patch %s\n" % name + chord), played[n], name)
        # PIPES is one that listens to how far down a key is
        self.assertNotEqual(self.good("0 patch PIPES\n" + chord.replace("0.2 press 1 0.8\n", "")),
                            pipes)
        # from sines to FM and back, in one score
        both = self.good("0 patch PIPES\n0 on 1 60\n0.3 off 1\n0.5 patch TINE EP\n0.5 on 1 60\n"
                         "0.8 off 1\n1 patch 9\n1 on 1 60\n1.3 off 1\n2 end\n")
        _, left, _ = sound(both)
        for at in (0.1, 0.6, 1.1):
            self.assertGreater(max(left[int(at * 48000):int(at * 48000) + 4800]), 300, at)

    def test_shows_a_patch_of_sines(self):
        for patch in ("PIPES", "7"):
            done = subprocess.run([SYNTHSIM, "-s", patch], stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, timeout=60)
            self.assertEqual((done.returncode, done.stderr), (0, b""))
            lines = done.stdout.decode().splitlines()
            self.assertEqual(lines[:2], ["PIPES", "sines: 16 partials"])
            self.assertEqual(lines[2].split()[:5], "tilt 9 dB an octave:".split())
            self.assertEqual(len(lines), 6 + 16)
            self.assertEqual(lines[5].split(), ["partial", "ratio", "cents", "level"])
            self.assertEqual(lines[6].split(), ["1", "1.0000", "0.00", "0.0"])
            self.assertEqual(lines[8].split()[:3], ["3", "3.0000", "1901.96"])

    def test_usage(self):
        for args in ([], ["-r", "48000"], ["a.wav", "b.wav"], ["-x"], ["-t"], ["-t", "a.scl", "b"],
                     ["-l", "-t", "a.scl"], ["-t", "a.scl", "-s", "0"]):
            done = subprocess.run([SYNTHSIM] + args, stdin=subprocess.DEVNULL,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
            self.assertEqual(done.returncode, 2, args)
            self.assertIn("usage", done.stderr.decode())
        for rate in ("100", "1e9", "what"):
            code, said, _ = run("", "-r", rate)
            self.assertEqual(code, 1, rate)
            self.assertIn("rate", said)

    def test_the_file_is_a_wav_file(self):
        data = self.good("0 patch SINE\n0 on 1 69\n0.5 off 1\n1.0 end\n")
        self.assertEqual(len(data), 44 + 48000 * 4)
        self.assertEqual(data[0:4] + data[8:16], b"RIFFWAVEfmt ")
        self.assertEqual(struct.unpack("<I", data[4:8])[0], len(data) - 8)
        self.assertEqual(struct.unpack("<IHHIIHH", data[16:36]), (16, 1, 2, 48000, 192000, 4, 16))
        self.assertEqual(data[36:40], b"data")
        self.assertEqual(struct.unpack("<I", data[40:44])[0], len(data) - 44)
        rate, left, right = sound(data)
        self.assertEqual(rate, 48000)
        self.assertEqual(left, right)
        self.assertGreater(max(left[:24000]), 300)
        self.assertLess(max(abs(v) for v in left[40000:]), 4)       # let go at 0.5 s

    def test_the_times_are_the_scores(self):
        # nothing before the note, the note from its line on, and the pitch
        data = self.good("0 patch SINE\n0.25 on 1 69 100\n1.5 end\n")
        _, left, _ = sound(data)
        self.assertEqual(len(left), 72000)
        self.assertEqual(max(abs(v) for v in left[:12000]), 0)
        self.assertGreater(max(abs(v) for v in left[12000:12100]), 0)
        self.assertIn(rises(left[24000:72000]), (439, 440, 441))

    def test_another_rate(self):
        data = self.good("0 patch SINE\n0 on 1 69\n1.5 end\n", "-r", "32000")
        rate, left, _ = sound(data)
        self.assertEqual((rate, len(left)), (32000, 48000))
        self.assertIn(rises(left[16000:48000]), (439, 440, 441))

    def test_without_an_end_the_notes_die_away(self):
        data = self.good("0 patch TINE EP\n0 on 1 60\n0 on 2 64\n0.3 press 1 0.5\n")
        _, left, _ = sound(data)
        self.assertGreater(len(left), 0.4 * 48000)      # the keys went up at 0.3 s
        self.assertLess(len(left), 10 * 48000)
        self.assertEqual(max(abs(v) for v in left[-2000:]), 0)
        self.assertEqual(len(self.good("")), 44 + 2400 * 4)

    def test_what_a_score_may_look_like(self):
        plain = "0 patch TINE EP\n0 volume 0.5\n0.1 on 3 62.5 90\n0.2 press 3 0.4\n0.4 off 3\n0.6 end\n"
        dressed = ("# a comment\n\n   0  patch   TINE EP   \t\r\n0 volume 0.5 # half\r\n"
                   "\t0.1 on 3 62.5 90\r\n0.2   press 3 0.4\n   \n0.4 off 3#\n0.6 end\n0.1 nonsense\n")
        want = self.good(plain)
        self.assertEqual(self.good(dressed), want)
        self.assertEqual(self.good(plain.replace("patch TINE EP", "patch 0")), want)
        self.assertNotEqual(self.good(plain.replace("patch TINE EP", "patch 1")), want)
        self.assertNotEqual(self.good(plain.replace("volume 0.5", "volume 1")), want)
        self.assertNotEqual(self.good(plain.replace("62.5 90", "62.5 60")), want)
        self.assertNotEqual(self.good(plain.replace("62.5 90", "62.4 90")), want)
        self.assertNotEqual(self.good(plain.replace("0.4 off 3", "0.3 off 3")), want)
        # SWELL is the patch that listens to how far down a key is
        plain = plain.replace("TINE EP", "SWELL")
        self.assertNotEqual(self.good(plain.replace("0.2 press 3 0.4\n", "")), self.good(plain))
        self.assertNotEqual(self.good(plain.replace("press 3 0.4", "press 3 0.6")), self.good(plain))
        self.assertEqual(self.good(plain.replace("press 3 0.4", "press 4 0.4")),
                         self.good(plain.replace("0.2 press 3 0.4\n", "")))
        # a velocity left out is 100
        self.assertEqual(self.good(plain.replace("62.5 90", "62.5")),
                         self.good(plain.replace("62.5 90", "62.5 100")))
        # alloff lets every key go
        self.assertEqual(self.good("0 on 1 60\n0 on 2 67\n0.3 alloff\n1 end\n"),
                         self.good("0 on 1 60\n0 on 2 67\n0.3 off 1\n0.3 off 2\n1 end\n"))

    def test_a_wrong_line_is_named(self):
        self.bad("0 on 1 60\n0.5 hum 1\n", 2, "on, deg, off, press")
        self.bad("0 on 1 60\n\n# two\n0.5 on 1\n", 4, "on:")
        self.bad("0 on -1 60\n", 1, "on:")
        self.bad("0 on nan 60\n", 1, "on:")
        self.bad("0 on 1.5 60\n", 1, "on:")
        self.bad("0 on 1e12 60\n", 1, "on:")
        self.bad("0 off\n", 1, "off:")
        self.bad("0 off nan\n", 1, "off:")
        self.bad("0 press 1\n", 1, "press:")
        self.bad("0 press inf 1\n", 1, "press:")
        self.bad("0 volume\n", 1, "volume:")
        self.bad("0 patch NO SUCH\n", 1, "patch:")
        self.bad("0 patch 99\n", 1, "patch:")
        self.bad("0 patch\n", 1, "patch:")
        self.bad("1 on 1 60\n0.5 off 1\n", 2, "backwards")
        self.bad("4000 on 1 60\n", 1, "backwards")
        self.bad("nan on 1 60\n", 1, "backwards")
        self.bad("0.5\n", 1, "a time")
        self.bad("on 1 60\n", 1, "a time")
        self.bad("0 on 1 60\n# " + "long " * 1000 + "\n", 2, "longer")
        self.bad("0 on 1 60\n0 on 2 " + " " * 4400 + "62\n", 2, "longer")
        self.good("0 on 1 60\n# " + "long " * 800 + "\n0  " + " " * 4300 + "off 1 # the most\n")

    def test_a_key_is_any_whole_number(self):
        score = "0 on 1 60\n0.1 press 1 0.5\n0.2 on 2 67\n0.4 off 1\n1 end\n"
        played = self.good(score)
        for key in ("0", "4294967295", "3e9", "7.0"):
            self.assertEqual(self.good(score.replace(" 1 ", " %s " % key).replace("off 1", "off " + key)),
                             played, key)
        self.assertNotEqual(self.good(score.replace("off 1", "off 3")), played)


SCALE = b"! fifths.scl\n!\nFifths and octaves\n 2\n!\n 3/2\n 2/1\n"


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class TunedTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def file(self, data, name="a scale.scl"):
        path = os.path.join(self.dir.name, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def said(self, *args):
        done = subprocess.run([SYNTHSIM] + list(args), stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        return done.returncode, done.stdout.decode(), done.stderr.decode()

    def good(self, score):
        code, said, data = run(score)
        self.assertEqual((code, said[:10]), (0, "synthsim: "), said)
        return data

    def bad(self, score, line, word):
        code, said, _ = run(score)
        self.assertEqual(code, 1, said)
        self.assertTrue(said.startswith("synthsim: line %d: " % line), said)
        self.assertIn(word, said)

    def plays(self, score, hz):
        """A score for one key of SINE, which is one sine: its pitch."""
        _, left, _ = sound(self.good("0 patch SINE\n" + score + "1.5 end\n"))
        self.assertGreater(max(left[-48000:]), 300, score)
        self.assertLessEqual(abs(rises(left[-48000:]) - hz), 1.01, score)

    def test_the_notes_of_equal_steps(self):
        five = "0 tuning equal 5\n"
        self.plays(five + "0 base 69\n0 deg 1 0\n", 440)
        self.plays(five + "0 base 57\n0 deg 1 5\n", 440)           # five steps are an octave
        self.plays(five + "0 base 69\n0 deg 1 -5\n", 220)
        self.plays(five + "0 base 69\n0 deg 1 2\n", 440 * 2 ** (2 / 5))
        self.plays(five + "0 base 69\n0 deg 1 -1\n", 440 * 2 ** (-1 / 5))
        self.plays(five + "0 deg 1 0\n", 261.63)                    # the base is 60 unless said
        self.plays("0 base 69\n" + five + "0 deg 1 5\n", 880)       # in either order
        # thirteen steps to a twelfth, which is three times the frequency
        twelfth = "0 tuning equal 13 1901.955\n0 base 69\n"
        self.plays(twelfth + "0 deg 1 13\n", 1320)
        self.plays(twelfth + "0 deg 1 -13\n", 440 / 3)
        self.plays(twelfth + "0 deg 1 1\n", 440 * 3 ** (1 / 13))
        # the last tuning that was said is the one
        self.plays(five + "0 tuning equal 7\n0 base 69\n0 deg 1 7\n", 880)

    def test_with_no_tuning_they_are_semitones(self):
        self.plays("0 deg 1 9\n", 440)
        self.plays("0 base 57\n0 deg 1 12\n", 440)
        self.plays("0 base 69.5\n0 deg 1 -1\n", 440 * 2 ** (-0.5 / 12))
        self.plays("0 tuning equal 5\n0 tuning none\n0 base 57\n0 deg 1 12\n", 440)
        self.plays("0 tuning none\n0 deg 1 9\n", 440)

    def test_a_tuning_is_for_deg_alone(self):
        self.plays("0 tuning equal 5\n0 base 30\n0 match 1\n0 on 1 69\n", 440)

    def test_a_velocity(self):
        tuned = "0 patch TINE EP\n0 tuning equal 5\n"
        self.assertEqual(self.good(tuned + "0 deg 1 3\n1 end\n"),
                         self.good(tuned + "0 deg 1 3 100\n1 end\n"))
        self.assertNotEqual(self.good(tuned + "0 deg 1 3 60\n1 end\n"),
                            self.good(tuned + "0 deg 1 3 100\n1 end\n"))
        # and a key of deg is a key as any other
        self.assertEqual(self.good(tuned + "0 deg 4 3\n0.3 off 4\n1 end\n"),
                         self.good("0 patch TINE EP\n0 on 4 67.2\n0.3 off 4\n1 end\n"))

    def test_the_notes_of_a_scale_file(self):
        path = self.file(SCALE)
        scale = "0 tuning scale %s\n0 base 69\n" % path
        self.plays(scale + "0 deg 1 0\n", 440)
        self.plays(scale + "0 deg 1 1\n", 660)
        self.plays(scale + "0 deg 1 2\n", 880)
        self.plays(scale + "0 deg 1 3\n", 1320)
        self.plays(scale + "0 deg 1 -1\n", 330)
        self.plays(scale + "0 deg 1 -2\n", 220)
        # a long way down, as a file may be
        deep = os.path.join(self.dir.name, "a" * 200, "b" * 200, "c" * 200, "d" * 200)
        os.makedirs(deep)
        path = self.file(SCALE, os.path.join(deep, "e" * 200 + ".scl"))
        self.plays("0 tuning scale %s\n0 base 69\n0 deg 1 1\n" % path, 660)
        self.bad("0 tuning scale %s\n" % path.replace(".scl", ".not"), 1, "No such file")
        path = self.file(SCALE)
        # the file's name has a space in it, and the line may be dressed as any other
        self.plays("  0   tuning   scale   %s  \t # the scale\r\n0 base 69\n0 deg 1 1\n" % path, 660)

    def test_match(self):
        chord = "0 deg 1 0\n0 deg 2 3\n0 deg 3 5\n1 end\n"
        tuned = "0 patch PIPES\n0 tuning equal 5\n0 base 48\n"
        plain = self.good(tuned + chord)
        self.assertEqual(self.good(tuned + "0 match 0\n" + chord), plain)
        fitted = self.good(tuned + "0 match 1\n" + chord)
        self.assertNotEqual(fitted, plain)
        half = self.good(tuned + "0 match 0.5\n" + chord)
        self.assertNotEqual(half, plain)
        self.assertNotEqual(half, fitted)
        self.assertEqual(self.good("0 match 1\n0 base 48\n0 patch PIPES\n0 tuning equal 5\n" + chord),
                         fitted)                                    # in any order
        # another tuning, another sound, for the same pitches
        notes = "0 on 1 48\n0 on 2 55.2\n1 end\n"
        self.assertNotEqual(self.good("0 patch PIPES\n0 match 1\n0 tuning equal 5\n" + notes),
                            self.good("0 patch PIPES\n0 match 1\n0 tuning equal 7\n" + notes))
        # Where the steps are equal it is all one which note of the tuning a key is on. In a
        # scale of fifths and octaves it is not: a twelfth above the first note there is a note,
        # and a twelfth above the fifth there is none.
        self.assertEqual(self.good(tuned + "0 match 1\n0 on 1 50.4\n1 end\n"),
                         self.good(tuned + "0 match 1\n0 base 50.4\n0 on 1 50.4\n1 end\n"))
        fifths = "0 patch PIPES\n0 match 1\n0 tuning scale %s\n" % self.file(SCALE)
        on_the_first = self.good(fifths + "0 base 60\n0 on 1 60\n1 end\n")
        self.assertEqual(self.good(fifths + "0 base 48\n0 on 1 60\n1 end\n"), on_the_first)
        self.assertNotEqual(self.good(fifths + "0 base 52.98\n0 on 1 60\n1 end\n"), on_the_first)
        # with no tuning there is nothing to move them to
        bare = self.good("0 patch PIPES\n" + notes)
        self.assertEqual(self.good("0 patch PIPES\n0 match 1\n" + notes), bare)
        self.assertEqual(self.good("0 patch PIPES\n0 tuning equal 5\n0 match 1\n0 tuning none\n"
                                   + notes), bare)
        # a patch whose carriers are all at the note is as it was
        tine = "0 patch TINE EP\n0 tuning equal 5\n0 base 48\n"
        self.assertEqual(self.good(tine + "0 match 1\n" + chord), self.good(tine + chord))
        # and one of six carriers side by side is not
        sines = "0 patch SINES\n0 tuning equal 5\n0 base 48\n"
        self.assertNotEqual(self.good(sines + "0 match 1\n" + chord), self.good(sines + chord))

    def test_what_sounds_stays_as_it_is(self):
        first = "0 patch PIPES\n0 tuning equal 5\n0 base 48\n0 deg 1 0\n0 deg 2 3\n"
        self.assertEqual(self.good(first + "0.5 match 1\n0.5 tuning equal 7\n0.5 base 50\n1 end\n"),
                         self.good(first + "1 end\n"))
        # the notes that begin after it are in it
        later = self.good(first + "0.5 match 1\n0.5 deg 3 5\n1 end\n")
        self.assertNotEqual(later, self.good(first + "0.5 deg 3 5\n1 end\n"))
        self.assertEqual(later[:44 + 24000 * 4][44:], self.good(first + "1 end\n")[44:44 + 24000 * 4])

    def test_a_wrong_line_is_named(self):
        for line in ("tuning", "tuning what", "tuning scale", "tuning equally 5"):
            self.bad("0 on 1 60\n0 %s\n" % line, 2, "tuning: ")
        for line in ("tuning equal", "tuning equal 0", "tuning equal 5.5", "tuning equal 257",
                     "tuning equal -3", "tuning equal five", "tuning equal nan", "tuning equal 5 0",
                     "tuning equal 5 -1200", "tuning equal 5 1e9", "tuning equal 5 nan"):
            self.bad("0 %s\n" % line, 1, "tuning equal: ")
        for line in ("base", "base 5000", "base -5000", "base nan", "base middle"):
            self.bad("0 %s\n" % line, 1, "base: ")
        for line in ("match", "match 1.5", "match -0.1", "match nan", "match all"):
            self.bad("0 %s\n" % line, 1, "match: ")
        for line in ("deg", "deg 1", "deg -1 0", "deg 1 0.5", "deg 1 20000", "deg 1 -20000",
                     "deg 1 nan", "deg nan 1", "deg 1.5 1"):
            self.bad("0 tuning equal 5\n\n0 %s\n" % line, 3, "deg: ")
        self.bad("0 deg 1 0.5\n", 1, "deg: ")           # a whole number with no tuning too
        # the most that is taken
        self.good("0 tuning equal 256\n0 base 1000\n0 base -1000\n0 match 1\n0 tuning equal 1\n"
                  "0 deg 1 10000\n0 deg 2 -10000\n0.1 end\n")

    def test_a_scale_file_that_is_wrong(self):
        self.bad("0 on 1 60\n0 tuning scale %s\n" % os.path.join(self.dir.name, "not there.scl"),
                 2, "not there.scl")
        for data, where, word in ((b"Three notes, it says\n 3\n 9/8\n 2/1\n", 5, "ends before"),
                                  (b"No count\n", 2, "how many"),
                                  (b"A note that is none\n 2\n 9/8\n two\n", 4, "pitch"),
                                  (b"Down, not up\n 2\n 9/8\n 1/2\n", 4, "above its first"),
                                  (b"Too many\n 257\n" + b" 100.0\n" * 257, 2, "more notes")):
            path = self.file(data, "odd one.scl")
            code, said, _ = run("\n0 tuning scale %s\n" % path)
            self.assertEqual(code, 1, data[:20])
            self.assertTrue(said.startswith("synthsim: line 2: "), said)
            self.assertIn("odd one.scl: line %d of it: " % where, said)
            self.assertIn(word, said)
            code, out, err = self.said("-t", path)
            self.assertEqual((code, out), (1, ""), data[:20])
            self.assertIn("odd one.scl: line %d of it: " % where, err)
        path = self.file(b"!\n" * 200000, "long.scl")
        code, out, err = self.said("-t", path)
        self.assertEqual((code, out), (1, ""))
        self.assertIn("long.scl", err)
        self.assertIn("longer", err)

    def test_tells_what_a_scale_file_holds(self):
        path = self.file(b"! odd.scl\r\n!\r\nA scale, with \x07 and caf\xe9 in what it says\r\n"
                         b" 3\r\n! the notes\r\n 9/8\r\n 386.314 E\r\n 2/1\r\n")
        code, out, err = self.said("-t", path)
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines(), ["A scale, with ? and caf? in what it says",
                                            "3 notes to a period of 1200.000 cents",
                                            "   1     203.910", "   2     386.314", "   3    1200.000"])
        code, out, err = self.said("-t", self.file(SCALE))
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines()[:2],
                         ["Fifths and octaves", "2 notes to a period of 1200.000 cents"])
        code, out, err = self.said("-t", os.path.join(self.dir.name, "not there.scl"))
        self.assertEqual((code, out), (1, ""))
        self.assertIn("not there.scl", err)


def voice(name, coarse=1, algorithm=1, velocity=0):
    """A DX7 voice as one of 32, 128 bytes: operator 1 is a sine at `coarse`
    times the note's frequency and the other five are silent. `velocity` is
    how much it makes of how hard a key is struck, 0..7."""
    v = bytearray(128)
    for op in range(6):                 # operator 6 is the first in the file
        at = 17 * op
        v[at:at + 8] = bytes([99, 99, 99, 99, 99, 99, 99, 0])
        v[at + 12] = 7 << 3             # no detune
    v[5 * 17 + 13] = velocity << 2
    v[5 * 17 + 14] = 99                 # operator 1: output level,
    v[5 * 17 + 15] = coarse << 1        # and its frequency
    v[102:110] = bytes([99, 99, 99, 99, 50, 50, 50, 50])
    v[110] = algorithm - 1
    v[111] = 1 << 3                     # key sync
    v[117] = 24                         # no transpose
    v[118:128] = name.ljust(10).encode()
    return bytes(v)


def alone(name, coarse=1):
    """The same voice by itself, 155 bytes."""
    v = bytearray(155)
    for op in range(6):
        at = 21 * op
        v[at:at + 8] = bytes([99, 99, 99, 99, 99, 99, 99, 0])
        v[at + 20] = 7
    v[5 * 21 + 16] = 99
    v[5 * 21 + 18] = coarse
    v[126:134] = bytes([99, 99, 99, 99, 50, 50, 50, 50])
    v[136] = 1
    v[144] = 24
    v[145:155] = name.ljust(10).encode()
    return bytes(v)


def sent(data):
    """Voices as a DX7 sends them."""
    kind = {4096: [0x09, 0x20, 0x00], 155: [0x00, 0x01, 0x1B]}[len(data)]
    return bytes([0xF0, 0x43, 0x00] + kind) + data + bytes([-sum(data) % 128, 0xF7])


NAMES = ["VOICE %d" % n for n in range(30)] + ["  SPACED", "LAST ONE"]
BANK = sent(b"".join(voice(name, 1 + n % 31) for n, name in enumerate(NAMES)))
A440 = "0 on 1 69\n1.5 end\n"


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class VoiceFileTest(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def file(self, data, name="voices.syx"):
        path = os.path.join(self.dir.name, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def said(self, *args):
        done = subprocess.run([SYNTHSIM] + list(args), stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        return done.returncode, done.stdout.decode(), done.stderr.decode()

    def hz(self, score, *args):
        """What synthsim plays of a score: the pitch in its last second, and
        what it said."""
        code, said, data = run(score, *args)
        self.assertEqual((code, said[:10]), (0, "synthsim: "), said)
        _, left, _ = sound(data)
        self.assertGreater(max(left[-48000:]), 300)
        return rises(left[-48000:]), said

    def test_lists_a_files_voices(self):
        code, out, err = self.said("-b", self.file(BANK), "-l")
        self.assertEqual((code, err), (0, ""))
        self.assertEqual(out.splitlines(), ["%d %s" % (n, name.strip())
                                            for n, name in enumerate(NAMES)])

    def test_plays_a_files_voices(self):
        path = self.file(BANK)
        for patch, times in (("0", 1), ("3", 4), ("VOICE 3", 4), ("SPACED", 31), ("31", 1),
                             ("LAST ONE", 1)):
            got, said = self.hz("0 patch %s\n" % patch + A440, "-b", path)
            self.assertIn(got, (440 * times - 1, 440 * times, 440 * times + 1), patch)
            self.assertNotIn("checksum", said)
        # with a file, its voices are all the patches there are
        for patch in ("32", "TINE EP", "SINE", "PIPES"):
            code, said, _ = run("0 patch %s\n" % patch + A440, "-b", path)
            self.assertEqual(code, 1, patch)
            self.assertIn("line 1: patch:", said)
        # and without one they are not there
        code, said, _ = run("0 patch VOICE 3\n" + A440)
        self.assertEqual(code, 1)

    def test_a_voice_by_itself(self):
        path = self.file(sent(alone("SOLO", 5)))
        self.assertEqual(self.said("-b", path, "-l"), (0, "0 SOLO\n", ""))
        got, _ = self.hz("0 patch SOLO\n" + A440, "-b", path)
        self.assertIn(got, (2199, 2200, 2201))

    def test_a_file_with_more_than_one_lot(self):
        second = sent(b"".join(voice("MORE %d" % n, 2) for n in range(32)))
        path = self.file(b"something before" + BANK + second + sent(alone("SOLO", 3)) + b"after")
        code, out, err = self.said("-b", path, "-l")
        self.assertEqual((code, err), (0, ""))
        lines = out.splitlines()
        self.assertEqual(len(lines), 65)
        self.assertEqual((lines[0], lines[32], lines[63], lines[64]),
                         ("0 VOICE 0", "32 MORE 0", "63 MORE 31", "64 SOLO"))
        got, _ = self.hz("0 patch 64\n" + A440, "-b", path)
        self.assertIn(got, (1319, 1320, 1321))
        # 4096 voices are taken, and what the file has beyond them is left
        path = self.file(BANK * 127 + second * 3)
        code, out, err = self.said("-b", path, "-l")
        self.assertEqual((code, err), (0, ""))
        lines = out.splitlines()
        self.assertEqual(len(lines), 4096)
        self.assertEqual((lines[4063], lines[4064], lines[4095]),
                         ("4063 LAST ONE", "4064 MORE 0", "4095 MORE 31"))

    def test_voices_with_nothing_around_them(self):
        path = self.file(BANK[6:-2])
        self.assertEqual(self.said("-b", path, "-l")[1].splitlines()[31], "31 LAST ONE")

    def test_a_wrong_checksum_is_said_and_no_more(self):
        wrong = bytearray(BANK)
        wrong[-2] ^= 1
        path = self.file(bytes(wrong))
        got, said = self.hz("0 patch 3\n" + A440, "-b", path)
        self.assertIn(got, (1759, 1760, 1761))
        self.assertIn("checksum", said)
        code, out, err = self.said("-b", path, "-l")
        self.assertEqual((code, len(out.splitlines())), (0, 32))
        self.assertIn("checksum", err)

    def test_what_is_no_voice_file(self):
        for data, word in ((b"", "no DX7 voices"), (b"some text\n" * 50, "no DX7 voices"),
                           (BANK[:4000], "no DX7 voices"), (bytes(2000000), "longer")):
            path = self.file(data, "odd name.syx")
            for args in (["-l"], ["-s", "0"], [os.path.join(self.dir.name, "out.wav")]):
                code, out, err = self.said("-b", path, *args)
                self.assertEqual((code, out), (1, ""), err)
                self.assertIn("odd name.syx", err)
                self.assertIn(word, err)
            self.assertFalse(os.path.exists(os.path.join(self.dir.name, "out.wav")))
        code, out, err = self.said("-b", os.path.join(self.dir.name, "not there.syx"), "-l")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("not there.syx", err)

    def test_shows_a_patch(self):
        path = self.file(sent(b"".join(voice("VOICE %d" % n, 1 + n, 1 + n) for n in range(32))))
        for patch in ("6", "VOICE 6"):
            code, out, err = self.said("-b", path, "-s", patch)
            self.assertEqual((code, err), (0, ""))
            lines = out.splitlines()
            self.assertEqual(len(lines), 11)
            self.assertEqual(lines[0], "VOICE 6")
            self.assertEqual(lines[1].split(), "algorithm 7 feedback 0 key sync 1 transpose 0".split())
            self.assertEqual(lines[2].split(),
                             "pitch envelope rates 99 99 99 99 levels 50 50 50 50".split())
            self.assertEqual(lines[3].split()[:2], ["LFO", "triangle"])
            self.assertEqual(lines[5].split(), "1 99 99 99 99 99 99 99 0 99 x 7.00 0 0 0 0 0 0 "
                                               "-lin -lin 0 0".split())
            self.assertEqual(lines[10].split()[:11], "6 99 99 99 99 99 99 99 0 0 x".split())
        # the patches that come with it can be shown too
        code, out, err = self.said("-s", "SWELL")
        self.assertEqual((code, err, out.splitlines()[0]), (0, "", "SWELL"))
        code, out, err = self.said("-s", "NO SUCH")
        self.assertEqual((code, out), (1, ""))
        self.assertIn("no such patch", err)

    def test_usage_with_a_file(self):
        path = self.file(BANK)
        for args in (["-b"], ["-b", path], ["-b", path, "-l", "-s", "0"], ["-b", path, "-s"],
                     ["-b", path, "-l", "out.wav"], ["-l", "-b"]):
            code, out, err = self.said(*args)
            self.assertEqual((code, out), (2, ""), args)
            self.assertIn("usage", err)


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class DemoTest(unittest.TestCase):
    def test_note_names(self):
        self.assertEqual([synth_demo.note(n) for n in ("A4", "C4", "C-1", "F#3", "Bb2", "Cb4")],
                         [69, 60, 0, 54, 46, 59])

    def test_the_scores_are_in_order(self):
        s = synth_demo.Score("SINE")
        s.play(1.0, 60, 0.5)
        s.down(0.5, 62)
        s.glide(2, 0.6, 0.7, 0.0, 1.0, step=0.05)
        self.assertEqual(s.text(), "0.0000 patch SINE\n0.0000 volume 1\n0.5000 on 2 62.0000 100\n"
                                   "0.6000 press 2 0.000\n0.6500 press 2 0.500\n0.7000 press 2 1.000\n"
                                   "1.0000 on 1 60.0000 100\n1.5000 off 1\n")

    def test_a_key_on_a_note_of_the_tuning(self):
        s = synth_demo.Score("PIPES", 0.5)
        s.play_at(0.25, -3, 0.5, 90)
        key = s.down_at(0.0, 7)
        s.up(1.0, key)
        s.play(0.5, 60, 0.25)                   # the keys are numbered on, whichever way
        self.assertEqual(s.text(), "0.0000 patch PIPES\n0.0000 volume 0.5\n0.0000 deg 2 7 100\n"
                                   "0.2500 deg 1 -3 90\n0.5000 on 3 60.0000 100\n0.7500 off 1\n"
                                   "0.7500 off 3\n1.0000 off 2\n")

    def test_a_tuning(self):
        t = synth_demo.Tuning.equal(5)
        self.assertEqual([round(t.cents(d), 6) for d in (-5, -1, 0, 1, 5, 7)],
                         [-1200, -240, 0, 240, 1200, 1680])
        self.assertEqual([t.nearest(c) for c in (0, 119, 121, 702, 1200, 1586, -500)],
                         [0, 0, 1, 3, 5, 7, -2])
        self.assertEqual((t.above(3, 702), t.above(-2, 1200), t.above(4, 0)), (6, 3, 4))
        t = synth_demo.Tuning.equal(13, 1901.955)
        self.assertAlmostEqual(t.cents(13), 1901.955)
        self.assertAlmostEqual(t.cents(-1), -146.304231, places=5)
        self.assertEqual(t.nearest(1200), 8)
        # notes that are not evenly apart, with a period that is no octave
        t = synth_demo.Tuning([100.0, 700.0, 1300.0])
        self.assertEqual([t.cents(d) for d in (-3, -1, 0, 1, 2, 3, 4)],
                         [-1300, -600, 0, 100, 700, 1300, 1400])
        self.assertEqual([t.nearest(c) for c in (0, 49, 51, 399, 401, 999, 1001, 1310, -350, -250)],
                         [0, 0, 1, 1, 2, 2, 3, 3, -1, 0])
        self.assertEqual((t.above(1, 600), t.above(2, 680), t.above(-1, 500)), (2, 4, 0))
        # and notes that the file does not have in order
        t = synth_demo.Tuning([700.0, 200.0, 1200.0])
        self.assertEqual([t.cents(d) for d in (0, 1, 2, 3, 4)], [0, 700, 200, 1200, 1900])
        self.assertEqual([t.nearest(c) for c in (190, 720, 1150, 1450)], [2, 1, 3, 5])

    def lines(self, score):
        """A score's lines, each as its time and its words."""
        return [(float(line.split()[0]), line.split()[1:]) for line in score.text().splitlines()]

    def test_the_pieces_in_a_tuning(self):
        for steps, chord in ((5, [0, 3, 5, 7]), (7, [0, 4, 7, 9]), (12, [0, 7, 12, 16]),
                             (13, [0, 8, 13, 17])):
            lines = self.lines(synth_demo.fit("equal %d" % steps, synth_demo.Tuning.equal(steps)))
            said = [words for time, words in lines if time == 0.0]
            self.assertEqual(said[:5], [["patch", "PIPES"], ["volume", "0.7"],
                                        ["tuning", "equal", str(steps)], ["base", "48"],
                                        ["match", "0"]])
            # the first chord: the notes nearest a pure fifth, octave, and third above that
            self.assertEqual([int(words[2]) for words in said[5:]], chord)
            # four parts, the second and the fourth of them fitted
            parts = [(time, words[1]) for time, words in lines if words[0] == "match"]
            self.assertEqual([match for _, match in parts], ["0", "1", "0", "1"])
            self.assertEqual([time for time, words in lines if words[0] == "patch"],
                             [0.0, parts[2][0]])
            self.assertFalse([words for _, words in lines if words[0] in ("on", "press", "tuning")
                              and words[1] != "equal"])
            ends = [time for time, _ in parts[1:]] + [lines[-1][0] + 1]
            notes = []
            for (start, _), end in zip(parts, ends):
                notes.append([(round(time - start, 4), int(words[2]), words[3])
                              for time, words in lines if words[0] == "deg" and start <= time < end])
            # the same notes at the same times, fitted and not
            self.assertEqual(notes[0], notes[1])
            self.assertEqual(notes[2], notes[3])
            self.assertEqual(len(notes[0]), 16)
            self.assertGreater(len(notes[2]), 30)
            # every key that goes down goes up again, after it went down and before the next part
            down = dict((words[1], time) for time, words in lines if words[0] == "deg")
            up = dict((words[1], time) for time, words in lines if words[0] == "off")
            self.assertEqual(sorted(down), sorted(up))
            self.assertEqual(len(down), 2 * len(notes[0]) + 2 * len(notes[2]))
            for key, time in down.items():
                self.assertGreater(up[key], time + 0.2)
                self.assertLessEqual(up[key], min(end for end in ends if end > time))
            # A second of silence between the parts, and a little more before the tune again.
            self.assertEqual([time for time, _ in parts], [0.0, 10.6, 21.2, 32.0])
            # A chord is let go before the next one, and so are the left hand's two notes in a
            # bar of the tune: its root lasts the bar, and its fifth the second half.
            struck = dict((words[1], words[3]) for _, words in lines if words[0] == "deg")
            for part, velocity, length in ((0, "84", 2.25), (2, "76", 2.3), (2, "68", 1.1)):
                self.assertEqual(set(round(up[key] - time, 4) for key, time in down.items()
                                     if parts[part][0] <= time < parts[part + 1][0]
                                     and struck[key] == velocity), {length})
            if steps == 12:
                # In the steps a piano has, the chords are C, F, G and C,
                self.assertEqual([degree for _, degree, _ in notes[0]],
                                 [0, 7, 12, 16, 5, 12, 17, 21, 7, 14, 19, 23, 0, 7, 12, 16])
                self.assertEqual([time for time, _, _ in notes[0]],
                                 [0.0] * 4 + [2.4] * 4 + [4.8] * 4 + [7.2] * 4)
                # and the tune goes up each one and down again, over its root and fifth.
                self.assertEqual([(time, degree) for time, degree, _ in notes[2] if time < 2.4],
                                 [(0.0, 0), (0.0, 12), (0.3, 14), (0.6, 16), (0.9, 19), (1.2, 7),
                                  (1.2, 16), (1.5, 14), (1.8, 12)])
                self.assertEqual([degree for time, degree, _ in notes[2] if time >= 2.4],
                                 [5, 17, 16, 17, 21, 12, 24, 21, 17,
                                  7, 19, 21, 23, 26, 14, 23, 21, 19, 16,
                                  0, 12, 16, 19, 16, 7, 12])
                # A note with rests after it lasts through them: the last one of the tune does,
                # which begins with the last of the left hand's.
                last = [key for key, time in down.items() if time == max(down.values())]
                self.assertEqual(sorted(round(up[key] - down[key], 4) for key in last),
                                 [1.1, round(4 * 0.3 - 0.02, 4)])

    def test_the_pieces_that_are_always_made(self):
        pieces = dict(synth_demo.PIECES)
        for steps in (5, 7, 13):
            self.assertEqual(pieces["fit-%d" % steps]().text(),
                             synth_demo.fit("equal %d" % steps, synth_demo.Tuning.equal(steps)).text())

    def test_a_piece_in_any_tuning(self):
        # the chords and the tune are made of what the tuning has, whatever that is
        with tempfile.TemporaryDirectory() as d:
            tunings = [("equal %d" % n, synth_demo.Tuning.equal(n)) for n in (1, 2, 3, 19, 53, 256)]
            tunings.append(("equal 9 1901.955", synth_demo.Tuning.equal(9, 1901.955)))
            for i, cents in enumerate(([1200.0], [231.2, 474.9, 717.3, 955.5, 1208.4],
                                       [700.0, 200.0, 1200.0], [3.0, 7.0])):
                path = os.path.join(d, "%d.scl" % i)
                with open(path, "w") as f:
                    f.write("made up\n%d\n%s" % (len(cents), "".join("%.1f\n" % c for c in cents)))
                tunings.append(("scale " + path, synth_demo.Tuning(cents)))
            for name, t in tunings:
                score = synth_demo.fit(name, t)
                notes = [int(words[2]) for _, words in self.lines(score) if words[0] == "deg"]
                self.assertGreater(len(notes), 100, name)
                cents = [t.cents(n) for n in notes]
                self.assertEqual(min(cents), 0, name)       # within what two hands play, from
                self.assertLess(max(cents), 3700, name)     # the C below middle C up
                code, said, data = run(score.text())
                self.assertEqual((code, said[:10]), (0, "synthsim: "), said)
                _, left, _ = sound(data)
                self.assertGreater(len(left), 30 * 48000, name)
                self.assertGreater(max(left), 3000, name)
                self.assertLess(max(left), 26000, name)

    def tool(self, *args):
        done = subprocess.run([sys.executable, os.path.join(FIRMWARE, "tools", "synth_demo.py")]
                              + list(args), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=600)
        return done.returncode, done.stdout.decode(), done.stderr.decode()

    def test_pieces_for_the_tunings_that_are_asked_for(self):
        with tempfile.TemporaryDirectory() as d:
            scale = os.path.join(d, "my scale (v2).scl")
            with open(scale, "wb") as f:
                f.write(SCALE)
            out = os.path.join(d, "out")
            code, said, err = self.tool(SYNTHSIM, out, "19", scale)
            self.assertEqual((code, err), (0, ""))
            self.assertEqual(len(said.splitlines()), 2)
            self.assertEqual(sorted(os.listdir(out)), ["fit-19.txt", "fit-19.wav",
                                                       "fit-my_scale_v2_.txt", "fit-my_scale_v2_.wav"])
            with open(os.path.join(out, "fit-19.txt")) as f:
                text = f.read()
            self.assertIn("0.0000 tuning equal 19\n", text)
            self.assertEqual([line.split()[3] for line in text.splitlines()[5:9]],
                             ["0", "11", "19", "25"])
            with open(os.path.join(out, "fit-my_scale_v2_.txt")) as f:
                text = f.read()
            self.assertIn("0.0000 tuning scale %s\n" % scale, text)
            # the first chord of fifths and octaves: the fifth, the octave, and the fifth above
            # that, which is nearer to a third above it than the octave is
            self.assertEqual([line.split()[3] for line in text.splitlines()[5:9]], ["0", "1", "2", "3"])
            for name in ("fit-19.wav", "fit-my_scale_v2_.wav"):
                with open(os.path.join(out, name), "rb") as f:
                    _, left, _ = sound(f.read())
                self.assertGreater(len(left), 30 * 48000, name)
                self.assertGreater(max(left), 3000, name)
                self.assertLess(max(left), 26000, name)
            # a scale named from where the tool is run, as a command line has it
            done = subprocess.run([sys.executable, os.path.join(FIRMWARE, "tools", "synth_demo.py"),
                                   SYNTHSIM, "here", "my scale (v2).scl"], cwd=d,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=600)
            self.assertEqual((done.returncode, done.stderr), (0, b""))
            with open(os.path.join(d, "here", "fit-my_scale_v2_.txt")) as f:
                self.assertEqual(f.read(), text)

    def test_tunings_that_cannot_be_asked_for(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "out")
            for what, word in (("0", "1 to 256"), ("257", "1 to 256"),
                               (os.path.join(d, "not there.scl"), "not there.scl"),
                               (os.path.join(d, "odd.scl"), "odd.scl: line 2 of it"),
                               (os.path.join(d, "a#b.scl"), "cannot name")):
                with open(os.path.join(d, "odd.scl"), "wb") as f:
                    f.write(b"No count\n")
                with open(os.path.join(d, "a#b.scl"), "wb") as f:
                    f.write(SCALE)
                # nothing is written if one of them is wrong, whichever
                for args in ([what], ["19", what], [what, "19"]):
                    code, said, err = self.tool(SYNTHSIM, out, *args)
                    self.assertEqual((code, said), (1, ""), what)
                    self.assertIn(word, err)
                    self.assertFalse(os.path.exists(out))

    def test_the_pieces_play(self):
        with tempfile.TemporaryDirectory() as d:
            done = subprocess.run([sys.executable, os.path.join(FIRMWARE, "tools", "synth_demo.py"),
                                   SYNTHSIM, d], stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                  timeout=600)
            self.assertEqual((done.returncode, done.stderr), (0, b""))
            self.assertEqual(sorted(os.listdir(d)),
                             sorted(name + end for name, _ in synth_demo.PIECES
                                    for end in (".txt", ".wav")))
            for name, _ in synth_demo.PIECES:
                with open(os.path.join(d, name + ".wav"), "rb") as f:
                    _, left, right = sound(f.read())
                self.assertEqual(left, right)
                self.assertGreater(len(left), 5 * 48000, name)
                peak = max(max(left), -min(left))
                self.assertGreater(peak, 3000, name)        # it is heard,
                self.assertLess(peak, 26000, name)          # and far from as loud as a file can be

    def test_a_score_that_will_not_play(self):
        with tempfile.TemporaryDirectory() as d:
            done = subprocess.run([sys.executable, os.path.join(FIRMWARE, "tools", "synth_demo.py"),
                                   os.path.join(FIRMWARE, "tools", "no_such_program"), d],
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
            self.assertNotEqual(done.returncode, 0)
        done = subprocess.run([sys.executable, os.path.join(FIRMWARE, "tools", "synth_demo.py")],
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        self.assertEqual(done.returncode, 2)
        self.assertIn(b"synth_demo.py", done.stderr)


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class BankTest(unittest.TestCase):
    LENGTH = 12.1               # seconds: what is played of every voice

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.out = os.path.join(self.dir.name, "out")

    def file(self, data, name="voices.syx"):
        path = os.path.join(self.dir.name, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def tool(self, *args):
        done = subprocess.run([sys.executable, os.path.join(FIRMWARE, "tools", "synth_bank.py")]
                              + list(args), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=600)
        return done.returncode, done.stdout.decode(), done.stderr.decode()

    def wrote(self, path, *voices):
        """The tool on a voice file: what it said, and the files it wrote."""
        code, out, err = self.tool(SYNTHSIM, path, self.out, *voices)
        self.assertEqual(code, 0, err)
        made = os.path.join(self.out, os.listdir(self.out)[0])
        return out, err, made, sorted(os.listdir(made))

    def test_every_voice_into_its_file(self):
        path = self.file(BANK)
        out, err, made, files = self.wrote(path)
        self.assertEqual(err, "")
        self.assertEqual(os.listdir(self.out), ["voices"])
        names = ["%02d_%s" % (n, "_".join(name.split())) for n, name in enumerate(NAMES)]
        self.assertEqual((names[3], names[30], names[31]), ("03_VOICE_3", "30_SPACED", "31_LAST_ONE"))
        self.assertEqual(files, sorted(n + end for n in names for end in (".txt", ".wav")))
        self.assertEqual(len(out.splitlines()), 32)
        for n, name in enumerate(names):
            self.assertIn(os.path.join(made, name + ".wav"), out.splitlines()[n])
            with open(os.path.join(made, name + ".wav"), "rb") as f:
                data = f.read()
            rate, left, right = sound(data)
            self.assertEqual((rate, len(left)), (48000, round(self.LENGTH * 48000)), name)
            self.assertEqual(left, right)
            # middle C three times: voice n is a sine at 1 + n % 31 times the note
            hz = 261.626 * (1 + n % 31)
            for i in range(3):
                start = round((1.1 * i + 0.2) * 48000)
                self.assertAlmostEqual(rises(left[start:start + 24000]), hz / 2, delta=2, msg=name)
                gap = left[start + 36000:start + 40000]
                self.assertEqual((min(gap), max(gap)), (0, 0), name)
            loud = max(left[:round(0.8 * 48000)])
            self.assertGreater(loud, 300, name)
            # the chord, which is more than a note is
            chord = left[round(6.1 * 48000):round(9.5 * 48000)]
            self.assertGreater(max(chord), 1.5 * loud, name)
            self.assertLess(max(chord), 30000, name)
            # and it ends in silence
            self.assertEqual(max(left[-200:]), 0, name)
            # the score beside it is what it was played from
            with open(os.path.join(made, name + ".txt")) as f:
                score = f.read()
            self.assertIn("patch %d\n" % n, score.splitlines(True)[0])
            if n in (0, 17, 31):
                code, said, again = run(score, "-b", path)
                self.assertEqual((code, again), (0, data), said)

    def test_struck_harder_each_time(self):
        path = self.file(sent(b"".join(voice("V", velocity=7) for n in range(32))))
        _, _, made, files = self.wrote(path, "9")
        self.assertEqual(files, ["09_V.txt", "09_V.wav"])
        with open(os.path.join(made, "09_V.wav"), "rb") as f:
            _, left, _ = sound(f.read())
        loud = [max(left[round(1.1 * i * 48000):round((1.1 * i + 0.8) * 48000)]) for i in range(3)]
        self.assertGreater(loud[0], 100)
        self.assertGreater(loud[1], 2 * loud[0])
        self.assertGreater(loud[2], 2 * loud[1])

    def test_the_score_holds_a_chord(self):
        sys.path.insert(0, os.path.join(FIRMWARE, "tools"))
        import synth_bank
        lines = synth_bank.audition(7).text().splitlines()
        self.assertEqual(lines[0], "0.0000 patch 7")
        self.assertEqual(lines[-2:], ["12.0500 patch 7", "12.1000 end"])
        down = [line.split() for line in lines if " on " in line]
        up = [line.split() for line in lines if " off " in line]
        self.assertEqual((len(down), len(up)), (16, 16))
        self.assertEqual([float(d[3]) for d in down[:3]], [60.0] * 3)
        self.assertEqual([float(d[3]) for d in down[3:12]], [36, 43, 48, 55, 60, 67, 72, 79, 84])
        self.assertEqual([float(d[3]) for d in down[12:]], [48, 55, 64, 72])
        held = {u[2]: float(u[0]) for u in up}
        for d in down[12:]:
            self.assertAlmostEqual(held[d[2]] - float(d[0]), 3.5)

    def test_names_that_are_no_file_names(self):
        names = ["A/B: *?", "..", "", "  .hidden", "SAME", "SAME", "a\\b|c<d>", "x.y-z+1"]
        path = self.file(sent(b"".join(voice(names[n] if n < len(names) else "V", 2)
                                       for n in range(32))), "my bank: v2.x.syx")
        _, _, _, files = self.wrote(path, *[str(n) for n in range(len(names))])
        self.assertEqual(os.listdir(self.out), ["my_bank_v2.x"])
        self.assertEqual(files, sorted(n + end for end in (".txt", ".wav") for n in (
            "00_A_B", "01_voice", "02_voice", "03_hidden", "04_SAME", "05_SAME", "06_a_b_c_d",
            "07_x.y-z+1")))

    def test_only_the_voices_asked_for(self):
        many = b"".join(sent(b"".join(voice("%c  %d" % (65 + lot, n), 3) for n in range(32)))
                        for lot in range(4))
        path = self.file(many)
        out, _, _, files = self.wrote(path, "127", "A  5", "B 0", "5")
        self.assertEqual(files, sorted(n + end for end in (".txt", ".wav")
                                       for n in ("005_A_5", "032_B_0", "127_D_31")))
        self.assertEqual([os.path.basename(line.split()[0]) for line in out.splitlines()],
                         ["127_D_31.wav", "005_A_5.wav", "032_B_0.wav", "005_A_5.wav"])
        for which in ("128", "E  0", "A", "-1"):
            code, out, err = self.tool(SYNTHSIM, path, os.path.join(self.dir.name, "other"), which)
            self.assertEqual((code, out), (1, ""), which)
            self.assertIn("no voice %s" % which, err)
            self.assertIn("128 voices", err)
        self.assertFalse(os.path.exists(os.path.join(self.dir.name, "other")))

    def test_a_wrong_checksum_is_said_once(self):
        wrong = bytearray(BANK)
        wrong[-2] ^= 1
        out, err, _, files = self.wrote(self.file(bytes(wrong)), "0", "1")
        self.assertEqual(len(files), 4)
        self.assertEqual(err.count("checksum"), 1)
        self.assertNotIn("checksum", out)

    def test_what_will_not_play(self):
        for data in (b"", b"no voices here\n" * 30, BANK[:3000]):
            code, out, err = self.tool(SYNTHSIM, self.file(data), self.out)
            self.assertEqual((code, out), (1, ""))
            self.assertIn("no DX7 voices", err)
        code, out, err = self.tool(SYNTHSIM, os.path.join(self.dir.name, "not there.syx"), self.out)
        self.assertEqual((code, out), (1, ""))
        self.assertIn("not there.syx", err)
        self.assertFalse(os.path.exists(self.out))
        for args in ([], [SYNTHSIM], [SYNTHSIM, self.file(BANK)], [SYNTHSIM, "", self.out]):
            code, out, err = self.tool(*args)
            self.assertEqual((code, out), (2, ""), args)
            self.assertIn("synth_bank.py", err)
        self.assertFalse(os.path.exists(self.out))
        # a voice whose file cannot be written: it stops there and says so
        os.makedirs(os.path.join(self.out, "voices", "01_VOICE_1.wav"))
        code, out, err = self.tool(SYNTHSIM, self.file(BANK), self.out)
        self.assertEqual((code, len(out.splitlines())), (1, 1), err)
        self.assertIn("00_VOICE_0.wav", out)
        self.assertIn("01_VOICE_1", err)


if __name__ == "__main__":
    unittest.main()
