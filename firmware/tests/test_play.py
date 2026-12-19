#!/usr/bin/env python3
"""Tests for tools/play.py, which plays the keyboard through the computer.

    python3 tests/test_play.py          (or: make test-tools)

`NotesTest` is the arithmetic by itself: steps, layouts, where a key lies.
`VoiceTest` gives the player the console's lines as the hub prints them and
reads what it tells the synth, which here is a list that collects lines:
the notes, the pressure, what a retune does to keys that are down, what is
done when a line does not get to the synth, and every word that can be
typed while it plays.

`SynthTest` is the player's side towards the real synth, build/host/
synthsim, and towards programs that take its sound: small ones written
here, which take it, go away, or do not read. It needs no keyboard.

`KeyboardTest` runs the player against tests/hubsim.c, the hub's and the
tiles' own programs behind a pipe, as test_monitor.py runs the monitor.
One of its tests plays every key of three tiles in six tunings with the
hub in MPE and holds the pitch the player gives a key against the note and
bend the hub gave it. Another plays a key into a WAV file through the real
synth and measures the pitch that is in the file.

Skipped: `SynthTest` and the tests that play a file without
build/host/synthsim, `KeyboardTest` without build/host/hubsim
(`make test-tools` builds both).

Not tested: a real hub, and a sound anybody has heard. pw-cat and aplay
are not run here: the command line each is given is all that is looked at.
"""

import errno
import gc
import io
import math
import os
import queue
import random
import re
import shlex
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import warnings
import wave
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
sys.path.insert(0, HERE)

import monitor  # noqa: E402
import play  # noqa: E402
import test_monitor as monitor_rig  # noqa: E402
import test_synthsim as synth_rig  # noqa: E402
import test_update as rig  # noqa: E402

SYNTHSIM = play.SYNTHSIM
PATCHES = ["TINE EP", "SWELL", "SINES", "SINE", "REED", "KEYS", "PLUCK", "PIPES", "HOLLOW", "BELL",
           "KICK", "TOM", "SNARE", "HI-HAT"]

SETTINGS = {"base": 48, "stepa": 4, "stepb": 7, "divisions": 12, "period": 1200, "tune": 0,
            "channel": 1, "mpe": 0, "pitchbend": 48, "vel1": 100, "vel127": 12000, "bend": 0,
            "aftertouch": 0, "atfrom": 0, "pd": 15}
TILES = ["0 aaaaaaaa at 0,0 fw 0003", "1 bbbbbbbb at 1,0 fw 0003", "2 cccccccc at 0,1 fw 0003",
         "3 dddddddd unplaced fw 0003"]


def never():
    return False


def get(**changed):
    """What the console answers `get`."""
    return ["%s = %d" % item for item in dict(SETTINGS, **changed).items()]


class FakeSound:
    """What play.py's Sound is to the rest of it, with a list for a synth."""

    patches = PATCHES

    def __init__(self, opt=None, out=None):
        self.opt = opt
        self.lines = []
        self.takes = ["nobody", "--at-all"]
        self.room = None                # lines that are still taken; None: all of them
        self.open = True
        self.closed = None

    def say(self, line):
        if not self.open or self.room == 0:
            return False
        if self.room:
            self.room -= 1
        self.lines.append(line)
        return True

    def alive(self):
        return self.open

    def trouble(self):
        return None if self.open else "the synth has ended (exit code 9)"

    def close(self, at_once=False):
        self.closed = "at once" if at_once else "in order"
        return None if at_once else "played 1.00 s, peak 0.500"


