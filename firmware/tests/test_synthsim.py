#!/usr/bin/env python3
"""Tests for tests/synthsim.c and tools/synth_demo.py.

    python3 tests/test_synthsim.py        (or: make test-tools)

The instrument itself is tested in C (tests/test_synth.c). This is about
what stands around it on a PC: that synthsim reads a score as its comment
says it does, says which line is wrong when one is, and writes a WAV file a
player will take; and that the scores tools/synth_demo.py writes are scores.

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

    def test_usage(self):
        for args in ([], ["-r", "48000"], ["a.wav", "b.wav"], ["-x"]):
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
        self.bad("0 on 1 60\n0.5 hum 1\n", 2, "on, off, press")
        self.bad("0 on 1 60\n\n# two\n0.5 on 1\n", 4, "on:")
        self.bad("0 on -1 60\n", 1, "on:")
        self.bad("0 off\n", 1, "off:")
        self.bad("0 press 1\n", 1, "press:")
        self.bad("0 volume\n", 1, "volume:")
        self.bad("0 patch NO SUCH\n", 1, "patch:")
        self.bad("0 patch 99\n", 1, "patch:")
        self.bad("0 patch\n", 1, "patch:")
        self.bad("1 on 1 60\n0.5 off 1\n", 2, "backwards")
        self.bad("4000 on 1 60\n", 1, "backwards")
        self.bad("nan on 1 60\n", 1, "backwards")
        self.bad("0.5\n", 1, "a time")
        self.bad("on 1 60\n", 1, "a time")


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


if __name__ == "__main__":
    unittest.main()
