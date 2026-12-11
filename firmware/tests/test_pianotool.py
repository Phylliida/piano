#!/usr/bin/env python3
"""Tests for pianotool (firmware/pianotool/), the PC tools in one file.

    python3 tests/test_pianotool.py          (or: make test-pianotool)

pianotool's flashing is a port of tools/flash_tile.py and tools/update.py,
and what makes it one is here: the scenarios that were written for the two
scripts (test_flash_tile.py, test_first_flash.py, test_update.py) run once
more, every one, with the program in the scripts' place. It has to type the
same on the hub's console, send a ROM the same bytes, wait as long, and say
the same to the person, to the letter: the scenarios compare all of it.

How the program gets into a Python test: started with `--served`, it has
no serial port, no clock and no terminal of its own. It asks for each on
its standard output, a line a request, and reads the answer on its standard
input (pianotool/src/served.rs has the words). `served` below takes the
place of a script's `main` and answers with what the test gave that `main`:
its port, which is the imitation hub or tests/hubsim.c, its clock, its
stream and its answers to questions.

The tests of a script's pieces (`plan`, `Rom`, `parse`, ...) call Python
and stay what they are; they run here too, and prove nothing about the
program.

One thing the program does that the scripts do not: it holds the images
it sends. `Inside` is for that.

The monitor's model (pianotool/src/model.rs) is tools/monitor.py's, and is
tried beside it: `Twin` is the script's model with the program's behind it
(`pianotool --served model`), every call goes to both, and after every call
the two have to have given the same and to hold the same state, as the text
a page would be sent. test_monitor.py's scenarios run on it, the simulated
keyboard's among them, and `TwinOdd` adds the lines no keyboard says.

The rest is the program as a person starts it, `pianotool update` and the
like, with a port, a clock and a Ctrl-C that are its own (pianotool/src/
posix.rs). The port is a pseudo-terminal there. `OwnPort` holds its other
end; in `RealUpdate` and `RealFlash` tests/hubsim.c does, at the pace of
this computer's clock, so those few scenarios take the seconds they say.

Skipped when the program is not built (`make pianotool` builds it).

What is not tested here is what the scripts' tests do not test either:
none of it has met a board. And a pseudo-terminal is no USB serial port:
it has no DTR line, so the one call that moves that line is tried nowhere,
and the search for the hub's port looks through a directory made up here.
"""

import contextlib
import inspect
import io
import json
import os
import random
import re
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import weakref
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))

import flash_tile  # noqa: E402
import monitor  # noqa: E402
import update  # noqa: E402
import test_first_flash  # noqa: E402
import test_flash_tile  # noqa: E402
import test_monitor  # noqa: E402
import test_update  # noqa: E402

# PIANOTOOL in the environment names another build of it.
PIANOTOOL = os.environ.get("PIANOTOOL") or os.path.join(
    HERE, "..", "build", "pianotool", "x86_64-unknown-linux-musl", "release", "pianotool")


def text_of(word):
    return bytes.fromhex(word).decode()


def served(tool, script_main):
    """What stands in for a script's `main`: the same arguments, the same
    return value, the program doing the work."""
    takes = inspect.signature(script_main)

    def main(*args, **kwargs):
        if not os.path.exists(PIANOTOOL):
            raise unittest.SkipTest("pianotool is not built (`make pianotool` builds it)")
        given = takes.bind(*args, **kwargs)
        given.apply_defaults()
        given = given.arguments
        argv = given["argv"]
        argv = list(sys.argv[1:] if argv is None else argv)
        if tool == "update":
            # a test makes this wait of the script's shorter
            argv = ["--confirm-by", repr(update.CONFIRM_BY)] + argv
        with tempfile.TemporaryFile() as errors:
            child = subprocess.Popen([PIANOTOOL, "--served", tool] + argv,
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=errors)
            try:
                return serve(child, given["open_port"] or flash_tile.open_port,
                             given.get("find_hub") or flash_tile.find_hub,
                             given["stream"], given.get("prompt", input))
            finally:
                child.kill()
                child.wait()
                child.stdin.close()
                child.stdout.close()
                errors.seek(0)
                said = errors.read().decode("utf-8", "replace")
                if said:
                    sys.stderr.write(said)

    main.script = script_main
    return main


