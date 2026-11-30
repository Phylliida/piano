#!/usr/bin/env python3
"""Tests for tests/synthsim.c, tools/synth_demo.py and tools/synth_bank.py.

    python3 tests/test_synthsim.py        (or: make test-tools)

The instrument itself is tested in C (tests/test_synth.c), and so is the
reading of DX7 voice files (tests/test_syx.c). This is about what stands
around them on a PC: that synthsim reads a score as its comment says it
does, says which line is wrong when one is, and writes a WAV file a player
will take; that it takes its patches from a voice file when it is given
one; that the scores tools/synth_demo.py writes are scores; and that
tools/synth_bank.py plays the voices of a voice file, each into its file.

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
        for patch in ("32", "TINE EP", "SINE"):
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
