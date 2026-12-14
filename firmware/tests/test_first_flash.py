#!/usr/bin/env python3
"""Tests for tools/flash_tile.py --blank: a keyboard of tiles that have no
program yet (firmware/DESIGN.md, "A blank tile's first program").

    python3 tests/test_first_flash.py        (or: make test-tools)

The script runs here against tests/hubsim.c, as tools/update.py does in
test_update.py, whose `World` this borrows: the hub's own program with its
console, bridge and power switch, the tiles' own program, and the cables
between them. A tile's chip has its ROM bootloader there too, behind the
capacitor on BOOT0 (sim/sim.h, sim/romsim.c): a blank chip starts into
nothing, and comes back in its ROM once the hub has cut its power for a
moment. The ROM's UARTs are where the board has them: one on the W port, one
on the S port, and one that the N and E ports share, whose answer the
board's two gates pass to the port of the two that was spoken to last. The
ROM is no kinder than its manuals: a byte that is not its caller's it would
answer too, at a speed of its own, and it counts every such byte. In a run
where nothing fails that count stays at nought in every tile (`strays`).

The file is made here: a pretend bootloader (test_flash_tile.py's
`make_boot`) and a program as test_update.py makes them. The simulator runs
core/'s program whatever a slot holds, so every tile calls itself
FW_VERSION when it runs; which program a chip was given shows in its flash,
by the image's checksum (`Chip.crc`).

Skipped when build/host/hubsim is not built (`make test-tools` builds it).

What a real ROM does with a wrong first byte, how long a real capacitor
holds, and whether the hub's cut restarts every chip is not tested here:
none of it has been tried on a board.
"""

import collections
import contextlib
import io
import os
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))

import flash_tile  # noqa: E402
import mkimage  # noqa: E402
from test_flash_tile import make_boot  # noqa: E402
from test_update import FACTORY, HUBSIM, NEW, FakePort, World, make_image, stop  # noqa: E402

REAL_FILE = os.path.join(HERE, "..", "build", "tile", "tile_factory.bin")
TILE = 0                        # core/proto.h: KIND_TILE

# What the script types on the console, apart from what goes through the
# bridge to a ROM.
COMMANDS = ("version", "tiles", "grid", "hold", "power", "bridge", "call", "clone")

Chip = collections.namedtuple("Chip", "slot doing version crc boot0_roms rom_goes")


def rectangle(width, height, crossed=()):
    """The cables of a keyboard so wide and high, tile 0 bottom left and
    the rows counted upwards; `crossed`: the (tile, port) whose cable
    crosses its wires."""
    cables = []
    for y in range(height):
        for x in range(width):
            i = y * width + x
            if x < width - 1:
                cables.append((i, "E", i + 1, "W") + (("x",) if (i, "E") in crossed else ()))
            if y < height - 1:
                cables.append((i, "N", i + width, "S") + (("x",) if (i, "N") in crossed else ()))
    return cables