def serve(child, open_port, find_hub, stream, prompt):
    port = None
    for line in child.stdout:
        word, _, rest = line.decode().rstrip("\n").partition(" ")
        if word == "exit":
            return int(rest)
        if word == "sysexit":
            raise SystemExit(int(rest))
        answer = "ok"
        try:
            if word == "open":
                port = open_port(text_of(rest))
            elif word == "w":
                port.write(bytes.fromhex(rest))
            elif word == "r":
                answer = "data " + bytes(port.read(float(rest))).hex()
            elif word == "d":
                port.set_dtr(rest == "1")
            elif word == "c":
                port.close()
            elif word == "find":
                answer = "data " + find_hub().encode().hex()
            elif word == "now":
                pass
            elif word == "sleep":
                flash_tile.sleep(float(rest))
            elif word == "out":
                out = stream or sys.stdout
                out.write(text_of(rest) + "\n")
                out.flush()
            elif word == "help":
                sys.stdout.write(text_of(rest))
            elif word == "prompt":
                typed = prompt(text_of(rest))       # a test's may give None
                answer = "data " + (typed or "").encode().hex()
            else:
                raise AssertionError("pianotool asked for %r" % line)
        except flash_tile.Failure as e:
            answer = "fail " + str(e).encode().hex()
        except OSError as e:
            answer = "oserr " + (e.strerror or str(e)).encode().hex()
        except KeyboardInterrupt:
            answer = "int"
        except EOFError:
            answer = "eof"
        child.stdin.write(("%s %r\n" % (answer, flash_tile.now())).encode())
        child.stdin.flush()
    raise AssertionError("pianotool ended without a word (exit code %s)" % child.wait())


class Served:
    """A test case of the scripts', with the program for the scripts."""

    def setUp(self):
        for module, tool in ((flash_tile, "flash"), (update, "update")):
            patch = mock.patch.object(module, "main", served(tool, module.main))
            patch.start()
            self.addCleanup(patch.stop)
        super().setUp()


def adopt(module, prefix):
    for name, case in list(vars(module).items()):
        if (isinstance(case, type) and issubclass(case, unittest.TestCase)
                and case.__module__ == module.__name__):
            globals()[prefix + name] = type(prefix + name, (Served, case), {})


FACTORY = test_update.FACTORY

adopt(test_flash_tile, "Flash")
adopt(test_first_flash, "First")
adopt(test_update, "Update")


class Inside(Served, test_update.Case):
    """An update with no --build: the images are the ones inside the
    program, which are firmware/build's as they were when it was built."""

    def test_the_programs_inside(self):
        images = {}
        for kind in ("tile", "hub"):
            path = os.path.join(test_update.REAL_BUILD, kind, kind + "_b.img")
            if not os.path.exists(path):
                self.skipTest("the tile's and the hub's images are not built")
            with open(path, "rb") as f:
                images[kind] = test_update.mkimage.parse_image(f.read())
        w = self.start()
        out = io.StringIO()
        with mock.patch.object(flash_tile, "now", w.now), \
                mock.patch.object(flash_tile, "sleep", w.sleep):
            code = update.main(["--port", "fake"], stream=out,
                               open_port=lambda name: test_update.FakePort(w))
        self.out = out.getvalue()
        self.assertEqual(code, 0, self.out)
        for kind in ("tile", "hub"):
            self.assertIn("the %s's program in pianotool: version %04x, "
                          % (kind, images[kind].version), self.out)
        self.check_runs(0, images["tile"])
        self.check_runs("h", images["hub"])
        self.check_console()


# ---------------------------------------------------------------------------
# The monitor's model


def packed(value):
    return json.dumps(value, separators=(",", ":"))


def end_model(child):
    child.stdin.close()
    child.stdout.close()
    child.wait()