class NotesTest(unittest.TestCase):
    def test_a_number_as_it_is_said(self):
        for x, said in ((1.0, "1"), (0.5, "0.5"), (-0.0, "0"), (47.8, "47.8"), (1200, "1200"),
                        (-1e-9, "0"), (1901.955, "1901.955"), (-20.25, "-20.25"), (100.0, "100"),
                        (0.755, "0.755")):
            self.assertEqual(play.number(x), said)

    def test_equal_steps(self):
        e = play.Equal(12)
        self.assertEqual([e.interval(mc) for mc in (701955, 386314, 1200000)], [7, 4, 12])
        self.assertEqual((e.cents(1), e.cents(-3), e.cents(12)), (100, -300, 1200))
        self.assertEqual((e.line, e.said), ("tuning equal 12 1200",
                                            "12 equal steps to 1200 cents"))
        self.assertEqual(play.Equal(24).cents(1), 50)
        for n, period, fifth, third in ((31, 1200, 18, 10), (19, 1200, 11, 6), (5, 1200, 3, 2),
                                        (7, 1200, 4, 2), (13, 1200, 8, 4), (13, 1902, 5, 3),
                                        (13, 1901.955, 5, 3), (53, 1200, 31, 17)):
            e = play.Equal(n, period)
            self.assertEqual((e.interval(701955), e.interval(386314)), (fifth, third), (n, period))
        # exactly between two steps: the higher one, as the hub has it
        half = play.Equal(1, 2)
        self.assertEqual([half.interval(mc) for mc in (1000, -1000, 3000, -3000)], [1, 0, 2, -1])
        half = play.Equal(1, 2.5)
        self.assertEqual([half.interval(mc) for mc in (1250, -1250, 3750)], [1, 0, 2])
        self.assertEqual(play.Equal(13, 1901.955).line, "tuning equal 13 1901.955")

    def test_equal_steps_as_the_hub_sums_them(self):
        # core/notes.c: to the nearest whole number, halves upwards, in whole numbers.
        # A period of 160 cents has the octave on a half for every odd count of steps.
        halves = 0
        for period in (100, 160, 386, 700, 702, 800, 1200, 1902, 2400, 4800):
            for n in range(1, 1201):
                e = play.Equal(n, period)
                for mc in (701955, 386314, 1200000):
                    d = period * 1000
                    self.assertEqual(e.interval(mc), (2 * n * mc + d) // (2 * d), (n, period, mc))
                    halves += (2 * n * mc) % d == 0 and (2 * n * mc // d) % 2
        self.assertGreater(halves, 600)

    def test_equal_steps_that_are_not_taken(self):
        for n, period in ((0, 1200), (1201, 1200), (12, 0), (12, 12001), (-3, 1200)):
            with self.assertRaises(play.Failure, msg=(n, period)):
                play.Equal(n, period)
        play.Equal(1200, 12000)
        play.Equal(1, 1)

    def test_more_steps_than_the_sound_is_fitted_to(self):
        self.assertEqual(play.Equal(256).line, "tuning equal 256 1200")
        many = play.Equal(257)
        self.assertEqual(many.line, "tuning none")
        self.assertEqual(many.said, "257 equal steps to 1200 cents (more than the sound is fitted "
                         "to)")
        self.assertAlmostEqual(many.cents(257), 1200)

    def test_a_scale(self):
        s = play.Scale("/some/where/x.scl", "Fifths and octaves", [701.955, 1200.0])
        self.assertEqual((s.n, s.period), (2, 1200.0))
        got = [s.cents(step) for step in (0, 1, 2, 3, 4, -1, -2, -3)]
        for a, b in zip(got, (0, 701.955, 1200, 1901.955, 2400, -498.045, -1200, -1698.045)):
            self.assertAlmostEqual(a, b, places=9)
        self.assertEqual([s.interval(mc) for mc in (701955, 1200000, 386314, 100000, 1901955,
                                                    -498045, -1200000, 3000000)],
                         [1, 2, 1, 0, 3, -1, -2, 5])
        self.assertEqual(s.said, "x.scl (Fifths and octaves, 2 notes to 1200 cents)")
        self.assertEqual(s.line, "tuning scale /some/where/x.scl")
        # of two steps as near, the higher
        s = play.Scale("x.scl", "", [100.0, 1200.0])
        self.assertEqual([s.interval(mc) for mc in (50000, 49999, 650000, 1250000, -550000,
                                                    -550001)],
                         [1, 0, 2, 3, 0, -1])
        self.assertEqual(s.said, "x.scl (2 notes to 1200 cents)")
        s = play.Scale("x.scl", "", [1200.0])           # half a period from both
        self.assertEqual([s.interval(mc) for mc in (600000, -600000, 1800000, 599999)],
                         [1, 0, 2, 0])
        # a period that is no octave, and steps further off than one of it
        s = play.Scale("x.scl", "", [300.0, 700.0])
        self.assertEqual([s.cents(step) for step in (2, 3, 5, -1, -2, -4)],
                         [700.0, 1000.0, 1700.0, -400.0, -700.0, -1400.0])
        self.assertEqual([s.interval(mc) for mc in (701955, 1200000, 386314, -1000000)],
                         [2, 4, 1, -3])
        # notes in any order, and further from the first than the period: steps 0, 1 and 2
        # are 0, 2500 and -1300 cents, so 100 cents is step -5 and 1100 cents is step 8
        # (and 50 cents is as near to step -5 as to step 0: the step that counts higher)
        s = play.Scale("x.scl", "", [2500.0, -1300.0, 1200.0])
        self.assertEqual([s.cents(step) for step in (-5, 3, 5, 8)], [100.0, 1200.0, -100.0, 1100.0])
        self.assertEqual([s.interval(mc) for mc in (702000, 1200000, 386314, 150000, 1050000,
                                                    -100000, 50000, 2500000)],
                         [8, 3, -5, -5, 8, 5, 0, 1])
        # a description is said as far as it can be printed, and no further than 60 letters
        s = play.Scale("x.scl", " odd\x07\x1b[2J name " + "x" * 80, [1200.0])
        self.assertEqual(s.said, "x.scl (odd[2J name %s, 1 notes to 1200 cents)" % ("x" * 47))
        for cents in ([0.0], [100.0, -5.0]):
            with self.assertRaises(play.Failure):
                play.Scale("x.scl", "", cents)

    def test_the_nearest_step_of_a_scale(self):
        def gone_through(s, millicents):
            """Every step of every period that may hold the nearest one."""
            want, notes = millicents / 1000.0, [0.0] + s.c[:-1]
            first = math.floor((want - s.period / 2 - max(notes)) / s.period) - 1
            last = math.ceil((want + s.period / 2 - min(notes)) / s.period) + 1
            return min(range(first * s.n, (last + 1) * s.n),
                       key=lambda step: (abs(s.cents(step) - want), -step))

        r = random.Random(1213)
        for _ in range(400):
            # halves and quarters of a cent: steps that are as near as each other
            grain = r.choice((0.001, 0.25, 0.5))
            notes = [round(r.uniform(-3000, 3000) / grain) * grain for _ in range(r.randrange(8))]
            s = play.Scale("x.scl", "", notes + [round(r.uniform(50, 2500) / grain) * grain])
            for mc in (play.FIFTH, play.THIRD, play.OCTAVE, r.randrange(-4000, 4000) * 250,
                       r.randrange(-4000000, 4000000)):
                self.assertEqual(s.interval(mc), gone_through(s, mc), (s.c, mc))
        # Notes that lie 400000 of their periods apart, where going through every step
        # would take a day. All three notes come to 700 cents: the one that counts highest.
        s = play.Scale("x.scl", "", [100000.0, -100000.0, 0.5])
        self.assertEqual([s.cents(step) for step in (4200, -595799, 604202)], [700.0] * 3)
        self.assertEqual(s.interval(700000), 604202)
        self.assertEqual(s.interval(700250), 604205)    # between two steps: the higher
        self.assertEqual(s.interval(700249), 604202)
        self.assertEqual(play.layout_steps(s, "fifths"), (s.interval(play.FIFTH), 607202))
        # the least period a scale file has, and the furthest notes
        s = play.Scale("x.scl", "", [100000.0, -100000.0] * 127 + [99999.999, 0.01])
        step = s.interval(play.OCTAVE)
        self.assertLess(abs(s.cents(step) - 1200), 0.005 + 1e-9)
        self.assertEqual(max((step + more for more in range(-600, 600)),
                             key=lambda step: (-abs(s.cents(step) - 1200), step)), step)

    def test_two_scales_are_the_same_or_not(self):
        a = play.Scale("x.scl", "one", [100.0, 1200.0])
        self.assertEqual(a.same, play.Scale("x.scl", "another name", [100.0, 1200.0]).same)
        self.assertNotEqual(a.same, play.Scale("x.scl", "one", [101.0, 1200.0]).same)
        self.assertNotEqual(a.same, play.Scale("y.scl", "one", [100.0, 1200.0]).same)
        self.assertEqual(play.Equal(12).same, play.Equal(12, 1200.0).same)
        self.assertNotEqual(play.Equal(12).same, play.Equal(12, 1201).same)
        self.assertNotEqual(play.Equal(12).same, play.Equal(13).same)

    def test_the_named_layouts(self):
        twelve = play.Equal(12)
        self.assertEqual([play.layout_steps(twelve, name) for name in play.LAYOUTS],
                         [(4, 7), (1, 2), (7, 2), (7, 12)])
        more = play.Equal(31)
        self.assertEqual([play.layout_steps(more, name) for name in play.LAYOUTS],
                         [(10, 18), (3, 5), (18, 5), (18, 31)])
        scale = play.Scale("x.scl", "", [701.955, 1200.0])
        self.assertEqual([play.layout_steps(scale, name) for name in play.LAYOUTS],
                         [(1, 1), (1, 0), (1, 0), (1, 2)])

    def test_where_a_key_lies(self):
        for u, v, key, where in ((0, 0, 0, (0, 0)), (0, 0, 7, (1, 2)), (0, 0, 39, (7, 1)),
                                 (1, 0, 0, (8, -4)), (0, 1, 39, (7, 6)), (-1, 0, 0, (-8, 4)),
                                 (-1, 0, 5, (-7, 4)), (-1, -1, 9, (-7, 3)), (2, 3, 14, (18, 10))):
            self.assertEqual(play.lattice(u, v, key), where, (u, v, key))
        self.assertEqual([play.key_id(at) for at in ((0, 0), (0, 39), (1, 0), (2, 7), (63, 39))],
                         [0, 39, 40, 87, 2559])

    def test_a_patch_by_its_name(self):
        for name, n in ((None, 5), ("7", 7), ("PIPES", 7), ("pipes", 7), (" Tine EP ", 0),
                        ("0", 0), ("9", 9), ("bell", 9)):
            self.assertEqual(play.patch_named(name, PATCHES), n, name)
        for name in ("14", "nothing", "", "-1", "PIPE"):
            with self.assertRaises(play.Failure) as failed:
                play.patch_named(name, PATCHES)
        self.assertEqual(str(failed.exception), "no patch PIPE: there is " + ", ".join(PATCHES))
        # a file of voices has its own names: the first of them unless told, a name as it
        # is before one that only looks like it, and a number is a number
        bank = ["BRASS 1", "  SPACED", "spaced", "3", "E.PIANO #1"]
        for name, n in ((None, 0), ("  SPACED", 1), ("spaced", 2), ("SPACED", 1), ("3", 3),
                        ("e.piano #1", 4), ("4", 4)):
            self.assertEqual(play.patch_named(name, bank), n, name)


class VoiceTest(unittest.TestCase):
    """The player between a hub that is a few lines of text and a synth
    that is a list."""

    def voice(self, *args, layout="harmonic 4 7", tiles=TILES, **changed):
        opt = play.parse(list(args))
        self.box = FakeSound(opt)
        self.out = io.StringIO()
        v = play.Voice(self.box, play.Out(self.out, False), opt, play.chosen(opt))
        self.model = play.Model(v)
        if layout:
            self.model.take_settings(get(**changed), layout)
            self.model.take_tiles(tiles)
        return v

    def lines(self):
        """What the synth has been told since the last look."""
        got, self.box.lines = self.box.lines, []
        return got

    def heard(self):
        """What whoever sits there has been told since the last look."""
        got = self.out.getvalue().splitlines()
        self.out.seek(0)
        self.out.truncate()
        return got

    def down(self, tile, key, vel=90, at=True):
        """The hub's line of a key that goes down. `at`: where the hub has
        its tile: where `tiles` last said, unless told; None for no place."""
        if at is True:
            t = self.model.tiles.get(tile)
            at = (t["u"], t["v"]) if t and t["placed"] else None
        place = " at %d,%d" % at if at else ""
        self.model.stream("ev %d %d on 30 -1 %d%s" % (tile, key, vel, place))
        return self.lines()

    def up(self, tile, key):
        self.model.stream("ev %d %d off 30 -1" % (tile, key))
        return self.lines()

    def depth(self, tile, *pairs):
        self.model.stream("depth %d %s" % (tile, " ".join(str(x) for x in pairs)))
        return self.lines()

    AS_THE_HUB = "plays 12 equal steps to 1200 cents, harmonic 4 7, from note 48 (as the hub " \
                 "has it)"
    SOUND = "the sound: KEYS, match 1, pressure from each tile's `hi`"

    def test_the_sound_first_and_the_notes_when_the_hub_has_said(self):
        self.voice(layout=None)
        self.assertEqual(self.lines(), ["patch 5", "match 1"])
        self.model.take_tiles(TILES)
        self.assertEqual(self.down(0, 7), [])           # nobody knows yet what a key plays
        self.assertEqual(self.heard(), [])
        self.model.take_settings(get(), "harmonic 4 7")
        self.assertEqual(self.lines(), ["alloff", "tuning equal 12 1200", "base 48"])
        self.assertEqual(self.heard(), [self.AS_THE_HUB])
        # the key that was down then is silent until it is struck again
        self.assertEqual(self.depth(0, 7, 255) + self.up(0, 7), [])
        self.assertEqual(self.down(0, 7), ["on 7 66.0000 90", "press 7 1"])

        self.voice("--patch", "pipes", "--match", "0.25", "--volume", "0.5", layout=None)
        self.assertEqual(self.lines(), ["patch 7", "volume 0.5", "match 0.25"])
        self.voice("--volume", "0", layout=None)
        self.assertEqual(self.lines(), ["patch 5", "volume 0", "match 1"])
        # and with -v every line to the synth is shown
        opt, out = play.parse(["-v"]), io.StringIO()
        play.Voice(FakeSound(opt), play.Out(out, opt.verbose), opt, play.chosen(opt))
        self.assertEqual(out.getvalue().splitlines(), ["    synth < patch 5",
                                                       "    synth < match 1"])

    def test_a_key_plays_its_note(self):
        self.voice()
        self.lines()
        self.assertEqual(self.down(0, 7), ["on 7 66.0000 90"])
        self.assertEqual(self.down(1, 0, 64), ["on 40 52.0000 64"])
        self.assertEqual(self.down(2, 39, 127), ["on 119 118.0000 127"])
        self.assertEqual(self.up(1, 0), ["off 40"])
        self.assertEqual(self.up(0, 7), ["off 7"])
        self.assertEqual(self.up(0, 7), [])             # an `off` too many
        self.assertEqual(self.up(2, 39), ["off 119"])
        self.assertEqual(self.heard(), [self.AS_THE_HUB])

    def test_the_hubs_tuning(self):
        self.voice(divisions=19, stepa=6, stepb=11, tune=-20, layout="harmonic 6 11")
        self.assertEqual(self.lines()[2:], ["alloff", "tuning equal 19 1200", "base 47.8"])
        self.assertEqual(self.heard(), ["plays 19 equal steps to 1200 cents, harmonic 6 11, from "
                                        "note 47.8 (as the hub has it)"])
        # 28 steps of 1200 / 19 cents above 47.8
        self.assertEqual(self.down(0, 7), ["on 7 65.4842 90"])
        self.voice(divisions=13, period=1902, stepa=3, stepb=5, base=60, layout="custom 3 5")
        self.assertEqual(self.lines()[2:], ["alloff", "tuning equal 13 1902", "base 60"])
        self.assertEqual(self.heard(), ["plays 13 equal steps to 1902 cents, custom 3 5, from "
                                        "note 60 (as the hub has it)"])
        self.assertEqual(self.down(1, 0), ["on 40 65.8523 90"])     # 8 * 3 - 4 * 5 = 4 steps

    def test_a_base_chosen_here_is_the_note_itself(self):
        self.voice("--base", "60", tune=37)             # the hub's `tune` goes with its `base`
        self.assertEqual(self.lines()[2:], ["alloff", "tuning equal 12 1200", "base 60"])
        self.assertEqual(self.heard(), ["plays 12 equal steps to 1200 cents, harmonic 4 7, from "
                                        "note 60 (the base chosen here)"])
        self.assertEqual(self.down(0, 0), ["on 0 60.0000 90"])
        self.voice("--base", "0", tune=37)
        self.assertEqual(self.lines()[2:], ["alloff", "tuning equal 12 1200", "base 0"])
        self.assertEqual(self.heard(), ["plays 12 equal steps to 1200 cents, harmonic 4 7, from "
                                        "note 0 (the base chosen here)"])
        self.assertEqual(self.down(0, 7), ["on 7 18.0000 90"])

    def test_keys_that_are_silent(self):
        self.voice()
        self.lines()
        self.assertEqual(self.down(3, 0), [])           # a tile that has no place
        self.assertEqual(self.down(9, 0), [])           # a tile nobody has listed
        self.assertEqual(self.up(3, 0) + self.up(9, 0), [])
        # notes that MIDI has no number for, to the half as the hub rounds
        self.voice(base=120)
        self.lines()
        self.assertEqual(self.down(0, 0), ["on 0 120.0000 90"])
        self.assertEqual(self.down(0, 1), ["on 1 127.0000 90"])
        self.assertEqual(self.down(0, 2) + self.down(0, 7), [])
        self.assertEqual(self.depth(0, 2, 255) + self.up(0, 2), [])
        for base, plays in (("109.4", ["on 7 127.4000 90"]), ("109.5", []), ("-18.5",
                            ["on 7 -0.5000 90"]), ("-18.6", [])):
            self.voice("--base=" + base)
            self.lines()
            self.assertEqual(self.down(0, 7), plays, base)
        self.voice(base=110, divisions=24, stepa=1, stepb=17, layout="custom 1 17")
        self.lines()
        self.assertEqual(self.down(0, 2), ["on 2 127.0000 90"])     # 34 quarter tones up
        self.assertEqual(self.down(0, 7), [])                       # 35: 127.5
        self.voice(base=-18, divisions=24, stepa=1, stepb=17, layout="custom 1 17")
        self.lines()
        self.assertEqual(self.down(0, 7), ["on 7 -0.5000 90"])

    def test_how_far_down_a_key_is(self):
        self.voice()
        self.lines()
        self.down(0, 7)
        self.assertEqual(self.depth(0, 7, 204), ["press 7 0.5"])
        self.assertEqual(self.depth(0, 7, 204), [])
        self.assertEqual(self.depth(0, 7, 255), ["press 7 1"])
        self.assertEqual(self.depth(0, 7, 153), ["press 7 0"])
        self.assertEqual(self.depth(0, 7, 100) + self.depth(0, 7, 0), [])
        self.assertEqual(self.depth(0, 8, 255), [])     # a key that does not sound
        # the depth is known before the note begins, and two keys are in a line
        self.assertEqual(self.depth(0, 9, 230), [])
        self.assertEqual(self.down(0, 9), ["on 9 80.0000 90", "press 9 0.755"])
        self.assertEqual(self.depth(0, 7, 204, 9, 255), ["press 7 0.5", "press 9 1"])
        self.assertEqual(self.up(0, 9), ["off 9"])
        self.assertEqual(self.depth(0, 9, 240), [])
        self.assertEqual(self.depth(0, 7, 300), ["press 7 1"])      # a line that came wrong

    def test_pressure_counts_from_where_a_tiles_notes_begin(self):
        v = self.voice()
        self.lines()
        v.his({0: 800, 1: 1000, 2: 0})
        self.down(0, 7), self.down(1, 7), self.down(2, 7)
        self.assertEqual(self.depth(0, 7, 204) + self.depth(0, 7, 230), ["press 7 0.51"])
        self.assertEqual(self.depth(1, 7, 254) + self.depth(1, 7, 255), ["press 47 1"])
        self.assertEqual(self.depth(2, 7, 51), ["press 87 0.2"])
        v.his({})                                       # tiles that have not said: 600
        self.assertEqual(self.depth(0, 7, 204), ["press 7 0.5", "press 87 0"])

    def test_pressure_as_the_options_have_it(self):
        v = self.voice("--press-from", "0")
        self.lines()
        v.his({0: 800})
        self.down(0, 7)
        self.assertEqual(self.depth(0, 7, 51), ["press 7 0.2"])
        self.assertFalse(v.wants_hi())
        v = self.voice("--no-pressure")
        self.lines()
        self.down(0, 7)
        self.assertEqual(self.depth(0, 7, 255), [])
        self.assertFalse(v.wants_hi())
        self.assertTrue(self.voice().wants_hi())

    def test_a_retune_silences_what_sounds(self):
        self.voice()
        self.lines(), self.heard()
        self.down(0, 7), self.depth(0, 7, 204)
        self.model.take_settings(get(divisions=19, stepa=6, stepb=11), "harmonic 6 11")
        self.assertEqual(self.lines(), ["alloff", "tuning equal 19 1200", "base 48"])
        self.assertEqual(self.heard(), ["plays 19 equal steps to 1200 cents, harmonic 6 11, from "
                                        "note 48 (as the hub has it)"])
        self.assertEqual(self.depth(0, 7, 255) + self.up(0, 7), [])
        self.assertEqual(self.down(0, 7), ["on 7 65.6842 90", "press 7 1"])
        # the same said again, and a setting that is nothing to the notes: nothing
        self.model.take_settings(get(divisions=19, stepa=6, stepb=11), "harmonic 6 11")
        self.model.take_settings(get(divisions=19, stepa=6, stepb=11, vel1=50, mpe=15, channel=3),
                                 "harmonic 6 11")
        self.assertEqual(self.lines() + self.heard(), [])
        self.assertEqual(self.up(0, 7), ["off 7"])
        # each of the things a note is made of
        was = dict(divisions=19, stepa=6, stepb=11)
        for name, value, tuning, base in (("tune", 10, "19 1200", "48.1"), ("base", 50, "19 1200",
                                          "50"), ("period", 1300, "19 1300", "48"),
                                          ("stepa", 5, "19 1200", "48"),
                                          ("stepb", 12, "19 1200", "48")):
            self.down(0, 7)
            self.model.take_settings(get(**dict(was, **{name: value})), "harmonic 6 11")
            self.assertEqual(self.lines(), ["alloff", "tuning equal " + tuning, "base " + base],
                             name)
            self.model.take_settings(get(**was), "harmonic 6 11")
            self.lines()
            self.up(0, 7)
        # the layout's name alone: said, and nothing falls silent
        self.heard()
        self.down(0, 7)
        self.model.take_settings(get(**was), "custom 6 11")
        self.assertEqual(self.lines(), [])
        self.assertEqual(self.heard(), ["plays 19 equal steps to 1200 cents, custom 6 11, from "
                                        "note 48 (as the hub has it)"])
        self.assertEqual(self.up(0, 7), ["off 7"])

    def test_settings_no_hub_gives(self):
        v = self.voice(divisions=0)
        self.assertEqual(self.lines(), ["patch 5", "match 1"])
        self.assertEqual(self.heard(), ["nothing plays: an equal tuning has 1 to 1200 steps to a "
                                        "period of 1 to 12000 cents"])
        self.assertEqual(self.down(0, 7), [])
        self.model.take_settings(get(divisions=0), "harmonic 4 7")  # the same again: said once
        self.assertEqual(self.lines() + self.heard(), [])
        self.model.take_settings(get(), "harmonic 4 7")
        self.assertEqual(self.lines(), ["alloff", "tuning equal 12 1200", "base 48"])
        self.down(0, 7)
        self.model.take_settings(get(period=0), "harmonic 4 7")
        self.assertEqual(self.lines(), ["alloff"])
        self.assertEqual(self.up(0, 7) + self.down(0, 7), [])
        # asked, it says why; and what is chosen here may mend it
        why = "nothing plays: an equal tuning has 1 to 1200 steps to a period of 1 to 12000 cents"
        self.heard()
        self.assertEqual(self.typed(v, "show"), ([], [why, self.SOUND]))
        self.assertEqual(self.typed(v, "base 60"), ([], [why]))
        self.assertEqual(self.typed(v, "equal 12")[1],
                         ["plays 12 equal steps to 1200 cents, harmonic 4 7, from note 60 (the "
                          "tuning, the base chosen here)"])

    def test_keys_that_are_let_go_by_what_happens(self):
        self.voice()
        self.lines()
        self.down(0, 7), self.down(1, 0), self.down(2, 39)
        self.model.take_tiles(TILES[:2])                # a tile is gone
        self.assertEqual(self.lines(), ["off 119"])
        self.model.take_tiles(TILES)
        self.model.take_info(1, ["heard 3 ms ago, 0 keys down"])    # an `off` was lost on the way
        self.assertEqual(self.lines(), ["off 40"])
        self.model.take_info(0, ["heard 3 ms ago, 1 keys down"])
        self.assertEqual(self.lines(), [])
        self.down(2, 39)
        self.model.offline("the hub has gone")
        self.assertEqual(self.lines(), ["off 7", "off 119"])
        # and when it is back with what it had, nothing more is said or done
        self.heard()
        self.model.take_settings(get(), "harmonic 4 7")
        self.model.take_tiles(TILES)
        self.assertEqual(self.lines() + self.heard(), [])
        # a tile that is another one now, under the same number
        self.down(1, 0)
        self.model.take_tiles([TILES[0], "1 eeeeeeee at 1,0 fw 0003"] + TILES[2:])
        self.assertEqual(self.lines(), [])
        self.model.take_info(1, ["heard 3 ms ago, 0 keys down"])
        self.assertEqual(self.lines(), ["off 40"])

    def test_a_key_struck_again_with_no_off_between(self):
        self.voice()
        self.lines()
        self.down(0, 7)
        self.assertEqual(self.down(0, 7, 20), ["off 7", "on 7 66.0000 20"])
        self.assertEqual(self.up(0, 7), ["off 7"])

    def test_a_tile_gets_its_place_later(self):
        self.voice(tiles=TILES[:3] + ["3 dddddddd unplaced"])
        self.lines()
        self.assertEqual(self.down(3, 0), [])
        self.model.take_tiles(TILES[:3] + ["3 dddddddd at -1,0 fw 0003"])
        self.assertEqual(self.lines(), [])              # the key that is down stays as it is
        self.up(3, 0)
        self.assertEqual(self.down(3, 0), ["on 120 44.0000 90"])    # -8 * 4 + 4 * 7 = -4

    def test_a_keys_place_is_its_lines(self):
        """Where a key's tile is, the hub's line of the key says, and its
        note is made of that. `tiles` is asked once a second: a tile that
        joins moves the others at the hub before then."""
        self.voice()
        self.lines()
        self.assertEqual(self.down(0, 0) + self.up(0, 0), ["on 0 48.0000 90", "off 0"])
        # the hub has moved the tiles, and `tiles` has not been asked since
        self.assertEqual(self.down(0, 0, at=(1, 0)), ["on 0 52.0000 90"])
        self.assertEqual(self.down(1, 0, at=(0, 0)), ["on 40 48.0000 90"])
        self.assertEqual(self.up(0, 0) + self.up(1, 0), ["off 0", "off 40"])
        # a tile that `tiles` has not listed yet, and one it lists without a place
        self.assertEqual(self.down(9, 0, at=(-1, 0)), ["on 360 44.0000 90"])
        self.assertEqual(self.down(3, 7, at=(0, 0)), ["on 127 66.0000 90"])
        self.assertEqual(self.depth(9, 0, 204), ["press 360 0.5"])
        self.assertEqual(self.up(9, 0) + self.up(3, 7), ["off 360", "off 127"])
        # no place in the line: silent, wherever `tiles` has the tile
        self.assertEqual(self.down(0, 7, at=None) + self.depth(0, 7, 255) + self.up(0, 7), [])
        # a key that is down is not let go by the first word of its tile
        self.down(9, 0, at=(-1, 0))
        self.model.take_tiles(TILES + ["9 eeeeeeee at 0,0 fw 0003"])
        self.assertEqual(self.lines(), [])
        self.assertEqual(self.up(9, 0), ["off 360"])
        self.assertEqual(self.down(9, 0), ["on 360 48.0000 90", "press 360 0.5"])

    def test_lines_the_synth_does_not_take(self):
        self.voice()
        self.lines(), self.heard()
        self.down(0, 7)
        self.box.room = 0
        self.assertEqual(self.down(0, 8) + self.up(0, 7) + self.depth(0, 8, 255), [])
        self.assertEqual(self.heard(), ["the synth does not take its lines (is its sound not "
                                        "taken?): what is played now is not heard"])
        self.box.room = None
        # the next thing that happens: all of it again, from silence
        self.assertEqual(self.depth(0, 8, 250), ["alloff", "patch 5", "match 1",
                                                 "tuning equal 12 1200", "base 48"])
        self.assertEqual(self.heard(), ["the synth takes its lines again: keys that are down are "
                                        "silent until they are struck again"])
        self.assertEqual(self.depth(0, 8, 255) + self.up(0, 8), [])
        self.assertEqual(self.down(0, 8), ["on 8 73.0000 90", "press 8 1"])
        # a line lost in the middle of what a key does
        self.box.room = 1
        self.assertEqual(self.down(0, 7) + self.depth(0, 7, 255) + self.depth(0, 7, 204),
                         ["on 7 66.0000 90"])
        self.box.room = 2
        self.assertEqual(self.depth(0, 7, 230), ["alloff", "patch 5"])  # no further than that
        self.assertEqual(self.heard(), ["the synth does not take its lines (is its sound not "
                                        "taken?): what is played now is not heard"])
        self.box.room = None
        self.model.take_tiles(TILES)                    # asked every second, keys or none
        self.assertEqual(self.lines(), ["alloff", "patch 5", "match 1", "tuning equal 12 1200",
                                        "base 48"])
        self.assertEqual(len(self.heard()), 1)
        self.assertEqual(self.depth(0, 7, 255) + self.up(0, 7), [])

    def test_what_was_typed_meanwhile_is_not_lost_with_the_line(self):
        v = self.voice("--volume", "0.5")
        self.lines()
        self.box.room = 0
        v.typed("patch pipes")
        v.typed("match 0.5")
        v.typed("volume 0.25")
        v.typed("equal 13")
        self.box.room = None
        self.model.take_tiles(TILES)
        self.assertEqual(self.lines(), ["alloff", "patch 7", "volume 0.25", "match 0.5",
                                        "tuning equal 13 1200", "base 48"])
        # one line lost and room again at once: nothing more goes out of its turn
        self.box.room = 0
        v.typed("match 0.75")
        self.box.room = None
        v.typed("volume 1")
        self.assertEqual(self.lines(), [])
        self.model.take_tiles(TILES)
        self.assertEqual(self.lines(), ["alloff", "patch 7", "volume 1", "match 0.75",
                                        "tuning equal 13 1200", "base 48"])

    def test_the_model_answers_as_the_monitors_does(self):
        self.voice(tiles=TILES[:2])
        self.assertEqual(self.model.take_tiles(TILES), [2, 3])      # the numbers that are new
        up = "up %d s, 0 bad frames, 0 frames dropped from a full queue"
        self.assertEqual([self.model.take_info(1, [up % 100]), self.model.take_info(1, [up % 3])],
                         [False, True])                             # it has started again

    def test_where_the_notes_begin_as_the_tiles_answer(self):
        v = self.voice()

        class Asked(play.Session):
            def __init__(self, model, answers):
                self.model, self.keep, self.was, self.rounds = model, False, {}, 0
                self.answers, self.asked = answers, []

            def ask(self, line):
                self.asked.append(line)
                got = self.answers.get(line, [])
                if isinstance(got, Exception):
                    raise got
                return got

        s = Asked(self.model, {"tget all hi": ["tile 0: hi = 800", "tile 1: hi = 650 or so",
                                               "nonsense", "tile 3: hi = 700"]})
        s.posmodes()
        self.assertEqual(s.asked, ["tget all posmode", "tget all hi"])
        self.assertEqual(v.hi, {0: 800, 3: 700})
        # one that does not answer: the others' are taken, and it is asked again the next time
        s.rounds = 1
        s.answers["tget all hi"] = play.HubError("tile 1 does not answer",
                                                 ["tile 0: hi = 500", "tile 2: hi = 550"])
        s.posmodes()
        self.assertEqual(v.hi, {0: 500, 2: 550})
        s.answers["tget all hi"] = ["tile %d: hi = 600" % n for n in range(4)]
        s.posmodes()
        self.assertEqual((sorted(v.hi), len(s.asked)), ([0, 1, 2, 3], 6))
        s.posmodes()                                    # all have said: with the settings again
        self.assertEqual(s.asked[6:], ["tget all posmode"])
        s.rounds = 5
        s.posmodes()
        self.assertEqual(s.asked[7:], ["tget all posmode", "tget all hi"])
        # and never when pressure counts from a depth, or is not told
        for args in (["--press-from", "100"], ["--no-pressure", "--page"]):
            v = self.voice(*args)
            s = Asked(self.model, {"tget all hi": ["tile 0: hi = 800"]})
            s.posmodes()
            self.assertEqual((s.asked, v.hi), (["tget all posmode"], {}), args)

    def test_two_threads_say_a_line_each(self):
        class Slow:
            """A stream that takes its time over a line."""
            inside = most = 0

            def __init__(self):
                self.text = []

            def write(self, text):
                self.inside += 1
                self.most = max(self.most, self.inside)
                time.sleep(0.05)
                self.text.append(text)
                self.inside -= 1

            def flush(self):
                pass

        slow = Slow()
        out = play.Out(slow, False)
        threads = [threading.Thread(target=out.say, args=("line %d" % i,)) for i in range(4)]
        for t in threads:
            t.start()
        for t in threads:
            t.join()
        self.assertEqual(slow.most, 1)                  # one at a time has the stream
        self.assertEqual(sorted(slow.text), ["line %d\n" % i for i in range(4)])

    def test_a_synth_that_has_ended(self):
        self.voice()
        self.lines(), self.heard()
        self.box.open = False
        self.assertEqual(self.down(0, 7) + self.up(0, 7), [])
        self.assertEqual(self.heard(), [])              # main() says why it ends

    # -- what is typed while it plays

    def typed(self, v, text):
        """A line typed: what the synth was told, and what was said."""
        v.typed(text)
        return self.lines(), self.heard()

    def refused(self, v, text):
        with self.assertRaises(play.Failure) as failed:
            v.typed(text)
        self.assertEqual(self.lines() + self.heard(), [], text)
        return str(failed.exception)

    def started(self, *args, **more):
        v = self.voice(*args, **more)
        self.lines(), self.heard()
        return v

    def test_typed_the_sound(self):
        v = self.started()
        self.assertEqual(self.typed(v, "patch pipes"),
                         (["patch 7"], [self.SOUND.replace("KEYS", "PIPES")]))
        self.assertEqual(self.typed(v, "  patch   0 "),
                         (["patch 0"], [self.SOUND.replace("KEYS", "TINE EP")]))
        self.assertEqual(self.typed(v, "patch tine ep")[0], ["patch 0"])
        self.assertEqual(self.refused(v, "patch nothing"),
                         "no patch nothing: there is " + ", ".join(PATCHES))
        self.assertEqual(self.refused(v, "patch"),
                         "no patch without a name: there is " + ", ".join(PATCHES))
        self.assertEqual(self.typed(v, "match 0.5"),
                         (["match 0.5"], ["the sound: TINE EP, match 0.5, pressure from each "
                                          "tile's `hi`"]))
        self.assertEqual(self.typed(v, "match 0")[0], ["match 0"])
        self.assertEqual(self.typed(v, "match 1")[0], ["match 1"])
        for text in ("match 2", "match -0.1", "match", "match x", "match 0.5 0.5", "match nan",
                     "match inf"):
            self.assertEqual(self.refused(v, text), "match: 0 to 1")
        self.assertEqual(self.typed(v, "volume 0.3"),
                         (["volume 0.3"], ["the sound: TINE EP, match 1, volume 0.3, pressure "
                                           "from each tile's `hi`"]))
        self.assertEqual(self.typed(v, "volume 0"),
                         (["volume 0"], ["the sound: TINE EP, match 1, volume 0, pressure from "
                                         "each tile's `hi`"]))
        self.assertEqual(self.refused(v, "volume loud"), "volume: a number")
        self.assertEqual(self.typed(v, "patches"),
                         ([], ["  ".join(f"{i} {name}" for i, name in enumerate(PATCHES))]))
        self.assertEqual(self.typed(v, "help"), ([], play.HELP.splitlines()))
        self.assertEqual(self.typed(v, ""), ([], []))
        self.assertEqual(self.typed(v, "   "), ([], []))
        self.assertEqual(self.refused(v, "nonsense 3"),
                         "nonsense: not a word here (`help` lists them)")
        self.assertFalse(v.quit)
        self.assertEqual(self.typed(v, "quit"), ([], []))
        self.assertTrue(v.quit)

    def test_every_word_of_the_help_is_a_word(self):
        v = self.started()
        words = set(re.findall(r"(?m)^([a-z]+)", play.HELP)) | {"patches"}
        self.assertEqual(len(words), 14)
        for word in sorted(words - {"quit"}):
            try:
                v.typed(word)
            except play.Failure as e:
                self.assertNotIn("not a word here", str(e), word)
        self.assertFalse(v.quit)

    def test_typed_a_tuning(self):
        v = self.started()
        self.down(0, 7)
        self.assertEqual(self.typed(v, "equal 13"),
                         (["alloff", "tuning equal 13 1200", "base 48"],
                          ["plays 13 equal steps to 1200 cents, harmonic 4 8, from note 48 (the "
                           "tuning chosen here)"]))
        self.assertEqual(self.up(0, 7), [])
        self.assertEqual(self.down(0, 7), ["on 7 66.4615 90"])      # 20 steps of 1200 / 13 cents
        # the same again: said, and what sounds goes on sounding
        self.assertEqual(self.typed(v, "equal 13"),
                         ([], ["plays 13 equal steps to 1200 cents, harmonic 4 8, from note 48 "
                               "(the tuning chosen here)"]))
        self.assertEqual(self.typed(v, "equal 13 1902"),
                         (["alloff", "tuning equal 13 1902", "base 48"],
                          ["plays 13 equal steps to 1902 cents, harmonic 3 5, from note 48 (the "
                           "tuning chosen here)"]))
        self.assertEqual(self.typed(v, "equal 300")[0], ["alloff", "tuning none", "base 48"])
        for text in ("equal", "equal x", "equal 12 1200 3", "equal inf"):
            self.assertEqual(self.refused(v, text),
                             "equal: how many steps, and perhaps the period in cents")
        self.assertEqual(self.refused(v, "equal 12.5"), "equal: a whole number of steps")
        self.assertIn("1 to 1200 steps", self.refused(v, "equal 0"))
        self.assertEqual(self.refused(v, "scale"), "scale: a Scala scale file")
        # what the hub says later is still heard, and the tuning stays the one chosen here
        self.model.take_settings(get(base=50), "harmonic 4 7")
        self.assertEqual(self.lines(), ["alloff", "tuning none", "base 50"])
        self.model.take_settings(get(base=50, divisions=19, stepa=6, stepb=11), "harmonic 6 11")
        self.assertEqual(self.lines(), [])
        self.heard()
        self.assertEqual(self.typed(v, "hub"),
                         (["alloff", "tuning equal 19 1200", "base 50"],
                          ["plays 19 equal steps to 1200 cents, harmonic 6 11, from note 50 (as "
                           "the hub has it)"]))

    def test_typed_a_scale(self):
        v = self.started()
        with tempfile.TemporaryDirectory() as where:
            scale = os.path.join(os.path.realpath(where), "fifths.scl")
            with open(scale, "wb") as f:
                f.write(FIFTHS)
            self.assertEqual(self.typed(v, "scale  %s " % scale),
                             (["alloff", "tuning scale " + scale, "base 48"],
                              ["plays fifths.scl (Fifths and octaves, 2 notes to 1200 cents), "
                               "harmonic 1 1, from note 48 (the tuning chosen here)"]))
            # the key at 1, 2: three steps, a fifth above an octave (1901.955 cents)
            self.assertEqual(self.down(0, 7), ["on 7 67.0195 90"])
            self.assertEqual(self.refused(v, "scale " + scale + "x"),
                             scale + "x: No such file or directory")
        self.assertEqual(self.typed(v, "hub")[1], [self.AS_THE_HUB])

    def test_typed_a_layout_and_a_base(self):
        v = self.started()
        self.assertEqual(self.typed(v, "layout wicki"),
                         (["alloff", "tuning equal 12 1200", "base 48"],
                          ["plays 12 equal steps to 1200 cents, wicki 7 2, from note 48 (the "
                           "layout chosen here)"]))
        self.assertEqual(self.down(0, 7), ["on 7 59.0000 90"])      # 7 + 2 * 2 steps
        self.assertEqual(self.typed(v, "equal 31"),
                         (["alloff", "tuning equal 31 1200", "base 48"],
                          ["plays 31 equal steps to 1200 cents, wicki 18 5, from note 48 (the "
                           "tuning, the layout chosen here)"]))
        self.assertEqual(self.typed(v, "steps 2 -3"),
                         (["alloff", "tuning equal 31 1200", "base 48"],
                          ["plays 31 equal steps to 1200 cents, custom 2 -3, from note 48 (the "
                           "tuning, the layout chosen here)"]))
        # another tuning: the two steps stay as they were typed, until a layout is named
        self.assertEqual(self.typed(v, "equal 19")[1],
                         ["plays 19 equal steps to 1200 cents, custom 2 -3, from note 48 (the "
                          "tuning, the layout chosen here)"])
        self.typed(v, "equal 31")
        self.assertEqual(self.typed(v, "layout fifths")[1],
                         ["plays 31 equal steps to 1200 cents, fifths 18 31, from note 48 (the "
                          "tuning, the layout chosen here)"])
        self.assertEqual(self.typed(v, "base 60.5"),
                         (["alloff", "tuning equal 31 1200", "base 60.5"],
                          ["plays 31 equal steps to 1200 cents, fifths 18 31, from note 60.5 (the "
                           "tuning, the layout, the base chosen here)"]))
        self.up(0, 7)
        self.assertEqual(self.down(1, 0), ["on 40 68.2419 90"])     # 8 * 18 - 4 * 31 = 20 steps
        self.assertEqual(self.refused(v, "layout sideways"),
                         "layout: harmonic, janko, wicki, fifths")
        self.assertEqual(self.refused(v, "layout"), "layout: harmonic, janko, wicki, fifths")
        for text in ("steps", "steps 1", "steps 1 2 3", "steps 1.5 2", "steps a b"):
            self.assertEqual(self.refused(v, text), "steps: two whole numbers")
        most = (1 << 53) - 1
        for line in (f"steps {most + 1} 0", f"steps 0 {-most - 1}"):
            self.assertEqual(self.refused(v, line), f"steps: -{most} to {most}")
        self.assertIn(f", custom {-most} {most}, ", self.typed(v, f"steps {-most} {most}")[1][0])
        self.assertEqual(self.refused(v, "base"), "base: a note (60 is middle C)")
        self.assertEqual(self.refused(v, "base 501"), "base: -500 to 500")
        self.assertEqual(self.refused(v, "base -500.5"), "base: -500 to 500")
        self.assertEqual(self.refused(v, "base 500.5"), "base: -500 to 500")
        self.assertIn(", from note 500 (", self.typed(v, "base 500")[1][0])
        self.assertIn(", from note -500 (", self.typed(v, "base -500")[1][0])
        self.assertEqual(self.typed(v, "hub")[1], [self.AS_THE_HUB])
        self.assertEqual(self.typed(v, "hub"), ([], [self.AS_THE_HUB]))

    def test_the_hubs_layout_for_a_tuning_chosen_here(self):
        # one with a name is worked out again for the tuning
        self.voice("--equal", "31", stepa=7, stepb=2, layout="wicki 7 2")
        self.assertEqual(self.heard(), ["plays 31 equal steps to 1200 cents, wicki 18 5, from "
                                        "note 48 (the tuning chosen here)"])
        # a custom one has only its two steps
        v = self.voice("--equal", "31", stepa=3, stepb=5, layout="custom 3 5")
        self.assertEqual(self.heard(), ["plays 31 equal steps to 1200 cents, custom 3 5, from "
                                        "note 48 (the tuning chosen here): the hub's custom "
                                        "steps, taken as they are"])
        self.lines()
        self.assertEqual(self.down(0, 7), ["on 7 53.0323 90"])      # 13 steps of 1200 / 31 cents
        self.assertEqual(self.typed(v, "layout janko")[1],
                         ["plays 31 equal steps to 1200 cents, janko 3 5, from note 48 (the "
                          "tuning, the layout chosen here)"])
        # the hub's own tuning with a layout chosen here
        self.voice("--layout", "janko", divisions=31, stepa=10, stepb=18)
        self.assertEqual(self.heard(), ["plays 31 equal steps to 1200 cents, janko 3 5, from "
                                        "note 48 (the layout chosen here)"])
        self.voice("--steps", "1", "0", "--base", "60", "--equal", "5", "--period", "1000")
        self.assertEqual(self.heard(), ["plays 5 equal steps to 1000 cents, custom 1 0, from "
                                        "note 60 (the tuning, the layout, the base chosen here)"])
        self.assertEqual(self.lines()[2:], ["alloff", "tuning equal 5 1000", "base 60"])

    def test_typed_pressure(self):
        v = self.started()
        self.down(0, 7), self.down(0, 8), self.depth(0, 7, 204)
        self.assertEqual(self.typed(v, "pressure off"),
                         (["press 7 0"], ["the sound: KEYS, match 1, pressure not told"]))
        self.assertEqual(self.depth(0, 7, 255, 8, 255), [])
        self.assertFalse(v.wants_hi())
        self.assertEqual(self.typed(v, "pressure on"), ([], [self.SOUND]))
        self.assertTrue(v.wants_hi())
        self.assertEqual(self.depth(0, 7, 204), ["press 7 0.5", "press 8 1"])
        self.assertEqual(self.typed(v, "pressure 0"),
                         ([], ["the sound: KEYS, match 1, pressure from depth 0"]))
        self.assertFalse(v.wants_hi())
        self.assertEqual(self.depth(0, 7, 51), ["press 7 0.2"])
        self.assertEqual(self.typed(v, "pressure 254")[1],
                         ["the sound: KEYS, match 1, pressure from depth 254"])
        self.assertEqual(self.depth(0, 7, 254) + self.depth(0, 7, 255), ["press 7 0", "press 7 1"])
        for text in ("pressure", "pressure 255", "pressure -1", "pressure 1.5", "pressure deep"):
            self.assertIn("0 to 254", self.refused(v, text), text)
        self.assertEqual(self.typed(v, "pressure on")[1], [self.SOUND])
        # keys that were silenced have no pressure to take back
        self.assertEqual(self.typed(v, "panic")[0], ["alloff"])
        self.assertEqual(self.typed(v, "pressure off")[0], [])

    def test_typed_pressure_when_the_tiles_were_left_alone(self):
        v = self.started("--no-pressure")
        self.assertIn("the tiles were left alone", self.refused(v, "pressure on"))
        self.assertIn("the tiles were left alone", self.refused(v, "pressure 100"))
        self.assertEqual(self.typed(v, "pressure off")[1],
                         ["the sound: KEYS, match 1, pressure not told"])
        self.down(0, 7)
        self.assertEqual(self.depth(0, 7, 255), [])
        v = self.started("--no-pressure", "--page")     # the page has every tile say its depths
        self.assertEqual(self.typed(v, "pressure on")[1], [self.SOUND])

    def test_typed_panic_and_show(self):
        v = self.started("--volume", "2", "--press-from", "100", "--patch", "9")
        self.down(0, 7)
        self.assertEqual(self.typed(v, "panic"), (["alloff"], []))
        self.assertEqual(self.depth(0, 7, 255) + self.up(0, 7), [])
        self.assertEqual(self.down(0, 7), ["on 7 66.0000 90", "press 7 1"])
        self.assertEqual(self.typed(v, "show"),
                         ([], [self.AS_THE_HUB, "the sound: BELL, match 1, volume 2, pressure "
                               "from depth 100"]))
        v = self.started(layout=None)
        self.assertEqual(self.typed(v, "show"),
                         ([], ["nothing plays: the hub has not said its settings yet", self.SOUND]))
        self.assertEqual(self.typed(v, "equal 13"),
                         ([], ["nothing plays: the hub has not said its settings yet"]))
        self.model.take_settings(get(), "harmonic 4 7")
        self.assertEqual(self.lines(), ["alloff", "tuning equal 13 1200", "base 48"])

    def test_the_desk(self):
        v = self.started()

        def lines():
            yield from ("match 0.5", "nonsense", "match 7", "quit", "match 0.25")

        typed = lines()
        play.desk(typed, v, play.Out(self.out, False))
        self.assertEqual(self.lines(), ["match 0.5"])
        self.assertEqual(self.heard(), ["the sound: KEYS, match 0.5, pressure from each tile's "
                                        "`hi`", "error: nonsense: not a word here (`help` lists "
                                        "them)", "error: match: 0 to 1"])
        self.assertEqual(list(typed), [])               # and it has let go of what gave the lines

    def all_of(self, lines):
        """Every line of typed lines that are to end by themselves."""
        got = []
        reader = threading.Thread(target=lambda: got.extend(lines), daemon=True)
        reader.start()
        reader.join(10)
        self.assertFalse(reader.is_alive(), "the typed lines do not end")
        return got

    def test_lines_as_they_are_typed(self):
        r, w = os.pipe()
        self.addCleanup(os.close, r)
        os.write(w, b"one\n two words \n\nfo")
        got = play.typed_lines(lambda: False, r)
        self.assertEqual([next(got), next(got), next(got)], ["one", " two words ", ""])
        os.write(w, b"ur\nfive")
        self.assertEqual(next(got), "four")
        os.write(w, b"\nsi\xffx\n")                     # what is no text is not the end of it
        self.assertEqual([next(got), next(got)], ["five", "si\ufffdx"])
        os.write(w, b"seven")
        os.close(w)                                     # the end: half a line is no line
        self.assertEqual(self.all_of(got), [])
        # nothing typed, and it is over
        r2, w2 = os.pipe()
        self.addCleanup(os.close, r2)
        self.addCleanup(os.close, w2)
        over = iter([False, False, True])
        start = time.monotonic()
        self.assertEqual(self.all_of(play.typed_lines(lambda: next(over), r2)), [])
        self.assertLess(time.monotonic() - start, 5)
        # in the background the terminal is somebody else's: nothing is read from it
        os.write(w2, b"quit\n")
        with mock.patch("os.isatty", return_value=True), \
                mock.patch("os.tcgetpgrp", return_value=os.getpgrp() + 1):
            self.assertEqual(self.all_of(play.typed_lines(lambda: False, r2)), [])
        with mock.patch("os.isatty", return_value=True), \
                mock.patch("os.tcgetpgrp", return_value=os.getpgrp()):
            got = play.typed_lines(lambda: False, r2)
            self.assertEqual(next(got), "quit")
            got.close()
        # no standard input at all
        closed = os.open(os.devnull, os.O_RDONLY)
        os.close(closed)
        self.assertEqual(list(play.typed_lines(lambda: False, closed)), [])


FIFTHS = b"! fifths.scl\n!\nFifths and octaves\n 2\n!\n 3/2\n 2/1\n"

# A program that takes the sound: all of it into a file, when a second
# file is there (or at once, if none is named). It says the rate it was
# given. It takes a page and rests, as one that plays the sound would, but
# some twenty times as fast as the sound is: the tests are not to take long.
TAKER = """\
import os, sys, time
open(sys.argv[2] + ".rate", "w").write(sys.argv[1])
while len(sys.argv) > 3 and not os.path.exists(sys.argv[3]):
    time.sleep(0.005)
with open(sys.argv[2], "wb", buffering=0) as f:
    while True:
        piece = os.read(0, 4096)
        if not piece:
            break
        f.write(piece)
        time.sleep(0.001)
"""


def left_of(raw):
    return struct.unpack("<%dh" % (len(raw) // 2), raw)[0::2]


def take(path):
    """A WAV file: its rate and its left channel."""
    with wave.open(path, "rb") as f:
        assert (f.getnchannels(), f.getsampwidth()) == (2, 2)
        return f.getframerate(), left_of(f.readframes(f.getnframes()))


def pitch(x, rate, seconds=0.25):
    """The pitch in Hz of the tone a stretch of sound begins with, from the
    times it goes up through zero."""
    start = next(i for i, v in enumerate(x) if abs(v) > 300)
    span = x[start:start + int(rate * seconds)]
    assert len(span) == int(rate * seconds), "the tone is shorter than %s s" % seconds
    up = [i for i, (a, b) in enumerate(zip(span, span[1:])) if a < 0 <= b]
    return (len(up) - 1) * rate / (up[-1] - up[0])


def until(what, seconds=20.0):
    """Wait until something is so, as long as a slow computer may take."""
    end = time.monotonic() + seconds
    while not what():
        if time.monotonic() > end:
            raise AssertionError("waited %s s for it" % seconds)
        time.sleep(0.005)


@unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
class SynthTest(unittest.TestCase):
    """The player with the real synth, and with small programs that take
    its sound. Time is the computer's here."""

    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.out = io.StringIO()

    def path(self, name, data=None):
        path = os.path.join(self.dir.name, name)
        if data is not None:
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "wb") as f:
                f.write(data)
        return path

    def taker(self, *more):
        """--player's value for a program that takes the sound into a file."""
        words = [sys.executable, self.path("taker.py", TAKER.encode()), "{rate}",
                 self.path("taken.raw")] + list(more)
        return " ".join(shlex.quote(word) for word in words)

    def sound(self, *args):
        self.opt = play.parse(list(args))
        box = play.Sound(self.opt, play.Out(self.out, False))
        self.addCleanup(box.close, True)
        return box

    def heard(self):
        return self.out.getvalue().splitlines()

    # -- scale files

    def test_a_scale_file(self):
        s = play.read_scale(self.path("fifths.scl", FIFTHS), SYNTHSIM)
        self.assertEqual((s.c, s.n, s.period), ([701.955, 1200.0], 2, 1200.0))
        self.assertEqual(s.said, "fifths.scl (Fifths and octaves, 2 notes to 1200 cents)")
        self.assertEqual(s.line, "tuning scale " + self.path("fifths.scl"))
        # ratios, cents, a whole number, a note below the first; a name with spaces in it
        odd = self.path("my scales/odd 1.scl",
                        b"! odd.scl\n!\nOdd ones\n 5\n!\n 5/4\n 100.5\n 3\n -50.0\n 2/1\n")
        s = play.read_scale(odd, SYNTHSIM)
        self.assertEqual(s.c, [386.314, 100.5, 1901.955, -50.0, 1200.0])
        self.assertEqual(s.said, "odd 1.scl (Odd ones, 5 notes to 1200 cents)")
        # more notes than two figures count
        many = b"! many.scl\n!\n\n 130\n!\n" + b"".join(b" %.5f\n" % ((i + 1) * 1200 / 130)
                                                       for i in range(130))
        s = play.read_scale(self.path("many.scl", many), SYNTHSIM)
        self.assertEqual(s.n, 130)
        for i in (0, 8, 9, 98, 99, 129):
            self.assertAlmostEqual(s.c[i], (i + 1) * 1200 / 130, delta=0.001)
        self.assertEqual(s.said, "many.scl (130 notes to 1200 cents)")

    def test_a_scale_file_by_a_name_from_here(self):
        path = self.path("fifths.scl", FIFTHS)
        was = os.getcwd()
        self.addCleanup(os.chdir, was)
        os.chdir(self.dir.name)
        self.assertEqual(play.read_scale("fifths.scl", SYNTHSIM).line,
                         "tuning scale " + os.path.realpath(path))
        with mock.patch.dict(os.environ, {"HOME": os.path.realpath(self.dir.name)}):
            self.assertEqual(play.read_scale("~/fifths.scl", SYNTHSIM).line,
                             "tuning scale " + os.path.realpath(path))

    def test_scale_files_that_are_not_read(self):
        for name, data, why in (
                ("none.scl", None, "none.scl: No such file or directory"),
                ("bad.scl", b"not a scale\n", "bad.scl: line 2 of it: the line that says how "
                 "many notes there are is missing, or is no number"),
                ("a#b.scl", FIFTHS, "a#b.scl: the synth takes no file whose name has # or a "
                 "new line in it, ends in a space or is this long"),
                ("a\nb.scl", FIFTHS, "a\nb.scl: the synth takes no file whose name has # or a "
                 "new line in it, ends in a space or is this long"),
                ("ends.scl ", FIFTHS, "ends.scl : the synth takes no file whose name has # or a "
                 "new line in it, ends in a space or is this long")):
            with self.assertRaises(play.Failure) as failed:
                play.read_scale(self.path(name, data), SYNTHSIM)
            self.assertEqual(str(failed.exception), self.dir.name + "/" + why)
        long = self.path("x" * 200 + "/" + "y" * 200 + ".scl", FIFTHS)
        play.read_scale(long, SYNTHSIM)
        with mock.patch.object(play, "NAME_MAX", len(long) - 1):
            with self.assertRaises(play.Failure):
                play.read_scale(long, SYNTHSIM)
        with self.assertRaises(play.Failure) as failed:
            play.read_scale(self.path("fifths.scl", FIFTHS), self.path("no synth"))
        self.assertEqual(str(failed.exception),
                         self.path("no synth") + " is not there: `make play` builds it")

    def test_a_synth_that_answers_otherwise(self):
        # another build of it, say: what it prints of a scale is not taken on trust
        scale = self.path("fifths.scl", FIFTHS)

        def synth(name, script):
            path = self.path(name, b"#!/bin/sh\n" + script.encode())
            os.chmod(path, 0o755)
            return path

        def says(text):
            return "cat <<'END'\n%sEND\n" % text
        rows = "   1     700.000\n   2    1200.000\n"
        s = play.read_scale(scale, synth("good", says("Two\n2 notes to a period of 1200.000 "
                                                      "cents\n" + rows)))
        self.assertEqual((s.c, s.said),
                         ([700.0, 1200.0], "fifths.scl (Two, 2 notes to 1200 cents)"))
        for i, text in enumerate(("Two\n3 notes to a period of 1200.000 cents\n" + rows,
                                  "Two\n" + rows, "Two\n", "",
                                  "Two\n0 notes to a period of 0.000 cents\n",
                                  "Two\n2 notes to a period of 1200.000 cents\n",
                                  "Two\n2 notes to a period of 1200.000 cents\n   1  700.000\n")):
            with self.assertRaises(play.Failure) as failed:
                play.read_scale(scale, synth("odd%d" % i, says(text)))
            self.assertEqual(str(failed.exception), scale + ": not read as a scale", text)
        for script, why in (("exit 4\n", self.path("silent") + ": exit code 4"),
                            ("echo 'synthsim: no\nmore' >&2\nexit 1\n", "no"),
                            (says("Two\n2 notes to a period of 1200.000 cents\n" + rows)
                             + "echo 'synthsim: after all not' >&2\nexit 1\n", "after all not")):
            with self.assertRaises(play.Failure) as failed:
                play.read_scale(scale, synth("silent", script))
            self.assertEqual(str(failed.exception), why)

    def test_what_the_options_choose(self):
        scale = self.path("fifths.scl", FIFTHS)
        own = play.chosen(play.parse(["--scale", scale, "--steps", "1", "-2", "--base", "60.5"]))
        self.assertEqual((own["tuning"].c, own["layout"], own["steps"], own["base"]),
                         ([701.955, 1200.0], None, (1, -2), 60.5))
        own = play.chosen(play.parse(["--equal", "13", "--period", "1902", "--layout", "wicki"]))
        self.assertEqual((own["tuning"].same, own["layout"], own["steps"], own["base"]),
                         (("equal", 13, 1902.0), "wicki", None, None))
        self.assertEqual(play.chosen(play.parse([])), dict.fromkeys(own))
        for args in (["--equal", "0"], ["--scale", self.path("none.scl")], ["--match", "1.5"],
                     ["--steps", "0", str(1 << 53)], ["--base", "501"], ["--press-from", "255"],
                     ["--press-from", "-1"], ["--equal", "12", "--period", "0"],
                     ["--volume", "nan"], ["--match", "nan"], ["--base", "nan"],
                     ["--equal", "12", "--period", "inf"], ["--equal", "0", "--period", "1200"]):
            with self.assertRaises(play.Failure, msg=args):
                play.chosen(play.parse(args))
        for args in (["--period", "1200"], ["--equal", "12", "--scale", scale],
                     ["--layout", "wicki", "--steps", "1", "2"], ["--layout", "sideways"],
                     ["--no-sound", "--player", "cat"], ["--no-pressure", "--press-from", "3"],
                     ["--rate", "7999"], ["--rate", "192001"], ["--equal", "12.5"],
                     ["--period", "0"], ["--no-sound", "--player", ""],
                     ["--no-pressure", "--press-from", "0"]):
            with self.assertRaises(SystemExit, msg=args), mock.patch("sys.stderr", io.StringIO()):
                play.parse(args)
        self.assertEqual([play.parse(args).rate for args in ([], ["--rate", "8000"],
                                                             ["--rate", "192000"])],
                         [48000, 8000, 192000])
        # the tiles are left alone when nothing here wants their keys' depth
        self.assertEqual([play.parse(args).keep_posmode for args in (
            [], ["--no-pressure"], ["--page"], ["--no-pressure", "--page"])],
            [False, True, False, False])

    # -- the synth and who takes its sound

    def test_the_synths_patches(self):
        box = self.sound("--no-sound")
        self.assertEqual(box.patches, PATCHES)          # and FakeSound's are the real ones
        self.assertIsNone(box.takes)
        bank = self.path("voices.syx", synth_rig.BANK)
        box = self.sound("--no-sound", "--bank", bank, "--wav", self.path("take.wav"))
        self.assertEqual(box.patches, [name.strip() for name in synth_rig.NAMES])
        v = play.Voice(box, play.Out(self.out, False), self.opt, play.chosen(self.opt))
        self.assertEqual(v.patch, 0)
        v.typed("patch spaced")
        self.assertEqual(v.patch, synth_rig.NAMES.index("  SPACED"))
        box.say("on 1 60 100")
        time.sleep(0.3)
        self.assertRegex(box.close(), r"^played \d+\.\d\d s, peak 0\.\d\d\d, in .*take\.wav$")
        self.assertEqual(self.heard(), ["the sound: SPACED, match 1, pressure from each tile's "
                                        "`hi`"])
        rate, x = take(self.path("take.wav"))
        self.assertGreater(max(x), 1000)

    def test_a_take(self):
        wav = self.path("take.wav")
        box = self.sound("--no-sound", "--wav", wav, "--rate", "32000")
        self.assertTrue(box.alive())
        self.assertIsNone(box.trouble())
        for line in ("patch 3", "volume 0.5", "match 1", "on 1 69 100"):
            self.assertTrue(box.say(line))
        time.sleep(0.4)
        said = box.close()
        self.assertRegex(said, r"^played \d+\.\d\d s, peak 0\.\d\d\d, in %s$" % re.escape(wav))
        self.assertGreater(float(said.split()[1]), 0.6)     # and the time to die away in
        self.assertEqual(self.heard(), [])
        rate, x = take(wav)
        self.assertEqual(rate, 32000)
        self.assertAlmostEqual(pitch(x, rate), 440.0, delta=0.2)
        self.assertEqual(x[-1], 0)

    def test_a_line_the_synth_refuses_is_said(self):
        box = self.sound("--no-sound")
        box.say("patch 99")
        box.say("on 1 60 100")
        box.close()
        self.assertEqual(self.heard(), ["the synth: line 1: patch: no such patch (synthsim -l "
                                        "lists them)"])

    def test_the_synth_takes_the_lines_of_a_tuning(self):
        odd = self.path("my scales/odd 1.scl", FIFTHS)
        box = self.sound("--no-sound", "--scale", odd, "--base", "60.5", "--match", "0.5")
        v = play.Voice(box, play.Out(self.out, False), self.opt, play.chosen(self.opt))
        v.settings(dict(SETTINGS), "harmonic 4 7")
        for text in ("equal 13 1901.955", "equal 300", "base -20.25", "volume 0.3", "panic",
                     "pressure 100", "patch bell"):
            v.typed(text)
        self.assertFalse(v.lost)
        box.close()
        self.assertEqual([text for text in self.heard() if text.startswith("the synth:")], [])

    def test_a_player_gets_the_sound(self):
        wav = self.path("take.wav")
        box = self.sound("--player", self.taker(), "--wav", wav, "--rate", "44100")
        self.assertEqual(box.takes[0], sys.executable)
        for line in ("patch 3", "on 1 57 100"):
            self.assertTrue(box.say(line))
        # the player keeps the time and no clock does: this one takes the sound many
        # times faster than it would be heard, and gets it so
        raw = self.path("taken.raw")
        until(lambda: os.path.exists(raw) and os.path.getsize(raw) > 0)
        start, size = time.monotonic(), os.path.getsize(raw)
        until(lambda: os.path.getsize(raw) >= size + 3 * 44100 * 4)
        self.assertLess(time.monotonic() - start, 1.5)
        self.assertTrue(box.alive())
        self.assertRegex(box.close(), r"^played \d+\.\d\d s, peak 0\.\d\d\d, in ")
        self.assertEqual(self.heard(), [])
        with open(self.path("taken.raw.rate")) as f:
            self.assertEqual(f.read(), "44100")
        with open(raw, "rb") as f:
            got = f.read()
        rate, x = take(wav)
        self.assertEqual(left_of(got), x)               # the file has what the player got
        self.assertAlmostEqual(pitch(x, rate), 220.0, delta=0.1)
        self.assertEqual((box.synth.returncode, box.player.returncode), (0, 0))

    def test_a_player_that_goes_away(self):
        box = self.sound("--player", "sh -c 'exit 2'")
        until(lambda: not box.alive())
        self.assertEqual(box.trouble(), "sh has ended (exit code 2): nobody takes the sound")
        self.assertFalse(box.say("on 1 60 100") and box.say("on 2 60 100"))
        self.assertRegex(box.close(), r"^played \d+\.\d\d s, peak 0\.\d\d\d$")
        self.assertEqual(self.heard(), [])
        self.assertEqual(box.synth.returncode, 3)

    def test_a_player_that_closes_its_input(self):
        hold = "import os, time\nos.close(0)\ntime.sleep(60)\n"
        box = self.sound("--player", "%s -c %s" % (shlex.quote(sys.executable), shlex.quote(hold)))
        until(lambda: not box.alive())
        self.assertEqual(box.trouble(), sys.executable + " has closed its input: nobody takes "
                         "the sound")
        with mock.patch.object(play, "ENDS_IN", 0.3):
            start = time.monotonic()
            box.close()
        self.assertLess(time.monotonic() - start, 5)
        self.assertEqual(box.player.returncode, -9)     # it was not left there
        # one that ends a moment after it: said as it is then
        late = "import os, sys, time\nos.close(0)\ntime.sleep(0.3)\nsys.exit(5)\n"
        box = self.sound("--player", "%s -c %s" % (shlex.quote(sys.executable), shlex.quote(late)))
        until(lambda: not box.alive())
        self.assertEqual(box.trouble(), sys.executable + " has ended (exit code 5): nobody takes "
                         "the sound")

    def test_the_synth_ends_by_itself(self):
        for args in (["--no-sound"], ["--player", self.taker()]):
            box = self.sound(*args)
            self.assertTrue(box.say("on 1 60 100"))
            box.synth.kill()
            until(lambda: not box.alive())
            self.assertEqual(box.trouble(), "the synth has ended (exit code -9)")
            self.assertFalse(box.say("off 1"))
            self.assertIsNone(box.close())
            self.assertEqual(self.heard(), [])
        # with nobody to take its sound, a 3 is a number like another
        fake = self.path("fake", b"#!/bin/sh\ncase $1 in -l) echo '0 ONE';; *) exit 3;; esac\n")
        os.chmod(fake, 0o755)
        box = self.sound("--no-sound", "--synth", fake)
        self.assertEqual(box.patches, ["ONE"])
        until(lambda: not box.alive())
        self.assertEqual(box.trouble(), "the synth has ended (exit code 3)")

    def test_a_synth_that_does_not_start_leaves_no_player(self):
        started = []
        real = subprocess.Popen

        def popen(argv, **how):
            if "-p" in argv:
                raise OSError(errno.EAGAIN, os.strerror(errno.EAGAIN))
            p = real(argv, **how)
            if "-l" not in argv:
                started.append(p)
            return p
        with mock.patch.object(subprocess, "Popen", popen), \
                self.assertRaises(play.Failure) as failed:
            self.sound("--player", self.taker())
        self.assertEqual(str(failed.exception),
                         "cannot start %s: %s" % (SYNTHSIM, os.strerror(errno.EAGAIN)))
        self.assertEqual([p.returncode for p in started], [-9])

    def test_ended_at_once(self):
        box = self.sound("--player", self.taker(self.path("never")), "--wav",
                         self.path("take.wav"))
        box.say("on 1 60 100")
        start = time.monotonic()
        self.assertIsNone(box.close(at_once=True))
        self.assertLess(time.monotonic() - start, 3)
        self.assertEqual((box.synth.returncode, box.player.returncode), (-9, -9))

    def test_a_player_that_does_not_read(self):
        """The synth stands still with it, and its lines with the synth: the
        player does not wait for them, and begins again when they go."""
        go = self.path("go")
        box = self.sound("--player", self.taker(go))
        v = play.Voice(box, play.Out(self.out, False), self.opt, play.chosen(self.opt))
        model = play.Model(v)
        model.take_settings(get(), "harmonic 4 7")
        model.take_tiles(TILES)

        def strike():
            for i in range(40000):
                model.stream("ev 0 7 on 30 66 90 at 0,0")
                model.stream("ev 0 7 off 30 66")
                if v.lost:
                    break
        striking = threading.Thread(target=strike, daemon=True)
        striking.start()
        striking.join(20.0)
        self.assertFalse(striking.is_alive(), "a line waits for the synth to take it")
        self.assertTrue(v.lost, "40000 notes and the synth took them all")
        self.assertTrue(box.alive())
        self.assertIsNone(box.trouble())
        self.assertEqual(self.heard()[1:], ["the synth does not take its lines (is its sound "
                                            "not taken?): what is played now is not heard"])
        open(go, "w").close()

        def again():
            model.take_tiles(TILES)
            return not v.lost
        until(again)
        self.assertEqual(self.heard()[2:], ["the synth takes its lines again: keys that are down "
                                            "are silent until they are struck again"])
        # a key struck now is heard: two seconds of it, and half a second of
        # those, from before the time it has to die away in at the end
        v.typed("patch sine")
        size = os.path.getsize(self.path("taken.raw"))
        model.stream("ev 0 7 on 30 66 90 at 0,0")
        self.assertFalse(v.lost)
        until(lambda: os.path.getsize(self.path("taken.raw")) >= size + 2 * 48000 * 4)
        self.assertRegex(box.close(), "^played ")
        with open(self.path("taken.raw"), "rb") as f:
            x = left_of(f.read())
        self.assertAlmostEqual(pitch(x[-74400:-50400], 48000), 369.994, delta=0.2)

    def test_what_cannot_be_started(self):
        for args, why in (
                (["--synth", self.path("no synth")],
                 self.path("no synth") + " is not there: `make play` builds it"),
                (["--player", "no-such-program-as-this"],
                 "cannot start no-such-program-as-this: No such file or directory"),
                (["--player", " "], "--player: a command that takes the sound on its standard "
                 "input"),
                (["--no-sound", "--wav", self.path("no/dir/take.wav")],
                 "cannot write %s: No such file or directory" % self.path("no/dir/take.wav")),
                (["--no-sound", "--bank", self.path("bad.syx", b"no voices")],
                 self.path("bad.syx") + ": there are no DX7 voices in it"),
                (["--no-sound", "--bank", self.path("none.syx")],
                 self.path("none.syx") + ": No such file or directory")):
            with self.assertRaises(play.Failure) as failed:
                self.sound(*args)
            self.assertEqual(str(failed.exception), why)

    def test_who_takes_the_sound(self):
        opt = play.parse(["--rate", "44100"])
        with mock.patch.object(play.shutil, "which", lambda name: "/bin/" + name):
            self.assertEqual(play.player(opt), ["pw-cat", "--playback", "--raw", "--rate", "44100",
                                                "--channels", "2", "--format", "s16", "--latency",
                                                "256", "-"])
        with mock.patch.object(play.shutil, "which",
                               lambda name: "/bin/aplay" if name == "aplay" else None):
            self.assertEqual(play.player(opt), ["aplay", "-q", "-t", "raw", "-f", "S16_LE", "-c",
                                                "2", "-r", "44100", "--buffer-size=1024", "-"])
        with mock.patch.object(play.shutil, "which", lambda name: None):
            with self.assertRaises(play.Failure) as failed:
                play.player(opt)
            self.assertIn("there is no pw-cat and no aplay", str(failed.exception))
            opt = play.parse(["--player", "my prog -r {rate} 'a b' x{rate}"])
            self.assertEqual(play.player(opt), ["my", "prog", "-r", "48000", "a b", "x48000"])


class Typist:
    """Lines for main() as if they were typed, each when the test says so."""

    def __init__(self):
        self.waiting = queue.Queue()
        self.ended = True               # nobody has asked for the lines yet

    def lines(self, over):
        self.ended = False
        return self.until(over)

    def until(self, over):
        try:
            while not over():
                try:
                    text, dealt_with = self.waiting.get(timeout=0.01)
                except queue.Empty:
                    continue
                try:
                    yield text
                finally:
                    dealt_with.set()
        finally:
            self.ended = True

    def type(self, text):
        """A line, and the time it takes until it has been dealt with."""
        dealt_with = threading.Event()
        self.waiting.put((text, dealt_with))
        if not dealt_with.wait(20.0):
            raise AssertionError("nobody takes what is typed: " + text)


OK = r"(?m)^ok\r?$"


@unittest.skipUnless(os.path.exists(rig.HUBSIM), "build/host/hubsim is not built")
class KeyboardTest(unittest.TestCase):
    """The player and a simulated keyboard, with a list for a synth. Time
    is the world's, as in test_monitor.py."""

    start = monitor_rig.KeyboardTest.start
    number = monitor_rig.KeyboardTest.number
    typed = monitor_rig.KeyboardTest.typed
    posmodes = monitor_rig.KeyboardTest.posmodes

    def session(self, *args):
        opt = play.parse(list(args))
        self.box = FakeSound(opt)
        self.out = io.StringIO()
        out = play.Out(self.out, False)
        self.voice = play.Voice(self.box, out, opt, play.chosen(opt))
        self.model = play.Model(self.voice)
        self.port = rig.FakePort(self.world)
        self.addCleanup(self.port.close)
        return play.Session(self.port, self.model, monitor.Feed(self.model), out, opt.keep_posmode)

    def lines(self, start=""):
        """What the synth has been told since the last look."""
        got, self.box.lines = self.box.lines, []
        return [line for line in got if line.startswith(start)]

    def console(self, *lines):
        for line in lines:
            self.assertRegex(self.world.console(line, 50), OK, line)

    def test_the_players_notes_are_the_hubs(self):
        """Every key of three tiles in six tunings. The hub is in MPE, with
        a bend of two semitones either way: the note and the bend it gives
        a key say the pitch to a fortieth of a cent, and the player's is
        held against it. A key is silent here exactly where it is there."""
        w = self.start()
        tunings = [
            [],                                                     # as the hub comes
            ["set mpe 15", "set pitchbend 2", "set divisions 31", "layout harmonic",
             "set tune -20"],
            # quarter tones: every other key is exactly between two notes, and two keys
            # of the first tile are at 127.5, which is no note
            ["set divisions 24", "set stepa 3", "set stepb 4", "set tune 0", "set base 120"],
            ["set divisions 13", "set period 1902", "layout janko", "set base 48"],
            ["set divisions 12", "set period 1200", "layout harmonic", "set base 110",
             "set tune 37"],
            # and at the other end: a key at -0.5, which is note 0 half a semitone down
            ["set divisions 24", "set stepa 3", "set stepb 4", "set tune 0", "set base -3"],
        ]
        played = {}
        for index, typed in enumerate(tunings):
            self.console(*typed)
            s = self.session("--no-pressure")
            s.begin()
            self.lines()
            wrong = []
            for tile in range(3):
                n = self.number(tile)
                for key in range(monitor.KEYS):
                    w.pipe("v %d %d 65535 10" % (tile, key))
                    s.listen(0.04, never)
                    on = self.model.state()["on"]
                    mine = self.lines()
                    w.pipe("v %d %d 0 10" % (tile, key))
                    s.listen(0.04, never)
                    off = self.lines()
                    if len(on) != 1 or (on[0]["tile"], on[0]["key"]) != (n, key):
                        wrong.append((tile, key, "the hub said", on))
                        continue
                    on, name = on[0], n * 40 + key
                    played[index, tile, key] = None
                    if on["note"] == -1:
                        if mine or off:
                            wrong.append((tile, key, "silent at the hub", mine, off))
                        continue
                    m = re.fullmatch(r"on %d (-?\d+\.\d{4}) (\d+)" % name, "\n".join(mine))
                    if not m or off != ["off %d" % name]:
                        wrong.append((tile, key, on, mine, off))
                        continue
                    note = played[index, tile, key] = float(m.group(1))
                    cents = on["note"] * 100 + (on.get("bend", 8192) - 8192) / 8192 * 200
                    if int(m.group(2)) != on["vel"] or math.floor(note + 0.5) != on["note"] \
                            or (abs(note * 100 - cents) > 0.02 if index else note != on["note"]):
                        wrong.append((tile, key, on, mine))
            s.end()
            self.port.close()
            self.assertEqual(wrong[:5], [], "%s: %d keys" % (typed, len(wrong)))
            self.assertEqual(len([at for at in played if at[0] == index]), 120)
        self.assertEqual((played[0, 0, 7], played[0, 1, 0], played[0, 2, 39]), (66.0, 52.0, 118.0))
        self.assertEqual((played[2, 0, 8], played[2, 0, 27], played[2, 0, 3]), (None, None, 126.0))
        self.assertEqual((played[5, 0, 15], played[5, 0, 0], played[5, 0, 1]), (-0.5, None, None))
        self.assertEqual(played[5, 0, 2], 1.0)
        halves = [note for note in played.values() if note is not None and note % 1 == 0.5]
        silent = [note for note in played.values() if note is None]
        self.assertGreater(len(halves), 60)
        self.assertGreater(len(silent), 100)

    def test_a_named_layout_is_the_hubs(self):
        """The steps the player works out for a layout's name in a tuning
        of its own are the ones the hub would."""
        w = self.start(tiles=1, cables=[], warm_up=500)
        for period in (1200, 1902, 700):
            self.console("set period %d" % period)
            for divisions in (1, 5, 7, 12, 13, 17, 19, 22, 24, 31, 41, 53, 72):
                self.console("set divisions %d" % divisions)
                tuning = play.Equal(divisions, period)
                for name in play.LAYOUTS:
                    self.console("layout " + name)
                    said = re.search(r"(?m)^\w+ (-?\d+) (-?\d+)\r?$", w.console("layout", 50))
                    self.assertEqual(play.layout_steps(tuning, name),
                                     (int(said.group(1)), int(said.group(2))),
                                     (period, divisions, name))

    def pressed(self, s, tile, key, position):
        """The key goes so far down (of 65535): the depth the hub says, and
        the last pressure the synth is told."""
        n = self.number(tile)
        self.world.pipe("v %d %d %d 20" % (tile, key, position))
        s.listen(0.3, never)
        depth = {(t, k): d for t, k, d in self.model.state()["depth"]}[n, key]
        told = self.lines("press %d " % (n * 40 + key))
        return depth, told[-1].split()[2] if told else None

    def test_pressure_counts_from_each_tiles_hi(self):
        w = self.start()
        other = w.tiles().index(w.ids[1])
        self.console("tset %d hi 800" % other)
        s = self.session()
        s.begin()
        self.assertEqual(other, self.number(1))
        self.assertEqual(self.voice.hi, {n: 800 if n == other else 600 for n in range(3)})
        for tile, start in ((0, 153), (1, 204)):
            depth, told = self.pressed(s, tile, 7, 59000)
            self.assertTrue(215 < depth < 245, depth)
            self.assertEqual(told, play.number(round((depth - start) / (255 - start), 3)))
            self.assertEqual(self.pressed(s, tile, 7, 65535), (255, "1"))
            w.pipe("v %d 7 0 20" % tile)
            s.listen(0.3, never)
            self.assertEqual(self.lines("o"), ["off %d" % (self.number(tile) * 40 + 7)])
        # what is changed at the tile meanwhile is asked with the settings: every fifth time
        self.assertEqual(len(self.typed("tget all hi")), 1)
        self.console("tset %d hi 700" % other)
        for i in range(4):
            s.listen(1.0, never)
            s.round()
        self.assertEqual((self.voice.hi[other], len(self.typed("tget all hi"))), (800, 1))
        s.listen(1.0, never)
        s.round()
        self.assertEqual((self.voice.hi[other], len(self.typed("tget all hi"))), (700, 2))
        s.end()
        self.assertEqual(set(self.posmodes().values()), {0})    # and the tiles are as they were

    def test_a_tile_that_comes_later_is_asked_at_once(self):
        w = self.start(dark=(2,))
        s = self.session()
        s.begin()
        self.assertEqual(sorted(self.voice.hi), [0, 1])
        s.listen(1.0, never)
        s.round()
        self.assertEqual(len(self.typed("tget all hi")), 1)
        w.power(2, True)
        rounds = 1
        while len(self.model.numbers()) < 3:
            s.listen(1.0, never)
            s.round()
            rounds += 1
            self.assertLess(rounds, 5)
        self.assertEqual(sorted(self.voice.hi), [0, 1, 2])
        self.assertEqual(len(self.typed("tget all hi")), 2)
        s.end()

    def test_the_tiles_are_left_alone(self):
        w = self.start()
        s = self.session("--no-pressure")
        s.begin()
        for i in range(6):
            s.listen(1.0, never)
            s.round()
        w.pipe("v 0 7 65535 20")
        s.listen(0.3, never)
        self.assertEqual(self.lines("o") + self.lines("press"), ["on 7 66.0000 %d" % (
            self.model.state()["on"][0]["vel"])])
        s.end()
        self.assertEqual(self.typed("tset") + self.typed("tget all hi"), [])
        self.assertEqual(self.voice.hi, {})

    def test_a_tile_goes_with_a_key_held(self):
        w = self.start()
        s = self.session()
        s.begin()
        name = self.number(2) * 40 + 7
        w.pipe("v 2 7 65535 20")
        s.listen(0.3, never)
        self.assertEqual([line.split()[:2] for line in self.lines("o")], [["on", str(name)]])
        w.power(2, False)
        for i in range(8):
            s.listen(1.0, never)
            s.round()
        self.assertEqual(len(self.model.numbers()), 2)
        self.assertEqual(self.lines("o"), ["off %d" % name])
        self.assertEqual(self.voice.held, {})
        s.end()

    def struck(self, s, tile, key, held=0):
        """The simulator's tile's key goes down and up: the hub's line of
        it, and what the synth was told of it. `held`: the keys that are
        down besides."""
        w = self.world
        w.pipe("v %d %d 65535 10" % (tile, key))
        s.listen(0.04, never)
        on = [e for e in self.model.state()["on"] if e["key"] == key]
        self.assertEqual((len(on), len(self.model.state()["on"])), (1, held + 1))
        w.pipe("v %d %d 0 10" % (tile, key))
        s.listen(0.04, never)
        return on[0], self.lines("o")

    def test_a_tile_that_joins_moves_the_others(self):
        """The hub counts places from the lowest there is, so a tile that
        joins in the south or the west moves every other tile, and every
        key's note with it. The player asks for the places once a second,
        and a key struck before that is the hub's note all the same: its
        line says where its tile is. So is a key of the new tile, which the
        player has not heard of yet."""
        w = self.start(cables=[(0, "E", 1, "W"), (2, "N", 0, "S")], dark=(2,))
        s = self.session("--no-pressure")
        s.begin()

        def places():                   # as the player has them
            return {t["id"]: (t["u"], t["v"]) for t in self.model.state()["tiles"]
                    if t["placed"]}
        first, second, third = w.ids
        self.assertEqual(places(), {first: (0, 0), second: (1, 0)})
        was = {}
        for tile in (0, 1):
            on, told = self.struck(s, tile, 3)
            name = on["tile"] * 40 + 3
            self.assertEqual(told, ["on %d %d.0000 %d" % (name, on["note"], on["vel"]),
                                    "off %d" % name])
            was[tile] = on
        self.assertEqual((was[0]["at"], was[1]["at"], was[0]["note"]), ([0, 0], [1, 0], 69))
        # a key that is down as the tile comes keeps the note it began with
        w.pipe("v 1 9 65535 10")
        s.listen(0.04, never)
        held = self.model.state()["on"][0]
        self.assertEqual(self.lines("o"), ["on %d %d.0000 %d" % (held["tile"] * 40 + 9,
                                                              held["note"], held["vel"])])
        w.power(2, True)
        for i in range(40):             # the hub has it, and the player has not asked
            s.listen(0.1, never)
            hubs = re.findall(r"(?m)^\d+ ([0-9a-f]{8}) at (\d+),(\d+) ", w.console("tiles"))
            if len(hubs) == 3:
                break
        self.assertEqual(hubs, [(first, "0", "1"), (second, "1", "1"), (third, "0", "0")])
        self.assertEqual(places(), {first: (0, 0), second: (1, 0)})
        self.assertEqual(self.typed("tiles"), ["tiles"])
        now = {}
        for tile in (0, 1, 2):
            on, told = self.struck(s, tile, 3, held=1)
            name = on["tile"] * 40 + 3
            self.assertEqual(told, ["on %d %d.0000 %d" % (name, on["note"], on["vel"]),
                                    "off %d" % name], tile)
            now[tile] = on
        self.assertEqual([now[tile]["at"] for tile in (0, 1, 2)], [[0, 1], [1, 1], [0, 0]])
        # the new tile is where the first was, and has its notes; the others are a tile up
        up = now[0]["note"] - was[0]["note"]
        self.assertEqual((now[2]["note"], now[1]["note"] - was[1]["note"]), (was[0]["note"], up))
        self.assertNotEqual(up, 0)
        # asked, the player has them where the hub does, and nothing is told for that
        for i in range(2):
            s.listen(1.0, never)
            s.round()
        self.assertEqual(places(), {first: (0, 1), second: (1, 1), third: (0, 0)})
        self.assertEqual(self.lines("o"), [])
        w.pipe("v 1 9 0 10")
        s.listen(0.04, never)
        self.assertEqual(self.lines("o"), ["off %d" % (held["tile"] * 40 + 9)])
        s.end()

    # -- the program as it is started: main()

    def too_long(self):
        """No test waits for ever for a main() that does not end when it is told to."""
        raise AssertionError("main() goes on half a minute after it was to end")

    def run_main(self, ms, *args, stop=None, sound=None, port=rig.FakePort, find_hub=None):
        """main() for so long: its exit code and what it printed. `self.box`
        is its synth, and `self.typist` types."""
        w = self.world
        out = io.StringIO()
        end = w.ms + ms
        self.box = None

        def box(opt, out):
            self.box = FakeSound(opt, out)
            return self.box

        w.after(ms + 30000, self.too_long)
        argv = list(args) + ([] if find_hub else ["--port", "fake"])
        code = play.main(argv, open_port=lambda name: port(w), find_hub=find_hub, stream=out,
                         stop=stop or (lambda: w.ms >= end), sound=sound or box,
                         typed=self.typist.lines)
        for port in w.ports:
            self.assertFalse(port.is_open, "the player left a port open")
        self.assertTrue(self.typist.ended, "the typed lines were not ended")
        return code, out.getvalue().splitlines()

    def setUp(self):
        self.typist = Typist()

    HEAD = ["the sound: KEYS, into nobody",
            "`help` and Enter lists what can be typed here; Ctrl-C ends",
            VoiceTest.AS_THE_HUB]

    def test_the_program(self):
        w = self.start()
        self.console("tset %d posmode 1" % w.tiles().index(w.ids[1]))
        before = self.posmodes()
        self.assertEqual(sorted(before.values()), [0, 0, 1])
        w.after(1500, lambda: w.pipe("v 0 7 65535 30"))
        w.after(2500, lambda: w.pipe("v 0 7 0 30"))
        code, said = self.run_main(4000)
        self.assertEqual(code, 0, said)
        self.assertEqual(said[:3], self.HEAD)
        self.assertRegex(said[3], "^piano hub, firmware ")
        self.assertEqual(said[4:], ["played 1.00 s, peak 0.500", "stopped"])
        lines = self.box.lines
        self.assertEqual(lines[:5], ["patch 5", "match 1", "alloff", "tuning equal 12 1200",
                                     "base 48"])
        self.assertRegex(lines[5], r"^on 7 66\.0000 \d+$")
        self.assertEqual(lines[-1], "off 7")
        pressed = [float(line.split()[2]) for line in lines[6:-1]]
        self.assertEqual([line.split()[:2] for line in lines[6:-1]],
                         [["press", "7"]] * len(pressed))
        top = pressed.index(1.0)
        self.assertEqual(pressed[:top + 1], sorted(pressed[:top + 1]))      # down
        self.assertEqual(pressed[top:], sorted(pressed[top:], reverse=True))    # and up again
        self.assertEqual(pressed[-1], 0.0)
        self.assertEqual(self.box.closed, "in order")
        # and the keyboard is as it was found
        self.assertEqual(self.posmodes(), before)
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"])
        self.assertEqual(self.typed("events o"), ["events on", "events off"])
        self.assertEqual(self.typed("tget all hi"), ["tget all hi"])    # asked where notes begin

    def test_the_program_leaves_the_tiles_alone(self):
        w = self.start()
        w.after(1500, lambda: w.pipe("v 0 7 65535 30"))
        w.after(2500, lambda: w.pipe("v 0 7 0 30"))
        code, said = self.run_main(4000, "--no-pressure", "--patch", "pipes", "--equal", "19",
                                   "--base", "50.5")
        self.assertEqual(code, 0, said)
        self.assertEqual(said[0], "the sound: PIPES, into nobody")
        self.assertEqual(said[2], "plays 19 equal steps to 1200 cents, harmonic 6 11, from note "
                         "50.5 (the tuning, the base chosen here)")
        lines = self.box.lines
        self.assertEqual(lines[:5], ["patch 7", "match 1", "alloff", "tuning equal 19 1200",
                                     "base 50.5"])
        self.assertRegex(lines[5], r"^on 7 68\.1842 \d+$")      # 28 steps of 1200 / 19 cents
        self.assertEqual(lines[6:], ["off 7"])
        self.assertEqual(self.typed("tset") + self.typed("tget"), [])
        self.assertEqual(self.typed("events o"), ["events on", "events off"])

    def test_typed_while_it_plays(self):
        w = self.start()
        desk = []
        w.after(500, lambda: desk.extend(t.daemon for t in threading.enumerate()
                                         if t.name == "desk"))
        w.after(1000, lambda: self.typist.type("equal 13"))
        w.after(1500, lambda: w.pipe("v 0 7 65535 30"))
        w.after(2000, lambda: self.typist.type("patch bell"))
        w.after(2200, lambda: self.typist.type("layout sideways"))
        w.after(2500, lambda: self.typist.type("hub"))
        w.after(3000, lambda: self.typist.type("quit"))
        code, said = self.run_main(60000)
        self.assertEqual(code, 0, said)
        self.assertLess(w.ms, 20000)                    # `quit` ended it, and not the time
        self.assertEqual(desk, [True])                  # a terminal that hangs keeps nobody
        self.assertEqual(said[4:], [
            "plays 13 equal steps to 1200 cents, harmonic 4 8, from note 48 (the tuning chosen "
            "here)",
            "the sound: BELL, match 1, pressure from each tile's `hi`",
            "error: layout: harmonic, janko, wicki, fifths",
            VoiceTest.AS_THE_HUB,
            "played 1.00 s, peak 0.500", "stopped"])
        lines = [line for line in self.box.lines if not line.startswith("press")]
        self.assertRegex(lines.pop(8), r"^on 7 66\.4615 \d+$")      # 20 steps of 1200 / 13 cents
        self.assertEqual(lines, ["patch 5", "match 1", "alloff", "tuning equal 12 1200", "base 48",
                                 "alloff", "tuning equal 13 1200", "base 48", "patch 9",
                                 "alloff", "tuning equal 12 1200", "base 48"])
        self.assertEqual(set(self.posmodes().values()), {0})

    def test_the_sound_ends_by_itself(self):
        w = self.start()
        w.after(2000, lambda: setattr(self.box, "open", False))
        code, said = self.run_main(60000)
        self.assertEqual(code, 1, said)
        self.assertLess(w.ms, 20000)
        self.assertEqual(said[4:], ["error: the synth has ended (exit code 9)"])
        self.assertEqual(self.box.closed, "in order")
        self.assertEqual(set(self.posmodes().values()), {0})    # the keyboard is left in order
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"])

    def test_what_cannot_begin(self):
        w = self.start()
        for args, why, box in (
                (["--equal", "0"], "an equal tuning has 1 to 1200 steps to a period of 1 to "
                 "12000 cents", None),
                (["--match", "3"], "match: 0 to 1", None),
                (["--patch", "nothing"], "no patch nothing: there is " + ", ".join(PATCHES),
                 "at once")):
            code, said = self.run_main(1000, *args)
            self.assertEqual((code, said), (1, ["error: " + why]))
            self.assertEqual(self.box and self.box.closed, box)

        def no_sound(opt, out):
            raise play.Failure("there is no pw-cat and no aplay to take the sound")

        code, said = self.run_main(1000, sound=no_sound)
        self.assertEqual((code, said), (1, ["error: there is no pw-cat and no aplay to take the "
                                            "sound"]))
        self.assertEqual(w.ports, [])                   # and nobody went to the keyboard

    def test_the_page_as_well(self):
        w = self.start()
        w.after(1500, lambda: w.pipe("v 2 7 65535 30"))
        seen, streams = [], []
        out = monitor_rig.KeyboardTest.page_state

        def look():
            seen.append(out(self, self.said))
            port = int(re.search(r":(\d+)/", self.said.getvalue()).group(1))
            streams.append(socket.create_connection(("127.0.0.1", port), timeout=10))
            streams[0].sendall(b"GET /events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n")
            self.assertIn(b"text/event-stream", streams[0].recv(4096))

        self.said = io.StringIO()
        w.after(2000, look)
        w.after(33000, self.too_long)
        end = w.ms + 3000
        self.box = FakeSound()
        before = threading.enumerate()
        with warnings.catch_warnings(record=True) as warned:
            warnings.simplefilter("always")
            code = play.main(["--port", "fake", "--page", "--http-port", "0", "--no-pressure"],
                             open_port=lambda name: rig.FakePort(w), stream=self.said,
                             stop=lambda: w.ms >= end, sound=lambda opt, out: self.box,
                             typed=self.typist.lines)
            gc.collect()
        said = self.said.getvalue().splitlines()
        self.assertEqual(code, 0, said)
        self.assertRegex(said[0], r"^the page: http://127\.0\.0\.1:\d+/$")
        self.assertEqual(said[1:4], self.HEAD)
        (state,) = seen
        self.assertTrue(state["connected"])
        self.assertEqual([e["note"] for e in state["on"]], [101])
        self.assertEqual([d for t, k, d in state["depth"]], [255])  # the page has the depths,
        self.assertEqual([line for line in self.box.lines if line.startswith("press")], [])
        self.assertEqual(set(self.posmodes().values()), {0})        # and the synth has not
        # nothing of the page is left: a page that listened is told so, the server's
        # thread has ended and its port is nobody's
        (stream,) = streams
        self.addCleanup(stream.close)
        stream.settimeout(0.2)

        def ended():
            try:
                return not stream.recv(65536)
            except socket.timeout:
                return False

        until(ended, 5.0)
        until(lambda: not [t for t in threading.enumerate()
                           if t.name == "page" and t not in before], 5.0)
        with self.assertRaises(OSError):
            socket.create_connection(stream.getpeername(), timeout=2).close()
        self.assertEqual([str(w.message) for w in warned
                          if issubclass(w.category, ResourceWarning)], [])     # all was closed

    def test_the_pages_port_is_taken(self):
        w = self.start()
        other = monitor.serve(monitor.Feed(monitor.Model()), 0)
        self.addCleanup(other.server_close)
        self.addCleanup(other.shutdown)
        code, said = self.run_main(1000, "--page", "--http-port", str(other.server_address[1]))
        self.assertEqual(code, 1)
        self.assertRegex("\n".join(said), r"^error: cannot serve the page on port \d+ \(.*\)\. "
                         r"--http-port names another one\.$")
        self.assertEqual(self.box.closed, "at once")
        self.assertEqual(w.ports, [])

    def test_stopped_at_once(self):
        w = self.start()
        end = w.ms + 2000

        def stop():
            if w.ms >= end:
                self.box.open = False           # nothing is looked into any more, either
                raise KeyboardInterrupt         # Ctrl-C a second time
            return False

        code, said = self.run_main(0, stop=stop)
        self.assertEqual(code, 130, said)
        self.assertEqual(said[4:], ["stopped at once: `depth`, `events` and the tiles' `posmode` "
                                    "are as they were left"])
        self.assertEqual(self.box.closed, "at once")
        self.assertEqual(self.typed("depth o"), ["depth on"])

    def test_the_hub_goes_and_comes(self):
        w = self.start(fed=False)               # the tiles have their own power, and stay
        marks = {}
        w.after(2000, lambda: w.pipe("v 0 7 65535 30"))
        w.after(2400, lambda: marks.update(held=len(self.box.lines)))
        w.after(2500, lambda: w.pipe("p 0 h"))
        w.after(3000, lambda: w.pipe("v 0 7 0 30"))
        w.after(4900, lambda: marks.update(gone=len(self.box.lines)))
        w.after(5000, lambda: w.pipe("p 1 h"))
        w.after(8000, lambda: w.pipe("v 1 0 65535 30"))
        w.after(8500, lambda: w.pipe("v 1 0 0 30"))
        code, said = self.run_main(10000)
        self.assertEqual(code, 0, said)
        self.assertEqual(said[:3], self.HEAD)
        self.assertEqual(said[4], "lost the hub: the hub's serial port has gone (Input/output "
                         "error) (looking for it; Ctrl-C ends)")
        self.assertEqual(said[5:], [said[3], "played 1.00 s, peak 0.500", "stopped"])
        lines = [line for line in self.box.lines if not line.startswith("press")]
        notes = [line for line in self.box.lines[:marks["gone"]] if line.startswith("o")]
        self.assertRegex(notes[0], r"^on 7 66\.0000 \d+$")
        self.assertEqual(notes[1:], ["off 7"])          # the key was let go when the hub went
        self.assertEqual(self.box.lines[marks["held"]:marks["gone"]], ["off 7"])
        # back, the hub says what it said before: nothing is told the synth again
        name = w.tiles().index(w.ids[1]) * 40
        self.assertRegex(lines[7], r"^on %d 52\.0000 \d+$" % name)
        self.assertEqual(lines[:5] + lines[8:], ["patch 5", "match 1", "alloff",
                                                 "tuning equal 12 1200", "base 48",
                                                 "off %d" % name])
        self.assertEqual(set(self.posmodes().values()), {0})

    @unittest.skipUnless(os.path.exists(SYNTHSIM), "build/host/synthsim is not built")
    def test_a_key_into_a_file(self):
        """All of it but a hub and somebody's ears: a key of the simulated
        keyboard, the real synth, and the pitch that is in the WAV file."""
        w = self.start()
        with tempfile.TemporaryDirectory() as where:
            scale, wav = os.path.join(where, "fifths.scl"), os.path.join(where, "take.wav")
            with open(scale, "wb") as f:
                f.write(FIFTHS)
            w.after(1500, lambda: w.pipe("v 0 7 65535 30"))
            w.after(1800, lambda: time.sleep(0.5))      # the synth's time is the clock's
            w.after(1900, lambda: w.pipe("v 0 7 0 30"))
            code, said = self.run_main(2500, "--no-sound", "--wav", wav, "--patch", "sine",
                                       "--scale", scale, "--steps", "1", "0", "--base", "60",
                                       sound=play.Sound)
            self.assertEqual(code, 0, said)
            self.assertEqual(said[:3], [
                "the sound: SINE, which nobody takes (--no-sound) and " + wav,
                self.HEAD[1],
                "plays fifths.scl (Fifths and octaves, 2 notes to 1200 cents), custom 1 0, from "
                "note 60 (the tuning, the layout, the base chosen here)"])
            self.assertRegex(said[4], r"^played \d+\.\d\d s, peak 0\.\d\d\d, in %s$"
                             % re.escape(wav))
            self.assertEqual(said[5:], ["stopped"])     # and the synth took every line
            rate, x = take(wav)
        # key 7 is a step along the first axis: a fifth of 3/2 above middle C
        self.assertAlmostEqual(pitch(x, rate), 261.6256 * 1.5, delta=0.3)


if __name__ == "__main__":
    unittest.main()