@unittest.skipUnless(os.path.exists(HUBSIM), "build/host/hubsim is not built")
class Case(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.world = None
        self.out = ""

    def start(self, tiles=1, cables=None, hub_cable=None, blank=None, fed=True):
        """A keyboard; `blank`: the tiles whose chips are as they came (all
        of them if not said). Three seconds pass before the script runs."""
        w = self.world = World(tiles, cables, fed, hub_cable=hub_cable)
        self.addCleanup(w.close)
        for tile in range(tiles) if blank is None else blank:
            w.pipe("z %d" % tile)
        w.run(3000)
        return w

    def file(self, version=int(FACTORY, 16), data=None):
        """A factory file, and what its program is (self.program)."""
        if data is None:
            data = mkimage.make_factory(make_boot(), make_image(TILE, version, 0))
        self.program = mkimage.parse_factory(data)
        path = os.path.join(self.dir.name, "tile_factory.bin")
        with open(path, "wb") as f:
            f.write(data)
        return path

    def run_script(self, path, *args):
        """main() against the world; the exit code. What it printed is in self.out."""
        w = self.world
        out = io.StringIO()
        with mock.patch.object(flash_tile, "now", w.now), \
                mock.patch.object(flash_tile, "sleep", w.sleep):
            code = flash_tile.main([path, "--port", "fake", "--blank"] + list(args),
                                   open_port=lambda name: FakePort(w), stream=out)
        self.out = out.getvalue()
        return code

    # -- what came of it

    def chip(self, tile):
        q = self.world.pipe("q %d" % tile).split()
        return Chip(q[0], q[2], q[4], q[5], int(q[12]), int(q[13]))

    def strays(self, tiles):
        """The bytes that reached the tiles' ROMs and were not their callers'."""
        return sum(int(self.world.pipe("q %d" % tile).split()[14]) for tile in range(tiles))

    def typed(self, *starts):
        """The console lines the script typed, those that begin so (or all)."""
        return [line for line in self.world.typed_lines
                if line.split(" ")[0] in COMMANDS and line.startswith(starts or COMMANDS)]

    def rounds(self):
        return sum(line.startswith("round ") for line in self.out.splitlines())

    def check_runs(self, tile, crc=None):
        """The tile runs the file's program (or the one with that checksum)."""
        chip = self.chip(tile)
        self.assertEqual((chip.slot, chip.doing), ("a", "run"), "tile %d: %r" % (tile, chip))
        self.assertEqual(chip.crc, crc or "%08x" % self.program.crc, "tile %d" % tile)

    def check_left_tidy(self, tiles):
        """The hub holds nobody back any more, bridges nothing, and sees
        so many tiles, each in its place."""
        w = self.world
        holds = self.typed("hold")
        self.assertEqual((holds[0], holds[-1], len(holds)), ("hold on", "hold off", 2), holds)
        self.assertEqual(w.console("hold").split(), ["hold", "off", "ok"])
        w.run(3000)
        listed = w.console("tiles", 50)
        self.assertEqual(len(w.tiles()), tiles, listed)
        self.assertNotIn("unplaced", listed)
        self.assertNotIn("no info", listed)
        self.assertNotIn("problem", w.console("grid", 50))

    def check_all(self, tiles, rounds=1, strays=0):
        """Every tile got the file's program, in so many rounds, and no
        ROM heard anything but its caller (strays=None: that is not asked)."""
        self.assertEqual(self.rounds(), rounds, self.out)
        if strays is not None:
            self.assertEqual(self.strays(tiles), strays, self.out)
        for tile in range(tiles):
            self.check_runs(tile)
        self.assertIn("%d tile%s got a program; the hub sees %d:"
                      % (tiles, "" if tiles == 1 else "s", tiles), self.out)
        self.assertNotIn("update.py", self.out)
        self.check_left_tidy(tiles)


class BlankTest(Case):
    """Keyboards in which every tile's chip is blank."""

    def test_one_tile(self):
        w = self.start()
        self.assertEqual(self.chip(0).doing, "dead")
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.assertIn("round 1: the tiles' power goes off and on", self.out)
        self.assertIn("the ROM bootloader answers", self.out)
        self.assertIn("tile %s, on the hub's cable, has its program: the file's" % w.ids[0],
                      self.out)
        self.check_all(1)
        self.assertEqual(self.chip(0), Chip("a", "run", FACTORY, "%08x" % self.program.crc, 1, 1))
        # nothing goes down the hub's cable before the ROM has had its 0x7F
        typed = self.typed()
        self.assertEqual(typed[:3], ["version", "hold on", "power cycle"])
        self.assertTrue(typed[3].startswith("bridge 115200 e "), typed)
        self.assertLess(typed.index("power cycle"), typed.index("call hub"))
        self.assertEqual(typed[-3:], ["hold off", "tiles", "grid"])

    def test_one_tile_by_each_port(self):
        """Whichever port the hub's cable is in, and whichever way round."""
        for cable in ("W", "N", "E", "S", "W 0 x", "N 0 x", "E 0 x", "S 0 x"):
            with self.subTest(cable=cable):
                w = self.start(hub_cable=cable)
                self.assertEqual(self.run_script(self.file()), 0, self.out)
                self.assertNotIn("one more round", self.out)
                self.check_all(1)
                self.assertEqual(self.out.count("has its program"), 1)
                self.assertEqual(self.chip(0).boot0_roms, 1)
                self.assertIn(" parent %s " % cable[0], w.console("tiles"))

    def test_a_row(self):
        w = self.start(3)
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        said = [line for line in self.out.splitlines() if "has its program" in line]
        self.assertEqual(said, [
            "tile %s, on the hub's cable, has its program: the file's" % w.ids[0],
            "tile %s has its program, from tile %s through its E port" % (w.ids[1], w.ids[0]),
            "tile %s has its program, from tile %s through its E port" % (w.ids[2], w.ids[1])])
        self.check_all(3)
        self.assertIn("    3 x 1\n", self.out)
        # a ROM is asked for once on every port but the one a tile was found by
        self.assertEqual(len(self.typed("power cycle")), 1)
        self.assertEqual(len(self.typed("bridge")), 2)
        asked = [line for line in self.typed("clone") if len(line.split()) == 3]
        self.assertEqual(len(asked), len(set(asked)))
        self.assertEqual(len(asked), 3 * 4 - 3)

    def test_a_row_from_its_east_end(self):
        """Every tile is entered by its E port, and answers there alone."""
        w = self.start(3, hub_cable="E 2")
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.assertIn("tile %s, on the hub's cable, has its program" % w.ids[2], self.out)
        self.assertIn("tile %s has its program, from tile %s through its W port"
                      % (w.ids[1], w.ids[2]), self.out)
        self.assertIn("tile %s has its program, from tile %s through its W port"
                      % (w.ids[0], w.ids[1]), self.out)
        self.check_all(3)

    def test_a_square(self):
        """From the bottom left tile's W port: N and E ports all the way."""
        self.start(4, rectangle(2, 2))
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.check_all(4)
        self.assertNotIn("W port", self.out)
        self.assertNotIn("S port", self.out)
        self.assertIn("    2 x 2\n      1  3\n      0  2\n", self.out)

    def test_a_square_from_its_top_right(self):
        """W and S ports all the way: every tile is entered by its E or its
        N port, the two that share a UART of the ROM."""
        w = self.start(4, rectangle(2, 2), hub_cable="N 3")
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.check_all(4)
        self.assertNotIn("E port", self.out)
        self.assertNotIn("N port", self.out)
        for tile in range(4):
            self.assertEqual(self.chip(tile).boot0_roms, 1, "tile %d" % tile)
        self.assertEqual(self.out.count("has its program"), 4)
        self.assertEqual(w.pipe("q 0").split()[2], "run")

    def test_two_rows_of_four(self):
        self.start(8, rectangle(4, 2), hub_cable="S 2")
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.check_all(8)
        self.assertIn("    4 x 2\n", self.out)

    def test_nobody_overhears(self):
        """The hub's tile is flashed through its E port. On its N port a
        cable that crosses its wires leads to a blank tile, which would hear
        every answer that came out there too: none does, and that tile's ROM
        is called for the first time when its turn comes."""
        for cable in ("E", "E 0 x"):
            with self.subTest(cable=cable):
                w = self.start(2, [(0, "N", 1, "S", "x")], hub_cable=cable)
                self.assertEqual(self.run_script(self.file()), 0, self.out)
                self.assertIn("tile %s has its program, from tile %s through its N port"
                              % (w.ids[1], w.ids[0]), self.out)
                self.check_all(2)
                self.assertEqual(self.chip(1).boot0_roms, 1)

    def test_from_every_side(self):
        """Two rows of three with the hub's cable in each of the ten ports
        around them, cables of both kinds among the seven between the
        tiles: one round every time, and no ROM hears but its caller."""
        between = [(i, port) for i, port, _, _ in rectangle(3, 2)]
        around = ("W 0", "S 0", "S 1", "S 2", "E 2", "E 5", "N 5", "N 4", "N 3", "W 3")
        mixes = (0x00, 0x7F, 0x35, 0x4A, 0x69)
        for k, cable in enumerate(around):
            mix = mixes[k % len(mixes)]
            crossed = [c for bit, c in enumerate(between) if mix >> bit & 1]
            with self.subTest(cable=cable, mix="%02x" % mix):
                self.start(6, rectangle(3, 2, crossed), hub_cable=cable + (" x" if k & 1 else ""))
                began = self.world.ms
                self.assertEqual(self.run_script(self.file()), 0, self.out)
                self.check_all(6)
                self.assertNotIn("one more round", self.out)
                for tile in range(6):
                    self.assertEqual(self.chip(tile).boot0_roms, 1, "tile %d" % tile)
                print("  first flash: six tiles, hub's cable %s, cables %02x: %d s"
                      % (cable, mix, (self.world.ms - began) // 1000), file=sys.stderr)

    def test_the_real_file(self):
        """build/tile/tile_factory.bin, if it is built: the real bootloader,
        which the simulator's chips take for one, and the real program."""
        if not os.path.exists(REAL_FILE):
            self.skipTest("build/tile/tile_factory.bin is not built")
        with open(REAL_FILE, "rb") as f:
            path = self.file(data=f.read())
        self.start(4, rectangle(2, 2))
        began = self.world.ms
        self.assertEqual(self.run_script(path), 0, self.out)
        self.check_all(4)
        self.assertEqual("%04x" % self.program.version, FACTORY)
        self.assertLess(self.world.ms - began, 60000)

    def test_a_longer_cut(self):
        self.start()
        self.assertEqual(self.run_script(self.file(), "--cut-ms", "400"), 0, self.out)
        self.assertEqual(self.typed("power"), ["power cycle 400"])
        self.check_all(1)


class MixedTest(Case):
    """Keyboards in which some tiles have a program already."""

    def test_nothing_is_blank(self):
        w = self.start(3, blank=())
        before = [self.chip(tile) for tile in range(3)]
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.assertEqual(self.rounds(), 1)
        self.assertIn("tile %s is on the hub's cable; firmware %s" % (w.ids[0], FACTORY), self.out)
        self.assertIn("0 tiles got a program; the hub sees 3:", self.out)
        self.assertNotIn("has its program", self.out)
        self.assertNotIn("the ROM bootloader answers", self.out)
        self.assertEqual([self.chip(tile) for tile in range(3)], before)
        self.check_left_tidy(3)

    def test_the_hubs_tile_has_a_program(self):
        """It gives its neighbours its own, not the file's."""
        w = self.start(3, blank=(1, 2))
        own = self.chip(0).crc
        self.assertEqual(self.run_script(self.file(NEW)), 0, self.out)
        self.assertEqual(self.rounds(), 1)
        self.assertIn("tile %s is on the hub's cable; firmware %s" % (w.ids[0], FACTORY), self.out)
        self.assertIn("2 tiles got a program; the hub sees 3:", self.out)
        self.assertNotEqual(own, "%08x" % self.program.crc)
        for tile in range(3):
            self.check_runs(tile, own)
        self.assertEqual(self.chip(0).boot0_roms, 0)
        self.assertIn("the tiles run version %s, the file is %04x: a tile that has a program "
                      "keeps it,\nand gives its neighbours that one." % (FACTORY, NEW), self.out)
        self.check_left_tidy(3)

    def test_a_tile_with_a_program_between_two_without(self):
        """The hub's tile gets the file; the far one what the middle one runs."""
        w = self.start(3, blank=(0, 2))
        middle = self.chip(1).crc
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.assertEqual(self.rounds(), 1)
        self.assertIn("tile %s has its program, from tile %s through its E port"
                      % (w.ids[2], w.ids[1]), self.out)
        self.assertIn("2 tiles got a program; the hub sees 3:", self.out)
        self.check_runs(0)
        self.check_runs(1, middle)
        self.check_runs(2, middle)
        self.assertEqual(self.chip(1).boot0_roms, 0)
        self.check_left_tidy(3)

    def test_a_bootloader_without_a_program(self):
        """The hub's tile was half flashed: its bootloader finds nothing to
        start and goes into the ROM by itself."""
        w = self.start(2, blank=(1,))
        w.pipe("f 0 -")
        boot = make_boot()
        for at in range(0, len(boot), 1024):
            w.pipe("f 0 %x %s" % (at, boot[at:at + 1024].hex()))
        w.power_cycle(0)
        w.run(3000)
        self.assertEqual(self.chip(0).doing, "rom")
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        # that ROM has heard the hub call for three seconds, and its tile's
        # power went all the same: it answers the bridge as a fresh one does
        self.assertGreater(self.strays(1), 0)
        self.check_all(2, strays=None)
        self.assertEqual(self.strays(2), self.strays(1))

    def test_check_changes_nothing(self):
        w = self.start(3, blank=(2,))
        before = [w.pipe("q %d" % tile) for tile in range(3)]
        self.assertEqual(self.run_script(self.file(), "--check"), 0, self.out)
        self.assertIn("tile %s at 0,0; firmware %s" % (w.ids[0], FACTORY), self.out)
        self.assertIn("the hub sees 2 tiles now", self.out)
        self.assertIn("--check: nothing was changed", self.out)
        self.assertEqual(self.typed(), ["version", "tiles"])
        self.assertEqual([w.pipe("q %d" % tile) for tile in range(3)], before)


class FailureTest(Case):
    """What goes wrong, and what the script leaves behind."""

    def check_stopped_tidy(self):
        self.assertEqual(self.typed("hold")[-1], "hold off")
        self.assertEqual(self.world.console("hold").split(), ["hold", "off", "ok"])

    def test_a_copy_that_fails(self):
        """The second tile's ROM falls silent after a few blocks, every time."""
        w = self.start(2)
        w.pipe("m 1 5")
        self.assertEqual(self.run_script(self.file()), 1, self.out)
        self.assertEqual(self.rounds(), 2)
        self.assertIn("tile %s's E port: the tile behind it was not programmed: the copy "
                      "failed at step `write` with error `silence`" % w.ids[0], self.out)
        self.assertIn("one more round: not everything went well", self.out)
        self.assertIn("1 tile got a program; the hub sees 1:", self.out)
        self.assertIn("error: not every tile has a program. Left out:\n"
                      "  the tile behind tile %s's E port: the copy failed" % w.ids[0], self.out)
        self.assertIn("What can help: running this again", self.out)
        self.check_runs(0)
        self.assertEqual(self.chip(1).doing, "rom")
        self.check_stopped_tidy()

    def test_a_copy_that_fails_once(self):
        """The next round's power cut gives the ROM another go."""
        w = self.start(3)
        w.pipe("m 1 5")
        w.when("power cycle", lambda: w.pipe("m 1 0"), nth=2)
        self.assertEqual(self.run_script(self.file()), 0, self.out)
        self.assertIn("one more round: not everything went well", self.out)
        self.assertNotIn("Left out", self.out)
        self.check_all(3, rounds=2)
        self.assertEqual(self.chip(1).boot0_roms, 2)

    def test_no_tile(self):
        w = self.start()
        w.power(0, False)
        self.assertEqual(self.run_script(self.file()), 1, self.out)
        self.assertIn("error: nothing answers on the hub's cable: no ROM bootloader", self.out)
        self.assertIn("`--cut-ms` makes the cut longer", self.out)
        self.assertEqual(self.rounds(), 1)
        self.check_stopped_tidy()

    def test_a_tile_the_cut_does_not_reach(self):
        """A blank tile with power of its own never gets into its ROM."""
        self.start(fed=False)
        self.assertEqual(self.run_script(self.file()), 1, self.out)
        self.assertIn("error: nothing answers on the hub's cable", self.out)
        self.assertEqual(self.chip(0).doing, "dead")
        self.check_stopped_tidy()

    def test_tiles_without_power(self):
        w = self.start(2)
        self.assertIn("ok", w.console("power off"))
        w.run(200)
        self.assertEqual(self.run_script(self.file()), 1, self.out)
        self.assertIn("error: the hub does not feed the tiles at the moment", self.out)
        self.assertIn("`power auto` switches the tiles on", self.out)
        self.assertEqual(self.typed("bridge", "call", "clone"), [])
        self.check_stopped_tidy()

    def test_a_plain_program(self):
        """--blank wants the bootloader in the file: a tile's neighbours are
        given what the tile holds."""
        w = self.start()
        path = os.path.join(self.dir.name, "plain.bin")
        with open(path, "wb") as f:
            f.write(make_boot())
        self.assertEqual(self.run_script(path), 1, self.out)
        self.assertEqual(self.out, (
            "error: %s is not a factory file: it has 2192 bytes, and a factory file has 258048.\n"
            "A plain program for the start of flash, with no bootloader in front of it, is\n"
            "flashed with --raw.\n" % path))
        self.assertEqual(w.typed_lines, [])
        # and with that said, it is none that --blank takes
        said = io.StringIO()
        with contextlib.redirect_stderr(said), contextlib.redirect_stdout(said), \
                self.assertRaises(SystemExit) as e:
            self.run_script(path, "--raw")
        self.assertEqual(e.exception.code, 2)
        self.assertEqual(w.typed_lines, [])

    def test_stopped_while_the_hubs_tile_is_written(self):
        """Ctrl-C. The tile is left in its ROM; the next run starts it afresh."""
        w = self.start(2)
        path = self.file()
        w.when("bridge", lambda: w.after(2800, stop), nth=2)
        self.assertEqual(self.run_script(path), 130, self.out)
        self.assertIn("erased 126 sectors", self.out)
        self.assertNotIn("wrote ", self.out)
        self.assertIn("That was the tile on the hub's cable, which has no complete program now.\n"
                      "Running this again starts it afresh.\nstopped\n", self.out)
        self.assertEqual(self.chip(0).doing, "rom")
        self.check_stopped_tidy()
        self.assertNotIn("bridge", w.console("version"))

        # with `hold off` the hub calls on its cable again, and the ROM there
        # hears it; the next run's power cut makes that ROM a fresh one
        w.typed_lines.clear()
        self.assertEqual(self.run_script(path), 0, self.out)
        self.check_all(2, strays=None)
        self.assertEqual(self.strays(2), self.strays(1))

    def test_stopped_while_a_tile_copies(self):
        """Ctrl-C. The copy goes on in the tile that makes it, and with
        `hold off` the new tile is heard when it starts."""
        w = self.start(2)
        w.when("clone %s e" % w.ids[0], lambda: w.when("clone", stop, nth=3))
        self.assertEqual(self.run_script(self.file()), 130, self.out)
        self.assertTrue(self.out.endswith("stopped\n"), self.out)
        self.check_stopped_tidy()
        self.assertEqual(self.chip(1).doing, "rom")
        w.run(15000)
        self.check_runs(0)
        self.check_runs(1)
        self.assertEqual(len(w.tiles()), 2)


class FakeHub:
    """A console that answers `tiles` with these lines."""

    def __init__(self, lines):
        self.lines = lines

    def ask(self, command, wait):
        assert command == "tiles"
        return self.lines


def known(number, at, parent="W"):
    return flash_tile.Known(number, "%08x" % number, at, parent, FACTORY)


class PiecesTest(unittest.TestCase):
    def order(self, tiles):
        """The ports next_port gives, one after the other, as "<tile><port>"."""
        tried = set()
        ports = []
        while True:
            pick = flash_tile.next_port(tiles, tried)
            if pick is None:
                return ports
            tried.add((pick[0].id, pick[1]))
            ports.append("%d%s" % (pick[0].number, pick[1]))

    def test_known_tiles(self):
        hub = FakeHub(["0 f804fd21 at 0,0 parent W hops 0 fw 0003",
                       "1 08090757 at 1,0 parent - hops 1 fw 0102 slow e",
                       "2 9e8d454f at 12,3 (no info yet)",
                       "3 82655eb2 unplaced parent S hops 2 fw 0003",
                       "4 e321aab8 unplaced (no info yet)",
                       "5 tiles"])
        self.assertEqual(flash_tile.known_tiles(hub), [
            flash_tile.Known(0, "f804fd21", (0, 0), "W", "0003"),
            flash_tile.Known(1, "08090757", (1, 0), "-", "0102"),
            flash_tile.Known(2, "9e8d454f", (12, 3), None, None),
            flash_tile.Known(3, "82655eb2", None, "S", "0003"),
            flash_tile.Known(4, "e321aab8", None, None, None)])
        self.assertEqual(flash_tile.known_tiles(FakeHub(["0 tiles"])), [])

    def test_one_tile(self):
        """Never the port its parent is behind."""
        self.assertEqual(self.order([known(0, (0, 0))]), ["0N", "0E", "0S"])
        self.assertEqual(self.order([known(0, (0, 0), "E")]), ["0W", "0N", "0S"])
        self.assertEqual(self.order([known(0, (0, 0), "-")]), ["0W", "0N", "0E", "0S"])

    def test_no_port_with_a_known_tile_behind(self):
        row = [known(0, (0, 0)), known(1, (1, 0))]
        self.assertEqual(self.order(row), ["0N", "0S", "1N", "1E", "1S"])

    def test_tiles_the_hub_has_not_placed(self):
        """Nor one that has not told the hub about itself."""
        tiles = [known(0, (0, 0)), known(1, None), known(2, (0, 1), None)]
        self.assertEqual(self.order(tiles), ["0E", "0S"])

    def test_in_the_order_of_the_table(self):
        """A tile's ports before the next tile's, from a fresh list every
        time: a tile that has joined is in the way of its neighbours' ports."""
        tiles = [known(0, (1, 1), "N"), known(1, (1, 0), "N")]
        self.assertEqual(self.order(tiles), ["0W", "0E", "1W", "1E", "1S"])
        tiles.append(known(2, (0, 1), "E"))
        self.assertEqual(self.order(tiles), ["0E", "1W", "1E", "1S", "2W", "2N", "2S"])

    def bad_arguments(self, *argv):
        said = io.StringIO()
        with contextlib.redirect_stderr(said), self.assertRaises(SystemExit) as e:
            flash_tile.parse(list(argv))
        self.assertEqual(e.exception.code, 2)
        return said.getvalue()

    def test_arguments(self):
        opt = flash_tile.parse(["--blank", "--cut-ms", "400"])
        self.assertEqual((opt.blank, opt.cut_ms), (True, 400))
        self.assertIsNone(flash_tile.parse(["--blank"]).cut_ms)
        self.assertIn("--blank and --rom are two ways", self.bad_arguments("--blank", "--rom"))
        self.assertIn("--cut-ms goes with --blank", self.bad_arguments("--cut-ms", "400"))
        self.assertIn("--cut-ms: 50 to 5000", self.bad_arguments("--blank", "--cut-ms", "20"))
        self.assertIn("--cut-ms: 50 to 5000", self.bad_arguments("--blank", "--cut-ms", "6000"))
        # a plain program is a file that somebody names
        self.assertIn("error: --raw goes with a file\n", self.bad_arguments("--raw"))
        self.assertIn("error: --raw goes with a file\n", self.bad_arguments("--raw", "--check"))
        self.assertIn("error: --blank needs a factory file, with the bootloader in it: --raw "
                      "does not go with it\n", self.bad_arguments("--raw", "--blank", "x.bin"))
        opt = flash_tile.parse(["x.bin", "--raw"])
        self.assertEqual((opt.image, opt.raw), ("x.bin", True))
        opt = flash_tile.parse(["x.bin"])
        self.assertEqual((opt.image, opt.raw), ("x.bin", False))
        opt = flash_tile.parse([])
        self.assertEqual((os.path.basename(opt.image), opt.raw), ("tile_factory.bin", False))


if __name__ == "__main__":
    unittest.main()