class Twin(monitor.Model):
    """tools/monitor.py's model with pianotool's beside it. Every call goes
    to both, and what the two give, and the whole of what a page would be
    sent after it, has to be the same to the letter. Where it is not, the
    call fails, and so does the test that it was made in (`Twinned`)."""

    wrong = []          # the calls after which the two were not the same

    def __init__(self):
        self.rust = None
        self.both = threading.RLock()       # the page's threads ask too
        super().__init__()
        self.rust = subprocess.Popen([PIANOTOOL, "--served", "model"], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE)
        weakref.finalize(self, end_model, self.rust)
        self.too("new", [self.run], None)

    def too(self, name, given, gave):
        """The call to pianotool's model; `gave` is what the script's gave."""
        words = [name]
        for one in given:
            words.append((one.encode().hex() or "-") if isinstance(one, str) else repr(one))
        self.rust.stdin.write((" ".join(words) + "\n").encode())
        self.rust.stdin.flush()
        theirs = self.rust.stdout.readline().decode().rstrip("\n")
        ours = packed(gave) + "\t" + packed(super().state())
        if theirs != ours:
            said = ("pianotool's model is not the script's after %s%r\n  the script: %s\n"
                    "  pianotool:  %s" % (name, tuple(given), ours, theirs))
            Twin.wrong.append(said)
            raise AssertionError(said)
        return gave

    @property
    def posmode(self):
        return self._posmode

    @posmode.setter
    def posmode(self, text):
        self._posmode = text
        if self.rust:
            with self.both:
                self.too("posmode", [text], None)

    def stream(self, text):
        with self.both:
            return self.too("stream", [text], super().stream(text))

    def changes(self):
        with self.both:
            return self.too("changes", [], super().changes())

    def offline(self, why):
        with self.both:
            return self.too("offline", [why], super().offline(why))

    def online(self, version):
        with self.both:
            return self.too("online", [version], super().online(version))

    def take_settings(self, lines, layout):
        with self.both:
            return self.too("settings", [layout] + lines, super().take_settings(lines, layout))

    def take_tiles(self, lines):
        with self.both:
            return self.too("tiles", lines, super().take_tiles(lines))

    def take_grid(self, lines):
        with self.both:
            return self.too("grid", lines, super().take_grid(lines))

    def take_info(self, n, lines):
        with self.both:
            at = monitor.now()
            return self.too("info", [n, at] + lines, super().take_info(n, lines))

    def take_stats(self, lines):
        with self.both:
            return self.too("stats", lines, super().take_stats(lines))

    def take_power(self, lines):
        with self.both:
            return self.too("power", lines, super().take_power(lines))

    def numbers(self):
        with self.both:
            return self.too("numbers", [], super().numbers())

    def ident(self, n):
        with self.both:
            return self.too("ident", [n], super().ident(n))

    def state(self):
        with self.both:
            gave = self.too("state", [], super().state())
            self.too("spread", [], json.dumps(gave, indent=1))      # as /state has it
            return gave


class Twinned:
    """A test of the monitor's, with `Twin` for its model."""

    def setUp(self):
        patch = mock.patch.object(monitor, "Model", Twin)
        patch.start()
        self.addCleanup(patch.stop)
        self.addCleanup(self.agreed)
        super().setUp()

    def agreed(self):
        """A page's thread may have been the one that saw it."""
        wrong, Twin.wrong[:] = list(Twin.wrong), []
        self.assertEqual(wrong, [])


class TwinModel(Twinned, test_monitor.ModelTest):
    pass


class TwinKeyboard(Twinned, test_monitor.KeyboardTest):
    pass


