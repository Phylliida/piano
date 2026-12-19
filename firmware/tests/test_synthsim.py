#!/usr/bin/env python3
"""Tests for tests/synthsim.c, tools/synth_demo.py and tools/synth_bank.py.

    python3 tests/test_synthsim.py        (or: make test-tools)

The instrument itself is tested in C (tests/test_synth.c), and so is the
reading of DX7 voice files (tests/test_syx.c). This is about what stands
around them on a PC: that synthsim reads a score as its comment says it
does, says which line is wrong when one is, and writes a WAV file a player
will take; that it takes its patches from a voice file when it is given
one, and a tuning from a score or a Scala scale file; that played (-p) it
takes its lines as they come and gives its sound as it is made, no further
ahead of whoever takes it than a short pipe holds, and ends in order; that
the scores tools/synth_demo.py writes are scores; and that
tools/synth_bank.py plays the voices of a voice file, each into its file.

Without build/host/synthsim (`make test-tools` builds it) all is skipped.
"""

import fcntl
import os
import pty
import select
import signal
import socket
import struct
import subprocess
import sys
import tempfile
import time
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
        self.assertEqual(lines[5:], ["5 KEYS", "6 PLUCK", "7 PIPES", "8 HOLLOW", "9 BELL",
                                     "10 KICK", "11 TOM", "12 SNARE", "13 HI-HAT"])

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

    def test_the_notes_themselves(self):
        """`tuning notes` is a scale without its file: what a program that
        has read one says of it."""
        notes = "0 tuning notes 701.955 1200\n0 base 69\n"
        for step, hz in ((0, 440), (1, 660), (2, 880), (3, 1320), (-1, 330), (-2, 220)):
            self.plays(notes + "0 deg 1 %d\n" % step, hz)
        self.plays("0 tuning notes 1200\n0 base 69\n0 deg 1 -1\n", 220)
        # a note may be below the first or above the period, as a file's may
        self.plays("0 tuning notes -1200 1901.955 1200\n0 base 69\n0 deg 1 1\n", 220)
        self.plays("0 tuning notes -1200 1901.955 1200\n0 base 69\n0 deg 1 5\n", 2640)
        self.plays("  0   tuning   notes  701.955\t1.2e3  \t # fifths\r\n0 base 69\n0 deg 1 1\n", 660)
        # and it is the file's tuning to the sample, for the sound that is fitted to one too
        piece = ("0 patch PIPES\n0 match 1\n%s\n0 base 52.98\n0 deg 1 0\n0 deg 2 1\n0 deg 3 -3\n"
                 "0 on 4 61.3\n1 end\n")
        path = self.file(b"Three of them\n 3\n 386.314\n 701.955\n 1200.\n")
        of_the_file = self.good(piece % ("0 tuning scale " + path))
        self.assertEqual(self.good(piece % "0 tuning notes 386.314 701.955 1200"), of_the_file)
        self.assertNotEqual(self.good(piece % "0 tuning notes 386.314 701.965 1200"), of_the_file)
        self.assertNotEqual(self.good(piece % "0 tuning notes 701.955 1200"), of_the_file)
        # as many as a tuning has, each as long as one is written
        most = " ".join(["-99999.999"] * 255 + ["100000"])
        self.good("0.0000 tuning notes %s\n0 deg 1 256\n0.1 end\n" % most)
        self.bad("0 tuning notes -99999.999 %s\n" % most, 1, "tuning notes: ")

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
        for line in ("tuning notes", "tuning notes 0", "tuning notes 0.009", "tuning notes -1200",
                     "tuning notes 700 x 1200", "tuning notes 700 1200x", "tuning notes 700,1200",
                     "tuning notes nan", "tuning notes 700 nan 1200", "tuning notes inf",
                     "tuning notes 100001 1200", "tuning notes -100001 1200", "tuning notes 1e40 1200",
                     "tuning notes 700 100001", "tuning notes 700 0"):
            self.bad("0 %s\n" % line, 1, "tuning notes: ")
        self.good("0 tuning notes 0.01\n0 tuning notes 100000 -100000 100000\n0.1 end\n")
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


PAGE = os.sysconf("SC_PAGE_SIZE")                       # no pipe is shorter
F_GETPIPE_SZ = getattr(fcntl, "F_GETPIPE_SZ", 1032)     # Python 3.10 knows its name
LIVE = 64                   # frames synthsim -p makes between two looks at its lines