class TwinOdd(Twinned, unittest.TestCase):
    """Lines that the script's tests do not give its model, given to both
    models: the comparing is `Twin`'s, after every call.

    One kind is left out, because the two do differ there and no line of
    the hub's can be of it: letters and digits that are not ASCII (the
    console's lines reach the models with U+FFFD for every such byte), and
    numbers too long for 64 bits."""

    def test_words_that_json_has_to_wrap(self):
        m = monitor.Model()
        m.online('a "hub" \\ of sorts')
        for text in ('log 3 said "no" \\ and\ta tab', "log 1 \x7f\x01 \x1b[0m \x08\x0c",
                     "log 2 \ufffd \u00e9 \U0001f3b9", "power: 5 V, 12 \u2126",
                     "log 4", "log 5 ", "log 6  two  spaces ", "log\t7\ttabs and no space",
                     "log 8\x1cnine ten", "log x y", "log"):
            m.stream(text)
        self.assertEqual([e["log"] for e in m.state()["log"]][4:7], ["", "", " two  spaces "])
        m.take_power(['a "quoted" line', "back\\slash", "", "\r"])
        m.take_grid(["problem: ", "slow: \u00e9", "problem:", " 1 x 2", "1 x 2 ", "hub on tile 3 "])
        m.offline("gone\nfor now")
        self.assertEqual(json.loads(packed(m.changes()))["events"][2]["log"],
                         "\ufffd \u00e9 \U0001f3b9")

    def test_numbers_as_python_reads_them(self):
        m = monitor.Model()
        for text in ("depth +1 +5 1_0", "depth 1 05 007", "depth 1 5_ 3", "depth 1 _5 3",
                     "depth 1 5__0 3", "depth -1 5 5", "depth 1 5 -3", "depth 1 5 3 6",
                     "depth 1 5 3 x 6", "depth 1 39 1 40 1 -1 1", "depth 1", "depth", "", "  ",
                     "depth 1 5 0x10", "depth 1 5 1.0", "depth 1 5 -", "depth 1 5 +", "depth 1 5 -0",
                     "ev 1 2 on 3 4 5 6 7", "ev 1 2 on 3 4 5 6 7 8", "ev 1 2 on 3 4 5 6 x 8",
                     "ev 1 2 on 3 4", "ev 1 2 up 3 4 5", "ev 1 40 on 1 2 3", "ev 1 -1 off 1 2",
                     "ev 1 2 off 3 4", "ev 1 2 off 3", "ev 1 2 ON 3 4 5", "ev +1 0_2 off -3 4",
                     "ev 1 2 on 3 4 5 6 7 8 9", "ev 1 3 on 3 4 5\x1f6\x0b7\x0c8"):
            m.stream(text)
        self.assertEqual(m.state()["depth"], [[-1, 5, 5], [1, 39, 1]])
        self.assertEqual(len(m.state()["log"]), 6)
        m.take_settings(["a = 1", "a = 2", "b = -0", "c = +1", "d = 1_0", "e =  1", "f = 1 ",
                         " g = 1", "h-h = 1", "_ = 007", "a = 3"], "")
        self.assertEqual(m.state()["settings"], {"a": 3, "b": 0, "_": 7})
        m.take_settings(["_ = 7", "b = 0", "a = 3"], "")        # the same, said another way

    def test_answers_nearly_as_the_console_gives_them(self):
        m = monitor.Model()
        m.online(test_monitor.VERSION)
        clock = [10.0]
        with mock.patch.object(flash_tile, "now", lambda: clock[0]):
            m.take_tiles(["0 f804fd21 at 0,0 parent W fw xyz fw fw 0003 fw 0004",
                          "1 9e8d454f at 0,1 fw 000",
                          "2 08090757 unplaced fw 00a3b",
                          "3 0809075 at 0,0", "4 080907570 at 0,0", "5 08090757 at 0,", "6 08090757 at"])
            self.assertEqual([t["fw"] for t in m.state()["tiles"]], ["0003", "", "00a3"])
            m.take_info(0, ["W: no Mbaud here, x Mbaud, then 4 Mbaud and 1 Mbaud",
                            "N: 1 2 Mbaud", "E: 12 Mbaud3 Mbaud", "S: 7Mbaud", "X: 1 Mbaud",
                            "heard 5 ms ago, 3 keys down, and more is said",
                            "up 40 s, 2 bad frames, 0 frames dropped from a full queue!"])
            tile = m.state()["tiles"][0]
            self.assertEqual([tile["ports"][port]["rate"] for port in "WNES"], [4, 2, 12, 0])
            self.assertEqual((tile["down"], "up" in tile), (3, False))
            # the hub began again, and a tile with it: no word of that from the tile
            m.take_info(0, test_monitor.info(50, 7))
            m.online(test_monitor.VERSION)
            clock[0] += 5
            self.assertFalse(m.take_info(0, test_monitor.info(3, 9)))
            self.assertEqual(m.state()["tiles"][0]["bad"], {"n": 9, "new": 0})
        before = m.state()["serial"]
        m.take_power(["PD: 5 V"])
        m.take_power(["PD: 5 V"])
        self.assertEqual(m.state()["serial"], before + 1)
        m.take_stats(["cable: 3 bad frames, 0 dropped from a full queue, x Mbaud or 2 Mbaud",
                      "usb: 1 midi messages and 2 characters dropped, they say",
                      " cable: 9 bad frames, 9 dropped from a full queue"])
        stats = m.state()["stats"]
        self.assertEqual((stats["rate"], stats["bad"]["n"], stats["text_lost"]["n"]), (2, 3, 2))

    WRONG = "0123456789abcdefxyzWNES -+_,:.\t\r\x0b\x1c\x00\x7f\ufffd\"\\"

    def test_lines_gone_wrong(self):
        """The console's lines with characters lost, changed and added, as
        a bad cable to the PC or a program that shares the port would
        leave them. What the model makes of one is whatever the script's
        makes of it."""
        rng = random.Random(1)
        streams = ["depth 0 3 120 4 0 39 255", "depth 1 0 0", "depth 2 7 31 8 2",
                   "ev 0 3 on 4071 60 87", "ev 0 3 off 0 60", "ev 1 12 on 915 64 101 2 -1200",
                   "ev 1 12 off 310 64", "log 1 port S: 3 tries at more failed", "log 0 hello",
                   "power: PD 5 V 3000 mA", "adc 0 1 2 3"]
        answers = (test_monitor.TILES + test_monitor.GRID + test_monitor.INFO_0
                   + test_monitor.STATS + test_monitor.GET + test_monitor.info(7, 1, 2, 3)
                   + test_monitor.info(65530, 0) + ["no way to the hub",
                                                    "2 08090757 at -1,2 parent N hops 2 fw 00a3"])
        clock = [100.0]

        def wrong(text):
            for _ in range(rng.choice((0, 0, 1, 1, 2, 3))):
                at = rng.randrange(len(text) + 1)
                more = rng.choice(self.WRONG)
                text = text[:at] + rng.choice((more, more, "")) + text[at + rng.randrange(2):]
            return text

        def some(lines):
            return [wrong(rng.choice(lines)) for _ in range(rng.randrange(1, 9))]

        m = monitor.Model()
        with mock.patch.object(flash_tile, "now", lambda: clock[0]):
            for turn in range(4000):
                clock[0] += rng.choice((0.03, 1.0, 1.0, 40000.0))
                what = rng.randrange(12)
                if what < 4:
                    m.stream(wrong(rng.choice(streams)))
                elif what == 4:
                    m.take_tiles(some(test_monitor.TILES) if rng.randrange(3) else some(answers))
                elif what == 5:
                    m.take_grid(some(answers))
                elif what < 9:
                    m.take_info(rng.randrange(4), some(answers))
                elif what == 9:
                    m.take_stats(some(answers))
                elif what == 10:
                    m.take_settings(some(answers), wrong("harmonic 4 7"))
                    m.take_power(some(answers))
                elif rng.randrange(8):
                    m.changes()
                elif rng.randrange(2):
                    m.online(wrong(test_monitor.VERSION))
                else:
                    m.offline(wrong("the hub's serial port has gone"))
        # that it was a keyboard all the while, and not one where nothing happens
        state = m.state()
        self.assertGreater(len(state["tiles"]), 0)
        self.assertEqual(len(state["log"]), 60)
        self.assertGreater(state["serial"], 1500)


# ---------------------------------------------------------------------------
# The program as a person starts it


def open_pty():
    try:
        import pty
        return pty.openpty()
    except (ImportError, OSError) as e:
        raise unittest.SkipTest("no pseudo-terminal: %s" % e)


def take(fd, count, seconds=5.0):
    """So many bytes from a pipe or a pty; fewer, if no more came in time."""
    got = b""
    end = time.monotonic() + seconds
    while len(got) < count:
        ready, _, _ = select.select([fd], [], [], max(0.0, end - time.monotonic()))
        if not ready:
            break
        try:
            piece = os.read(fd, count - len(got))
        except OSError:
            break
        if not piece:
            break
        got += piece
    return got


def close(fd):
    try:
        os.close(fd)
    except OSError:
        pass


def end(child):
    child.kill()
    child.wait()
    for pipe in (child.stdin, child.stdout):
        if pipe:
            pipe.close()


@unittest.skipUnless(os.path.exists(PIANOTOOL), "pianotool is not built")
class OwnPort(unittest.TestCase):
    """The program's serial port on a pseudo-terminal, by way of `pianotool
    console`, which does nothing but carry: what test_flash_tile.py's
    test_posix_port_on_a_pty asks of the script's port."""

    def console(self):
        self.master, self.slave = open_pty()
        self.addCleanup(close, self.master)
        self.addCleanup(close, self.slave)
        child = subprocess.Popen([PIANOTOOL, "console", "--port", os.ttyname(self.slave)],
                                 stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, bufsize=0)
        self.addCleanup(end, child)
        # When this has arrived, the port is open and set up. (The line
        # feed stays one: the hub's console ends a line at either.)
        child.stdin.write(b"version\n")
        self.assertEqual(take(self.master, 8), b"version\n")
        return child

    def test_bytes_both_ways(self):
        child = self.console()
        every = bytes(range(256))
        os.write(self.master, every)
        self.assertEqual(take(child.stdout.fileno(), 256), every)
        # the other way, and nothing of the above came back as an echo
        child.stdin.write(every)
        self.assertEqual(take(self.master, 256), every)
        self.assertEqual(take(self.master, 1, 0.2), b"")
        child.stdin.close()
        self.assertEqual(child.wait(5), 0)
        self.assertEqual(child.stdout.read(), b"")

    def test_the_hubs_last_word(self):
        # `echo tiles | pianotool console`: the input ends before the answer
        child = self.console()
        child.stdin.close()
        time.sleep(0.1)
        os.write(self.master, b"no tiles\r\nok\r\n")
        self.assertEqual(child.wait(5), 0)
        self.assertEqual(child.stdout.read(), b"no tiles\r\nok\r\n")

    def test_a_port_that_goes(self):
        child = self.console()
        os.close(self.slave)
        os.close(self.master)           # the hub is unplugged
        self.assertEqual(child.wait(5), 1)
        self.assertEqual(child.stdout.read(),
                         b"error: the hub's serial port has gone (Input/output error)\n")

    def test_ctrl_c(self):
        # how one leaves it: no error, and the line the terminal has put its
        # ^C on is ended
        child = self.console()
        child.send_signal(signal.SIGINT)
        self.assertEqual(child.wait(5), 0)
        self.assertEqual(child.stdout.read(), b"\n")

    def test_no_port(self):
        with tempfile.TemporaryDirectory() as top:
            name = os.path.join(top, "ttyACM0")
            for tool in ("console", "update", "flash"):
                done = subprocess.run([PIANOTOOL, tool, "--port", name], capture_output=True,
                                      stdin=subprocess.DEVNULL, timeout=10)
                self.assertEqual((done.returncode, done.stdout.decode(), done.stderr),
                                 (1, "error: cannot open %s: No such file or directory\n" % name,
                                  b""), tool)
            # a file is no serial port
            open(name, "w").close()
            done = subprocess.run([PIANOTOOL, "console", "--port", name], capture_output=True,
                                  stdin=subprocess.DEVNULL, timeout=10)
            self.assertEqual((done.returncode, done.stdout.decode()),
                             (1, "error: cannot open %s: Inappropriate ioctl for device\n" % name))

    def test_find_hub(self):
        # test_flash_tile.py's test_find_hub, of the program's search
        def find():
            done = subprocess.run([PIANOTOOL, "--served", "find", sys_tty], capture_output=True,
                                  timeout=10)
            self.assertEqual((done.returncode, done.stderr), (0, b""))
            word, _, rest = done.stdout.decode().rstrip("\n").partition(" ")
            return word, text_of(rest)

        with tempfile.TemporaryDirectory() as top:
            def plug(name, vendor, product):
                # as sysfs has it: class/tty/<name> points into the device's
                # directory, and <name>/device back at the USB interface
                usb = os.path.join(top, "devices", "usb-" + name)
                tty = os.path.join(usb, "interface", "tty", name)
                os.makedirs(tty)
                with open(os.path.join(usb, "idVendor"), "w") as f:
                    f.write(vendor + "\n")
                with open(os.path.join(usb, "idProduct"), "w") as f:
                    f.write(product + "\n")
                os.symlink(os.path.join("..", ".."), os.path.join(tty, "device"))
                os.symlink(tty, os.path.join(top, "class", name))

            sys_tty = os.path.join(top, "class")
            none = ("fail", "found no hub (a USB serial port with ID 1209:0001). Is it plugged "
                    "in? --port names the serial port by hand.")
            self.assertEqual(find(), none)          # no such directory
            os.makedirs(sys_tty)
            self.assertEqual(find(), none)
            plug("ttyACM0", "2e3c", "df11")
            plug("ttyACM1", "1209", "0002")         # that vendor's, and something else
            plug("ttyACM2", "2e3c", "0001")
            plug("ttyS0", "1209", "0001")           # not a USB serial port's name
            self.assertEqual(find(), none)
            plug("ttyACM3", "1209", "0001")
            self.assertEqual(find(), ("data", "/dev/ttyACM3"))
            plug("ttyACM4", "1209", "0001")
            self.assertEqual(find(), ("fail", "more than one serial port could be the hub: "
                                      "/dev/ttyACM3, /dev/ttyACM4. Choose one with --port."))

    def test_the_command_line(self):
        def run(*argv):
            done = subprocess.run([PIANOTOOL] + list(argv), capture_output=True,
                                  stdin=subprocess.DEVNULL, timeout=10)
            return done.returncode, done.stdout.decode(), done.stderr.decode()

        code, out, err = run()
        self.assertEqual((code, out), (2, ""))
        self.assertIn("usage: pianotool COMMAND", err)
        code, out, err = run("polish")
        self.assertEqual((code, out), (2, ""))
        self.assertIn("pianotool: error: no command is called 'polish'", err)
        for tool, script in (("flash", flash_tile), ("update", update)):
            code, out, err = run(tool, "--help")
            self.assertEqual((code, err), (0, ""), tool)
            self.assertTrue(out.startswith("usage: pianotool %s [-h]" % tool), out)
            for line in out.splitlines():
                self.assertLessEqual(len(line), 80, line)
            # every option of the script's, and no other
            with contextlib.redirect_stdout(io.StringIO()) as theirs, \
                    self.assertRaises(SystemExit):
                script.parse(["--help"])
            self.assertEqual(sorted(set(re.findall(r"--[a-z][-a-z]*", out))),
                             sorted(set(re.findall(r"--[a-z][-a-z]*", theirs.getvalue()))), tool)
            code, out, err = run(tool, "--polish")
            self.assertEqual((code, out), (2, ""), tool)
            self.assertTrue(err.endswith("pianotool %s: error: unrecognized arguments: --polish\n"
                                         % tool), err)
        code, out, err = run("flash", "--blank", "--rom")
        self.assertEqual(code, 2)
        self.assertIn("--blank and --rom are two ways", err)