def left_of(raw):
    """The left channel of sound as synthsim -p gives it."""
    return struct.unpack("<%dh" % (len(raw) // 2), raw)[0::2]


def loudest(x):
    return max(abs(v) for v in x)


ENDS_IN = 30.0              # seconds a synthsim -p may take to end, and
MOST = 32 << 20             # the bytes it may give meanwhile: three minutes of sound


def drained(fd):
    """What comes out of `fd` until its other end is closed."""
    raw, end = b"", time.monotonic() + ENDS_IN
    while True:
        left = end - time.monotonic()
        if left <= 0 or len(raw) > MOST or not select.select([fd], [], [], left)[0]:
            raise AssertionError("synthsim -p does not end")
        piece = os.read(fd, 65536)
        if not piece:
            return raw
        raw += piece


class Playing:
    """synthsim -p as it runs: a pipe for its lines, and one for its sound
    unless `stdout` is something else."""

    def __init__(self, test, *args, stdin=subprocess.PIPE, stdout=subprocess.PIPE):
        self.p = subprocess.Popen([SYNTHSIM, "-p"] + list(args), stdin=stdin,
                                  stdout=stdout, stderr=subprocess.PIPE, bufsize=0)
        self.raw = b""      # the sound that was taken so far
        test.addCleanup(self.close)

    def close(self):
        if self.p.poll() is None:
            self.p.kill()
        self.p.wait()
        for f in (self.p.stdin, self.p.stdout, self.p.stderr):
            if f and not f.closed:
                f.close()

    def say(self, text):
        self.p.stdin.write(text.encode())

    def take(self, frames):
        """So many frames more of its sound: their left channel."""
        want = len(self.raw) + 4 * frames
        fd, end = self.p.stdout.fileno(), time.monotonic() + 30
        while len(self.raw) < want:
            if not select.select([fd], [], [], max(0.0, end - time.monotonic()))[0]:
                raise AssertionError("synthsim -p makes no sound")
            piece = os.read(fd, want - len(self.raw))
            if not piece:
                raise AssertionError("synthsim -p has ended: " + self.p.stderr.read().decode())
            self.raw += piece
        return left_of(self.raw[want - 4 * frames:])

    def end(self, close=True):
        """Its lines end (or it ends without that): how it ended, what it
        said, and the left channel of what it still played."""
        if close:
            self.p.stdin.close()
        out = self.p.stdout if self.p.stdout and not self.p.stdout.closed else None
        got = {f.fileno(): b"" for f in (out, self.p.stderr) if f}
        streams, end = list(got), time.monotonic() + ENDS_IN
        while streams:
            left = end - time.monotonic()
            ready = select.select(streams, [], [], max(0.0, left))[0]
            if left <= 0 or not ready or sum(len(x) for x in got.values()) > MOST:
                raise AssertionError("synthsim -p does not end")
            for fd in ready:
                piece = os.read(fd, 65536)
                got[fd] += piece
                if not piece:
                    streams.remove(fd)
        rest = got[out.fileno()] if out else b""
        self.raw += rest
        return self.p.wait(timeout=ENDS_IN), got[self.p.stderr.fileno()].decode(), left_of(rest)


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class LiveTest(unittest.TestCase):
    """synthsim -p: the lines as they come, the sound as it is made."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)

    def path(self, name, data=None):
        path = os.path.join(self.dir.name, name)
        if data is not None:
            with open(path, "wb") as f:
                f.write(data)
        return path

    def at_once(self, lines, *args):
        """synthsim -p with a file for its lines, so that all of them have
        come before there is any sound: how it ended, what it said, and the
        sound."""
        with open(self.path("lines", lines.encode()), "rb") as f:
            p = Playing(self, *args, stdin=f)
        code, said, _ = p.end(close=False)
        return code, said, p.raw

    def good(self, lines, *args):
        code, said, raw = self.at_once(lines, *args)
        self.assertEqual((code, said[:10], said.count("\n")), (0, "synthsim: ", 1), said)
        return raw

    def ended_well(self, ended):
        code, said, rest = ended
        self.assertEqual((code, said[:10], said.count("\n")), (0, "synthsim: ", 1), said)
        return rest

    def wav(self, path, raw, rate=48000):
        """A WAV file that holds this sound, and whose head says so."""
        with open(path, "rb") as f:
            data = f.read()
        self.assertEqual(data[0:4] + data[8:16] + data[36:40], b"RIFFWAVEfmt data")
        self.assertEqual(struct.unpack("<I", data[4:8])[0], len(data) - 8)
        self.assertEqual(struct.unpack("<IHHIIHH", data[16:36]), (16, 1, 2, rate, 4 * rate, 4, 16))
        self.assertEqual(struct.unpack("<I", data[40:44])[0], len(data) - 44)
        self.assertEqual(len(data) % 4, 0)
        self.assertEqual(data[44:], raw)

    def test_the_sound_is_a_scores(self):
        lines = "patch TINE EP\nvolume 0.5\non 3 62.5 90\non 4 55\npress 3 0.4\n"
        raw = self.good(lines)

        def score(rate):
            # the same, as a score: all of it at once, nothing for as long
            # as synthsim -p goes without a look at its lines, and no more
            return "".join("0 " + line + "\n" for line in lines.splitlines()) + \
                "%.9f volume 0.5\n" % (LIVE / rate)
        code, _, data = run(score(48000))
        self.assertEqual((code, len(data) % 4), (0, 0))
        self.assertEqual(raw, data[44:])
        self.assertGreater(max(left_of(raw)), 300)
        self.assertEqual(raw[0::4] + raw[1::4], raw[2::4] + raw[3::4])      # left and right
        # the lines may look as a score's may
        dressed = ("# a comment\n\n   patch   TINE EP   \t\r\nvolume 0.5 # half\r\n"
                   "\ton 3 62.5 90\r\non 4 55#\n   \n  press 3 0.4\n")
        self.assertEqual(self.good(dressed), raw)
        self.assertEqual(self.good(lines[:-1]), raw)        # the last one without its end
        self.assertNotEqual(self.good(lines.replace("volume 0.5", "volume 1")), raw)
        self.assertNotEqual(self.good(lines.replace("on 4 55", "on 4 55 90")), raw)
        # SWELL is the patch that listens to how far down a key is
        swell = "patch SWELL\non 1 60\npress 1 0.8\n"
        self.assertNotEqual(self.good(swell), self.good(swell.replace("press 1 0.8\n", "")))
        self.assertEqual(self.good(swell.replace("press 1", "press 2")),
                         self.good(swell.replace("press 1 0.8\n", "")))
        # another rate
        slow = self.good(lines, "-r", "32000")
        self.assertEqual(slow, run(score(32000), "-r", "32000")[2][44:])
        self.assertNotEqual(slow, raw)

    def test_the_words_of_a_tuning(self):
        scale = self.path("a scale.scl", SCALE)
        for lines, hz in (("on 1 69\n", 440),
                          ("tuning equal 5\nbase 69\ndeg 1 5\n", 880),
                          ("base 69\ntuning equal 13 1901.955\ndeg 1 -13\n", 440 / 3),
                          ("tuning scale %s\nbase 69\ndeg 1 1\n" % scale, 660),
                          ("tuning notes 701.955 1200\nbase 69\ndeg 1 3\n", 1320),
                          ("tuning equal 5\ntuning none\nbase 57\ndeg 1 12\n", 440)):
            p = Playing(self)
            p.say("patch SINE\n" + lines)
            p.take(4800)
            heard = p.take(48000)
            self.assertGreater(max(heard), 300, lines)
            self.assertLessEqual(abs(rises(heard) - hz), 1.01, lines)
            p.say("off 1\n")
            p.take(24000)
            self.assertEqual(loudest(p.take(4800)), 0, lines)       # and it goes on, with nothing
            self.ended_well(p.end())
        # match is taken as a score's is
        fitted = "patch PIPES\ntuning equal 5\nmatch 1\ndeg 1 0\n"
        self.assertNotEqual(self.good(fitted), self.good(fitted.replace("match 1", "match 0")))

    def test_voices_of_a_file(self):
        p = Playing(self, "-b", self.path("voices.syx", BANK))
        p.say("patch VOICE 3\non 1 69\n")
        p.take(4800)
        self.assertLessEqual(abs(rises(p.take(48000)) - 4 * 440), 1.01)
        self.ended_well(p.end())

    def test_the_pipe_is_as_short_as_one_is(self):
        p = Playing(self)
        p.take(1)
        self.assertEqual(fcntl.fcntl(p.p.stdout.fileno(), F_GETPIPE_SZ), PAGE)
        self.ended_well(p.end())
        # one that cannot be made short, for what is in it already: it says
        # so, and plays
        r, w = os.pipe()
        self.addCleanup(os.close, r)
        os.write(w, b"\1" * (2 * PAGE))
        with open(self.path("lines", b"patch SINE\non 1 69\n"), "rb") as f:
            p = subprocess.Popen([SYNTHSIM, "-p"], stdin=f, stdout=w, stderr=subprocess.PIPE)
        self.addCleanup(p.stderr.close)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        os.close(w)
        self.assertTrue(select.select([p.stderr], [], [], 30)[0])   # before there is any sound
        self.assertIn("the pipe cannot be made short", p.stderr.readline().decode())
        raw = drained(r)
        said = p.stderr.read().decode()
        self.assertEqual((p.wait(timeout=30), said.count("\n")), (0, 1), said)
        self.assertEqual(raw[2 * PAGE:], self.good("patch SINE\non 1 69\n"))

    def test_a_line_is_heard_soon(self):
        p = Playing(self)
        p.say("patch SINE\n")
        self.assertEqual(loudest(p.take(4 * (PAGE // 4))), 0)
        time.sleep(0.2)             # it gets as far ahead as it can
        p.say("on 1 69 127\n")
        heard = p.take(PAGE // 4 + LIVE + 4800)
        first = next((i for i, v in enumerate(heard) if v), None)
        # before the note there is what waited in the pipe, what was made
        # and could not be written yet, and the two samples that a note
        # takes to leave zero
        self.assertIsNotNone(first)
        self.assertLessEqual(first, PAGE // 4 + LIVE + 2)
        self.assertIn(rises(p.take(48000)), (439, 440, 441))
        self.ended_well(p.end())

    def test_a_line_that_comes_in_pieces(self):
        p = Playing(self)
        p.say("patch SINE\non 1 6")
        self.assertEqual(loudest(p.take(4096)), 0)
        time.sleep(0.1)
        self.assertEqual(loudest(p.take(4096)), 0)      # it is no line yet
        p.say("9 127\n")
        p.take(4096)
        self.assertIn(rises(p.take(48000)), (439, 440, 441))
        p.say("off 1\non 2 81\nof")                     # two lines and a piece in one
        p.take(9600)
        self.assertLessEqual(abs(rises(p.take(48000)) - 880), 1)
        p.say("f 2\n")
        p.take(24000)
        self.assertEqual(loudest(p.take(4800)), 0)
        self.ended_well(p.end())

    def test_a_wrong_line_is_told_and_passed_over(self):
        code, said, raw = self.at_once("hum 1\non 1\n\n# four\npatch NO SUCH\npatch SINE\n"
                                       "tuning equal 0\n0 on 1 60\non 1.5 60\non 1 69 127\n")
        self.assertEqual(code, 0, said)
        told = said.splitlines()
        self.assertEqual(len(told), 7, said)
        for line, (number, word) in zip(told, ((1, "on, deg, off, press"), (2, "on:"), (5, "patch:"),
                                               (7, "tuning equal:"), (8, "on, deg, off, press"),
                                               (9, "on:"))):
            self.assertTrue(line.startswith("synthsim: line %d: %s" % (number, word)), line)
        self.assertEqual(raw, self.good("patch SINE\non 1 69 127\n"))
        # a line that is longer than is taken: it is passed over to its end,
        # and the lines after it have their numbers
        code, said, raw = self.at_once("patch SINE\n# " + "long " * 2000 + "\non 1 69 127\nhum\n")
        self.assertEqual(code, 0, said)
        told = said.splitlines()
        self.assertEqual(len(told), 3, said)
        self.assertEqual(told[0], "synthsim: line 2: the line is longer than is taken")
        self.assertTrue(told[1].startswith("synthsim: line 4: on, deg, off"), said)
        note = self.good("patch SINE\non 1 69 127\n")

        def late(raw):
            # the note, with nothing before it but silence: there is sound
            # between two pieces of what it reads
            return raw[-len(note):] == note and raw[:-len(note)].strip(b"\0") == b""
        self.assertTrue(late(raw))
        # the longest that is taken, and one that is longer by a letter
        self.assertTrue(late(self.good("patch SINE\n" + " " * 4388 + "on 1 69 127\n")))
        code, said, raw = self.at_once("patch SINE\n" + " " * 4389 + "on 1 69 127\n")
        self.assertEqual((code, loudest(left_of(raw))), (0, 0), said)
        self.assertEqual(said.splitlines()[0], "synthsim: line 2: the line is longer than is taken")
        # a last line that has no end has its number as well
        code, said, _ = self.at_once("patch SINE\n\nhum")
        self.assertEqual((code, said.count("\n")), (0, 2), said)
        self.assertTrue(said.startswith("synthsim: line 3: on, deg, off"), said)

    def test_it_ends_when_the_lines_do(self):
        p = Playing(self)
        p.say("patch SINE\non 1 69\n")
        self.assertGreater(max(p.take(4800)), 300)
        rest = self.ended_well(p.end())             # the key goes up: the note dies away
        self.assertGreaterEqual(len(rest), 2400)
        self.assertEqual(loudest(rest[-2000:]), 0)
        # at `end` as well, and what is after it is not taken
        p = Playing(self)
        p.say("patch SINE\non 1 69\n")
        p.take(4800)
        p.say("end\non 2 81\n")
        rest = self.ended_well(p.end(close=False))
        self.assertEqual(loudest(rest[-2000:]), 0)
        self.assertEqual(loudest(left_of(self.good("patch SINE\nend\non 1 69\n"))), 0)
        # with nothing said at all
        said = self.at_once("")[1]
        self.assertEqual(said, "synthsim: 0.05 s, peak 0.000\n")
        # SWELL rings on for more than a second: here it has one
        p = Playing(self)
        p.say("patch SWELL\non 1 60\n")
        p.take(48000)
        rest = self.ended_well(p.end())
        self.assertGreaterEqual(len(rest), 48000 + 2400)
        self.assertLessEqual(len(rest), PAGE // 4 + LIVE + 48000 + 256 + 2400)
        self.assertGreater(loudest(rest[-2400:]), 0)

    def test_a_reader_that_goes(self):
        take = self.path("take.wav")
        p = Playing(self, "-w", take)
        p.say("patch SINE\non 1 69\n")
        p.take(4800)
        p.p.stdout.close()
        code, said, _ = p.end(close=False)
        self.assertEqual(code, 3, said)
        self.assertEqual(said.count("\n"), 1, said)
        self.assertTrue(said.startswith("synthsim: "), said)
        self.assertIn("nobody takes the sound any more", said)
        with open(take, "rb") as f:                 # the file is whole all the same
            data = f.read()
        self.assertEqual(data[44:44 + len(p.raw)], p.raw)
        self.wav(take, data[44:])
        self.assertEqual(loudest(left_of(data[-8000:])), 0)

    def test_a_file_of_what_was_played(self):
        take = self.path("take.wav")
        p = Playing(self, "-w", take)
        p.say("patch TINE EP\non 1 60\non 2 67 80\n")
        p.take(9600)
        p.say("off 1\n")
        p.take(4800)
        self.ended_well(p.end())
        self.assertGreater(max(left_of(p.raw)), 300)
        self.wav(take, p.raw)
        take = self.path("slow.wav")
        raw = self.good("patch SINE\non 1 69\n", "-w", take, "-r", "32000")
        self.wav(take, raw, 32000)
        # a file that cannot be written
        code, said, raw = self.at_once("on 1 69\n", "-w", os.path.join(self.dir.name, "no", "x.wav"))
        self.assertEqual((code, raw, said), (1, b"", "synthsim: No such file or directory\n"))

    def test_a_signal_ends_it_in_order(self):
        for sign in (signal.SIGTERM, signal.SIGINT):
            take = self.path("take.wav")
            p = Playing(self, "-w", take)
            p.say("patch SINE\non 1 69\n")
            p.take(9600)
            p.p.send_signal(sign)
            rest = self.ended_well(p.end(close=False))
            self.assertGreaterEqual(len(rest), 2400, sign)
            self.assertEqual(loudest(rest[-2000:]), 0, sign)    # the key went up
            self.wav(take, p.raw)
        # the second one ends it where it stands: here, with sound that
        # nobody takes
        p = Playing(self)
        p.say("patch SINE\non 1 69\n")
        p.take(4800)
        p.p.send_signal(signal.SIGTERM)
        time.sleep(0.2)
        self.assertIsNone(p.p.poll())
        p.p.send_signal(signal.SIGTERM)
        self.assertEqual(p.p.wait(timeout=30), -signal.SIGTERM)

    def by_the_clock(self, during, rate=48000):
        """synthsim -p -c with nobody to take its sound, while `during`
        runs: the seconds it took at most, and the seconds of sound."""
        take = self.path("take.wav")
        with open(os.devnull, "wb") as null:
            start = time.monotonic()
            p = Playing(self, "-c", "-w", take, "-r", str(rate), stdout=null)
            during(p)
            self.ended_well(p.end())
            took = time.monotonic() - start
        return took, (os.path.getsize(take) - 44) / 4 / rate

    def test_by_the_clock(self):
        took, sound = self.by_the_clock(lambda p: time.sleep(0.6))
        self.assertGreater(sound, 0.3)              # 0.6 s, less what it takes to begin
        self.assertLess(sound, took + 0.06)         # with the 0.05 s after the end

        def stood(p):
            time.sleep(0.3)
            p.p.send_signal(signal.SIGSTOP)
            time.sleep(0.5)
            p.p.send_signal(signal.SIGCONT)
            time.sleep(0.3)
        # time that it stood still for is not made up for
        took, sound = self.by_the_clock(stood)
        self.assertGreater(sound, 0.3)
        self.assertLess(sound, took - 0.3)

        def busy(p):
            for _ in range(600):
                p.say("volume 1\n")
                time.sleep(0.0005)
        # and lines do not hurry it, however many come; nor does another rate
        took, sound = self.by_the_clock(busy, 24000)
        self.assertGreater(sound, 0.15)
        self.assertLess(sound, took + 0.06)

    def test_what_it_will_not_play_into(self):
        def ends(stdout, *args):
            done = subprocess.run([SYNTHSIM, "-p"] + list(args), stdin=subprocess.DEVNULL,
                                  stdout=stdout, stderr=subprocess.PIPE, timeout=60)
            return done.returncode, done.stderr.decode()
        # a file, or nothing: nobody there takes the sound at its rate
        for name in (self.path("sound.raw"), os.devnull):
            with open(name, "wb") as f:
                code, said = ends(f)
            self.assertEqual(code, 1, name)
            self.assertIn("-c keeps it by the clock", said)
        self.assertEqual(os.path.getsize(self.path("sound.raw")), 0)
        with open(self.path("sound.raw"), "wb") as f:       # by the clock it does
            self.assertEqual(ends(f, "-c")[0], 0)
        self.assertEqual(os.path.getsize(self.path("sound.raw")), 2400 * 4)
        # a terminal
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        for args in ([], ["-c"]):
            code, said = ends(slave, *args)
            self.assertEqual(code, 1, args)
            self.assertIn("not for a terminal", said)
        # a socket is as good as a pipe
        ours, its = socket.socketpair()
        self.addCleanup(ours.close)
        with open(self.path("lines", b"patch SINE\non 1 69\n"), "rb") as f:
            p = subprocess.Popen([SYNTHSIM, "-p"], stdin=f, stdout=its.fileno(),
                                 stderr=subprocess.PIPE)
        its.close()
        self.addCleanup(p.stderr.close)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        raw = drained(ours.fileno())
        said = p.stderr.read().decode()
        self.assertEqual((p.wait(timeout=30), said.count("\n")), (0, 1), said)
        self.assertEqual(raw, self.good("patch SINE\non 1 69\n"))

    def test_usage(self):
        for args in (["-c", "out.wav"], ["-w", "take.wav", "out.wav"], ["-p", "out.wav"],
                     ["-p", "-l"], ["-p", "-s", "0"], ["-p", "-t", "a.scl"], ["-p", "-w"],
                     ["-c"], ["-p", "-x"]):
            done = subprocess.run([SYNTHSIM] + args, stdin=subprocess.DEVNULL, cwd=self.dir.name,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
            self.assertEqual((done.returncode, done.stdout), (2, b""), args)
            self.assertIn("usage", done.stderr.decode())
            self.assertIn("synthsim -p [-c] [-w take.wav]", done.stderr.decode())
            self.assertEqual(os.listdir(self.dir.name), [], args)
        for rate in ("100", "1e9", "what"):
            code, said, raw = self.at_once("on 1 69\n", "-r", rate)
            self.assertEqual((code, raw), (1, b""), rate)
            self.assertIn("rate", said)


if __name__ == "__main__":
    unittest.main()