class Bridge:
    """tests/hubsim.c behind a pseudo-terminal, at the pace of this
    computer's clock: what a hub is to a program that knows /dev and the
    time of day. The hub's port goes when its program stops, and the one
    that comes when it starts again is another, as with USB; `name` leads
    to the one there is. A program that opens the port raises DTR and one
    that closes it lets it go, as the system does it with a real one."""

    def __init__(self, world, directory):
        self.world = world
        self.name = os.path.join(directory, "hub")
        self.master = None
        self.is_open = False            # a program has the port open
        self.ending = False
        self.error = None
        self.thread = threading.Thread(target=self.run, daemon=True)
        self.plug()
        self.thread.start()

    def plug(self):
        import tty
        master, slave = open_pty()
        tty.setraw(slave)               # or what the hub says before the program
        os.symlink(os.ttyname(slave), self.name)    # has set the port up comes back
        os.close(slave)                 # from now on the master tells whether it is open
        self.master, self.born, self.is_open = master, self.world.hub, False
        self.poll = select.poll()
        self.poll.register(master, select.POLLIN)

    def unplug(self):
        os.unlink(self.name)
        os.close(self.master)
        self.master = None

    def run(self):
        w = self.world
        try:
            began = time.monotonic() - w.now()
            while not self.ending:
                if self.master is None and w.hub != "-":
                    self.plug()
                if self.master is None:
                    time.sleep(0.001)
                else:
                    self.carry()
                late = int((time.monotonic() - began) * 1000) - w.ms
                if late > 0:
                    w.run(late)
                if self.master is not None and w.hub != self.born:
                    self.unplug()
                if self.master is not None and self.is_open and w.to_pc:
                    os.write(self.master, bytes(w.to_pc))
                w.to_pc.clear()         # said to nobody, if it is not open
        except BaseException as e:      # for the test to raise
            self.error = e

    def carry(self):
        """What the program did with the port in the last millisecond."""
        w = self.world
        events = dict(self.poll.poll(1)).get(self.master, 0)
        closed = bool(events & select.POLLHUP)
        if not closed and not self.is_open:
            self.is_open = True
            w.pipe("d 1")
        if events & select.POLLIN:
            try:
                data = os.read(self.master, 4096)
            except OSError:             # closed, and nothing left of what it wrote
                data = b""
            if data:
                w.typed(data)
                w.pipe("t " + data.hex())
        if closed and self.is_open:
            self.is_open = False
            w.pipe("d 0")
        if closed:
            time.sleep(0.001)           # the poll does not wait then

    def end(self):
        """The program has ended: the port is closed, and time stands still
        again."""
        until = time.monotonic() + 2
        while self.is_open and not self.error and time.monotonic() < until:
            time.sleep(0.005)
        self.ending = True
        self.thread.join()
        if self.master is not None:
            self.unplug()
        if self.error:
            raise self.error


class RealTime:
    """A test case of the scripts' whose world keeps this computer's time
    while the program runs, started as a person starts it."""

    def launch(self, *argv):
        self.mark = len(self.world.typed_lines)
        self.bridge = Bridge(self.world, self.dir.name)
        self.child = subprocess.Popen([PIANOTOOL] + list(argv) + ["--port", self.bridge.name],
                                      stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                      stderr=subprocess.STDOUT)
        self.addCleanup(end, self.child)

    def finish(self, seconds=120):
        """The exit code; what the program printed is in self.out."""
        try:
            out, _ = self.child.communicate(timeout=seconds)
        except subprocess.TimeoutExpired:
            self.child.kill()
            out, _ = self.child.communicate()
            out += b"\n(killed: it did not end)"
        self.bridge.end()
        self.out = out.decode()
        self.world.hooks.clear()
        return self.child.returncode

    def run_tool(self, *argv):
        self.launch(*argv)
        return self.finish()


REAL = unittest.skipUnless(os.path.exists(PIANOTOOL) and os.path.exists(test_update.HUBSIM),
                           "pianotool or build/host/hubsim is not built")


@REAL
class RealUpdate(RealTime, test_update.Case):
    def test_one_tile_and_the_hub(self):
        self.start()
        new = self.build(test_update.NEW)
        self.assertEqual(self.run_tool("update", "--build", new.dir), 0, self.out)
        self.check_runs(0, new.tile[1])
        self.check_runs("h", new.hub[1])
        self.assertTrue(self.out.endswith("done: 1 tile now runs version 0102 and the hub now "
                                          "runs version 0102\n"), self.out)
        self.assertEqual(self.typed("reboot"), ["reboot hub"])
        self.check_console()

    def test_check(self):
        self.start(2)
        self.assertEqual(self.run_tool("update", "--check"), 0, self.out)
        self.assertIn("in pianotool: version", self.out)
        self.assertEqual(self.typed("fw hub begin") + self.typed("reboot"), [])
        for node in (0, 1, "h"):
            self.check_old(node, other="none")

    def test_ctrl_c(self):
        w = self.start(2)
        new = self.build(test_update.NEW)
        w.when("fw %s write" % w.ids[1], lambda: self.child.send_signal(signal.SIGINT), nth=30)
        self.launch("update", "--build", new.dir)
        self.assertEqual(self.finish(), 130, self.out)
        self.assertTrue(self.out.endswith("stopped\n" + update.NOT_RESTARTED + "\n"), self.out)
        self.assertEqual(self.typed("reboot"), [])
        self.check_console()
        # and the next run goes on from there
        self.assertEqual(self.run_tool("update", "--build", new.dir), 0, self.out)
        self.assertEqual(self.typed("fw %s begin" % w.ids[0]), [])
        for node in (0, 1):
            self.check_runs(node, new.tile[1])
        self.check_runs("h", new.hub[1])


@REAL
class RealFlash(RealTime, test_first_flash.Case):
    """No more than a look: a flash ends its bridge by letting go of DTR,
    and that is where it ends on a pseudo-terminal, which has no such line
    ("the hub's serial port has gone (Inappropriate ioctl for device)")."""

    def test_check(self):
        self.start()
        self.assertEqual(self.run_tool("flash", "--blank", "--check", self.file()), 0, self.out)
        self.assertIn("a factory file: the bootloader, and in slot A the tile's program, "
                      "version %s, crc %08x" % (FACTORY, self.program.crc), self.out)
        self.assertTrue(self.out.endswith("--check: nothing was changed\n"), self.out)
        self.assertEqual(self.typed("power", "bridge", "hold"), [])
        self.assertEqual(self.chip(0).doing, "dead")

    def test_the_file_inside(self):
        if not os.path.exists(test_first_flash.REAL_FILE):
            self.skipTest("the tile's factory file is not built")
        with open(test_first_flash.REAL_FILE, "rb") as f:
            program = test_first_flash.mkimage.parse_factory(f.read())
        self.start()
        self.assertEqual(self.run_tool("flash", "--blank", "--check"), 0, self.out)
        self.assertIn("program: the tile's factory file inside this program, 258048 bytes, ",
                      self.out)
        self.assertIn("slot A the tile's program, version %04x, crc %08x"
                      % (program.version, program.crc), self.out)


if __name__ == "__main__":
    unittest.main()
