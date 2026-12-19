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

What each key plays (pianotool/src/voice.rs) is tools/play.py's `Voice`,
and is tried the same way: `TwinVoice` is the script's with the program's
behind it (`pianotool --served voice`), and after every call the program's
has to have told the instrument the same lines and said the same words.
test_play.py's scenarios of the voice run on it, and `VoiceOdd` adds its
own: how hard a key is struck and how far down it is, in every line that
comes of them.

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

import collections
import contextlib
import http.client
import inspect
import concurrent.futures
import io
import json
import os
import queue
import random
import re
import select
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time
import unittest
import urllib.parse
import weakref
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))

import flash_tile  # noqa: E402
import monitor  # noqa: E402
import play  # noqa: E402
import scales_pack  # noqa: E402
import update  # noqa: E402
import test_dfu  # noqa: E402
import test_first_flash  # noqa: E402
import test_flash_tile  # noqa: E402
import test_monitor  # noqa: E402
import test_play  # noqa: E402
import test_update  # noqa: E402

# PIANOTOOL in the environment names another build of it.
PIANOTOOL = os.environ.get("PIANOTOOL") or os.path.join(
    HERE, "..", "build", "pianotool", "x86_64-unknown-linux-musl", "release", "pianotool")


# The program's own page. (The keyboard in it is the script's, monitor.PAGE.)
PAGE = os.path.join(HERE, "..", "pianotool", "page.html")
SOUND_JS = os.path.join(HERE, "..", "pianotool", "sound.js")
SOUND_WASM = os.path.join(HERE, "..", "build", "pianotool", "sound.wasm")
TOKEN = "X-Pianotool-Token"


def text_of(word):
    return bytes.fromhex(word).decode()


def fetch(port, path, method="GET", body=None, headers=None):
    """One request to a page's server: the status, the kind and the body."""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
    try:
        conn.request(method, path, body=body, headers=headers or {})
        answer = conn.getresponse()
        return answer.status, answer.getheader("Content-Type"), answer.read()
    finally:
        conn.close()


def token_of(port):
    """What a page that was read from there knows."""
    found = re.search(r'const token = "([0-9a-f]{32})";', fetch(port, "/")[2].decode())
    return found.group(1)


def send(port, path, body="", token=True, origin=None, host=None):
    """A POST as the page sends it; the status and what was answered."""
    headers = {}
    if token:
        headers[TOKEN] = token_of(port) if token is True else token
    if origin:
        headers["Origin"] = origin
    if host:
        headers["Host"] = host
    body = body.encode() if isinstance(body, str) else body
    status, kind, said = fetch(port, path, "POST", body, headers)
    return status, said.decode()


def job_of(port, number=0, after=0):
    """What a page gets when it asks how the job does."""
    status, kind, body = fetch(port, "/job?number=%d&after=%d" % (number, after))
    assert (status, kind) == (200, "application/json"), (status, kind)
    return json.loads(body)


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
                             given["stream"], given.get("prompt", input),
                             given.get("stop") or (lambda: False))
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


def no_usb(words):
    """A computer with no USB devices at all."""
    if words != ["list"]:
        raise AssertionError("pianotool asked USB for %r" % (words,))
    return "data "


class Usb:
    """What the program's world has on USB besides the hub's serial port:
    nothing, unless a test has put something there (see `usb`)."""
    answer = staticmethod(no_usb)


def serve(child, open_port, find_hub, stream, prompt, stop=None, ends=(), port=None):
    """Be the program's world until it says how it ended: its exit code.
    Or until it says one of the words in `ends`: that word and what came
    with it. `port`: one that is open already."""
    for line in child.stdout:
        word, _, rest = line.decode().rstrip("\n").partition(" ")
        if word == "exit":
            return int(rest)
        if word == "sysexit":
            raise SystemExit(int(rest))
        if word in ends:
            return word, rest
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
            elif word == "usb":
                answer = Usb.answer(rest.split(" "))
            elif word == "sleep":
                flash_tile.sleep(float(rest))
            elif word == "out":
                out = stream or sys.stdout
                out.write(text_of(rest) + "\n")
                out.flush()
            elif word == "help":
                sys.stdout.write(text_of(rest))
            elif word == "stop":
                if stop():                          # a test's may raise KeyboardInterrupt
                    answer = "data 01"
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
        # and where a key's tile is, which its line may end with
        for text in ("ev 1 4 on 3 4 5 at +1,-0", "ev 1 5 on 3 4 5 at 1_0,007",
                     "ev 1 6 on 3 4 5 6 7 at -1,2", "ev 1 7 on 3 4 5 6 at 1,2",
                     "ev 1 8 on 3 4 5 at at 1,2", "ev 1 9 on 3 4 5 6 7 8 at 1,2",
                     "ev 1 10 on 3 4 5 at\x1f1,2", "ev 1 11 off 3 4 at 1,2",
                     "ev 1 4 on 3 4 5 at 1,", "ev 1 4 on 3 4 5 at ,1",
                     "ev 1 4 on 3 4 5 at 1,2,3", "ev 1 4 on 3 4 5 at 1",
                     "ev 1 4 on 3 4 5 at 0x1,2", "ev 1 4 on 3 4 5 at 1,2 at",
                     "ev 1 4 on 3 4 5 AT 1,2", "ev 1 4 on 3 4 5 at 1,2.0",
                     "ev 1 4 on 3 4 5 at 1 2", "ev 1 4 on 3 4 5 at 1;2",
                     "ev 1 12 on 3 4 5 at", "ev 1 4 on 3 4 at 1,2",
                     "ev 1 4 on 3 4 5 at 1,_2", "ev 1 4 on 3 4 5 at -,2",
                     "ev 1 4 on 3 4 5 at ,"):
            m.stream(text)
        self.assertEqual([(e["key"], e.get("at"), e.get("chan")) for e in m.state()["on"]][-8:], [
            (4, [1, 0], None), (5, [10, 7], None), (6, [-1, 2], 6), (7, [1, 2], None),
            (8, [1, 2], None), (9, [1, 2], 6), (10, [1, 2], None), (12, None, None)])
        self.assertEqual(len(m.state()["log"]), 15)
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
                   "ev 0 4 on 4071 60 87 at 0,0", "ev 1 13 on 915 64 101 2 -1200 at 12,-3",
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
        tiles = []                      # how many there were, each time they were said
        with mock.patch.object(flash_tile, "now", lambda: clock[0]):
            for turn in range(4000):
                clock[0] += rng.choice((0.03, 1.0, 1.0, 40000.0))
                what = rng.randrange(12)
                if what < 4:
                    m.stream(wrong(rng.choice(streams)))
                elif what == 4:
                    m.take_tiles(some(test_monitor.TILES) if rng.randrange(3) else some(answers))
                    tiles.append(len(m.tiles))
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
        self.assertGreater(len([n for n in tiles if n > 1]), 100)
        self.assertEqual(len(state["log"]), 60)
        self.assertGreater(state["serial"], 1500)


# ---------------------------------------------------------------------------
# What each key plays


def hexed(text):
    return text.encode().hex() or "-"


# what the program says the keys play, with a hub as it comes
PLAYS = test_play.VoiceTest.AS_THE_HUB


class Asked:
    """pianotool's voice by itself (`pianotool --served voice`). A call is
    a line, and so is its answer: what the call gave, the lines the
    instrument was told at it, and what was said."""

    def __init__(self, *args):
        self.child = subprocess.Popen([PIANOTOOL, "--served", "voice"] + list(args),
                                      stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.first = self.answer()      # how it began

    def answer(self):
        return self.child.stdout.readline().decode().rstrip("\n")

    def ask(self, *words):
        self.child.stdin.write((" ".join(words) + "\n").encode())
        self.child.stdin.flush()
        return self.answer()

    def typed(self, text):
        return json.loads(self.ask("typed", text.encode().hex()))

    def end(self):
        end_model(self.child)


def voice_args(opt, own):
    """The script's options (play.parse and play.chosen), as pianotool's
    voice is given them in a test."""
    args = ["--match", repr(opt.match)]
    if opt.patch is not None:
        args += ["--patch", opt.patch.encode().hex()]
    if opt.volume is not None:
        args += ["--volume", repr(opt.volume)]
    if isinstance(own["tuning"], play.Scale):       # its file's name, and the file
        path = own["tuning"].same[1]
        with open(path, "rb") as f:
            args += ["--scale", os.fsencode(path).hex(), f.read().hex() or "-"]
    elif own["tuning"] is not None:
        args += ["--equal", str(own["tuning"].n), "--period", repr(float(own["tuning"].period))]
    if own["layout"] is not None:
        args += ["--layout", own["layout"]]
    if own["steps"] is not None:
        args += ["--steps"] + [str(n) for n in own["steps"]]
    if own["base"] is not None:
        args += ["--base", repr(own["base"])]
    if opt.press_from is not None:
        args += ["--press-from", str(opt.press_from)]
    return args + ["--no-pressure"] * opt.no_pressure + ["--keep-posmode"] * opt.keep_posmode


class TwinVoice(play.Voice):
    """tools/play.py's voice with pianotool's beside it. What the script's
    tells its synth and says to its person is kept here, and after every
    call that is made of it or of its model (`VoicedModel`), pianotool's
    gets the same call and has to have told and said the same, to the
    letter and in that order. Where it has not, the call fails, and so does
    the test that it was made in (`Voiced`).

    Two words of the script's are not the program's, and a line that
    begins with one is not passed on: `quit`, and `help`, which names it.

    And a scale is not the same thing to the two. The script is typed the
    name of a file, has its synth read it, and tells the synth that name
    (`tuning scale FILE`). The program is sent the file by its page, reads
    it itself (scale.rs), and tells the instrument the notes (`tuning notes
    ...`). So a typed `scale FILE` goes to pianotool's voice as the file's
    name and what is in it, and where the script tells the name, the
    program is to tell the notes that the script took from its synth. What
    is left out is a file that this side cannot give the program: one that
    is not there, or that the script refuses for its name."""

    wrong = []          # the calls after which the two were not the same
    made = []           # every one since a test began

    def __init__(self, sound, out, opt, own):
        self.both = threading.RLock()
        self.told, self.said = [], []
        said, say = self.said, out.say

        def heard(text):
            said.append(text)
            say(text)

        def detail(text):               # -v shows each line to the synth: not said here
            if out.verbose:
                say("    " + text)

        out.say, out.detail = heard, detail
        self.rust = Asked("--patches", hexed("\n".join(sound.patches)), *voice_args(opt, own))
        self.begun = False
        TwinVoice.made.append(self)
        try:
            super().__init__(sound, out, opt, own)
        except play.Failure as e:
            self.same("it began", self.rust.first, str(e))
            raise
        self.same("it began", self.rust.first, None)
        self.begun = True

    def same(self, after, theirs, gave):
        """What pianotool's answered a call: what the script's did at it."""
        ours = packed({"gave": gave, "told": self.told, "said": self.said})
        self.told[:], self.said[:] = [], []
        if theirs != ours:
            said = ("pianotool's voice is not the script's after %s\n  the script: %s\n"
                    "  pianotool:  %s" % (after, ours, theirs))
            TwinVoice.wrong.append(said)
            raise AssertionError(said)

    def too(self, shown, *words, gave=None):
        """The call to pianotool's voice; `gave` is what the script's gave."""
        with self.both:
            self.same(shown, self.rust.ask(*words), gave)

    def tell(self, line):
        if not self.lost:
            ours = line
            if line.startswith("tuning scale "):
                ours = "tuning notes " + " ".join(play.number(c) for c in self.plan["tuning"].c)
            self.told.append(ours)
        super().tell(line)

    def state(self):
        super().state()
        if self.begun:                  # what it tells as it begins is its first answer
            self.too("state()", "state")

    def his(self, hi):
        super().his(hi)
        self.too("his(%r)" % hi, "his", *("%d %d" % pair for pair in hi.items()))

    def wants_hi(self):
        gave = super().wants_hi()
        self.too("wants_hi()", "wants_hi", gave=gave)
        return gave

    @staticmethod
    def scale_file(named):
        """The file that a typed `scale` names, as a page would send it:
        its name and what is in it. None if there is none to send."""
        path = os.path.abspath(os.path.expanduser(named))
        if not named or "#" in path or "\n" in path or path != path.rstrip() \
                or len(os.fsencode(path)) > play.NAME_MAX:
            return None
        try:
            with open(path, "rb") as f:
                return ["scale", os.fsencode(path).hex(), f.read().hex() or "-"]
        except OSError:
            return None

    def typed(self, text):
        word, _, rest = text.strip().partition(" ")
        call = ["typed", text.encode().hex()]
        if word == "scale":
            call = self.scale_file(rest.strip())
        if word in ("quit", "help") or not call:
            told, said = len(self.told), len(self.said)
            try:
                return super().typed(text)
            finally:
                del self.told[told:], self.said[said:]
        try:
            super().typed(text)
        except play.Failure as e:
            self.too("typed(%r)" % text, *call, gave=str(e))
            raise
        self.too("typed(%r)" % text, *call)


class VoicedModel(play.Model):
    """play.py's model, the one a `TwinVoice` hears of the keys from. What
    it is told, pianotool's voice is told after it: that one has a model of
    its own behind it."""

    def stream(self, text):
        super().stream(text)
        self.voice.too("stream(%r)" % text, "stream", hexed(text))

    def offline(self, why):
        super().offline(why)
        self.voice.too("offline(%r)" % why, "offline", hexed(why))

    def take_tiles(self, lines):
        new = super().take_tiles(lines)
        self.voice.too("take_tiles(%r)" % lines, "tiles", *map(hexed, lines))
        return new

    def take_info(self, n, lines):
        again = super().take_info(n, lines)
        self.voice.too("take_info(%r, %r)" % (n, lines), "info", str(n), repr(monitor.now()),
                       *map(hexed, lines))
        return again

    def take_settings(self, lines, layout):
        super().take_settings(lines, layout)
        self.voice.too("take_settings(%r, %r)" % (lines, layout), "settings", hexed(layout),
                       *map(hexed, lines))


class Voiced:
    """A test of the player's, with `TwinVoice` for its voice."""

    def setUp(self):
        if not os.path.exists(PIANOTOOL):
            raise unittest.SkipTest("pianotool is not built (`make pianotool` builds it)")
        for name, twin in (("Voice", TwinVoice), ("Model", VoicedModel)):
            patch = mock.patch.object(play, name, twin)
            patch.start()
            self.addCleanup(patch.stop)
        self.addCleanup(self.agreed)
        super().setUp()

    def agreed(self):
        made, TwinVoice.made[:] = list(TwinVoice.made), []
        wrong, TwinVoice.wrong[:] = list(TwinVoice.wrong), []
        for v in made:
            v.rust.end()
        self.assertEqual(wrong, [])
        # and nothing the script's did that pianotool's was never asked for
        self.assertEqual([(v.told, v.said) for v in made if v.told or v.said], [])


class TwinVoiceTest(Voiced, test_play.VoiceTest):
    # What is the script's alone: a synth that may not take its lines, and
    # the terminal that lines are typed at.
    test_lines_the_synth_does_not_take = None
    test_what_was_typed_meanwhile_is_not_lost_with_the_line = None
    test_a_synth_that_has_ended = None
    test_two_threads_say_a_line_each = None
    test_lines_as_they_are_typed = None


class VoiceOdd(Voiced, unittest.TestCase):
    """What test_play.py's scenarios do not come to, done to both voices:
    the comparing is `TwinVoice`'s, after every call. Most of it is about
    what a key's sound is made of besides its note: how hard it was struck,
    which goes into its `on`, and how far down it is, which is its `press`.

    As with the models, one kind is left out: digits that are not ASCII
    (Python reads them as numbers), and settings and places further out
    than any hub says them (2 to the 53rd and beyond, where the script
    counts in whole numbers and the program does not)."""

    voice, lines, heard = (test_play.VoiceTest.voice, test_play.VoiceTest.lines,
                           test_play.VoiceTest.heard)
    down, up, depth = test_play.VoiceTest.down, test_play.VoiceTest.up, test_play.VoiceTest.depth
    typed, refused, started = (test_play.VoiceTest.typed, test_play.VoiceTest.refused,
                               test_play.VoiceTest.started)
    SOUND = test_play.VoiceTest.SOUND

    def test_how_hard_a_key_is_struck(self):
        self.started()
        for vel in (1, 2, 20, 64, 100, 126, 127):
            self.assertEqual(self.down(0, 7, vel), ["on 7 66.0000 %d" % vel])
            self.assertEqual(self.up(0, 7), ["off 7"])
        # two keys at a time, one touched and one hit
        self.assertEqual(self.down(0, 7, 3) + self.down(0, 9, 127),
                         ["on 7 66.0000 3", "on 9 80.0000 127"])
        # hit again with no `off` between: the new one's
        self.assertEqual(self.down(0, 7, 110), ["off 7", "on 7 66.0000 110"])
        # and as the hub says a key when each has a channel of its own
        self.model.stream("ev 0 8 on 30 60 77 2 -100 at 0,0")
        self.assertEqual(self.lines(), ["on 8 73.0000 77"])
        # how fast a key is let go is not the instrument's to know
        self.model.stream("ev 0 8 off 9000 60")
        self.model.stream("ev 0 9 off 1 80")
        self.assertEqual(self.lines(), ["off 8", "off 9"])

    def test_what_an_instrument_that_has_just_begun_is_told(self):
        v = self.voice("--volume", "0", layout=None)
        self.lines()
        v.state()
        self.assertEqual(self.lines(), ["patch 5", "volume 0", "match 1"])
        self.model.take_settings(test_play.get(divisions=19, base=50, tune=-25), "harmonic 6 11")
        self.model.take_tiles(test_play.TILES)
        self.assertEqual(self.down(0, 7)[-1], "on 7 61.1184 90")
        v.state()                                       # all but the keys
        self.assertEqual(self.lines(), ["patch 5", "volume 0", "match 1", "tuning equal 19 1200",
                                        "base 49.75"])
        for text in ("patch reed", "volume 0.3", "match 0.25", "equal 300", "base 61.5"):
            v.typed(text)
        self.lines()
        v.state()
        self.assertEqual(self.lines(), ["patch 4", "volume 0.3", "match 0.25", "tuning none",
                                        "base 61.5"])
        self.assertEqual(self.typed(v, "match 0.1234567")[0], ["match 0.123457"])
        v.state()                                       # no more of a number than it was told
        self.assertEqual(self.lines()[2], "match 0.123457")

    def test_pressure_not_told_and_told_again(self):
        v = self.started()
        self.down(0, 7), self.down(0, 9), self.down(1, 3)
        self.assertEqual(self.depth(0, 7, 204, 9, 255), ["press 7 0.5", "press 9 1"])
        self.assertEqual(self.depth(1, 3, 204), ["press 43 0.5"])
        self.assertEqual(self.typed(v, "panic")[0], ["alloff"])
        self.assertEqual(self.down(0, 9, 30), ["on 9 80.0000 30", "press 9 1"])
        # of the three, the one that sounds is let up
        self.assertEqual(self.typed(v, "pressure off"),
                         (["press 9 0"], [self.SOUND.replace("from each tile's `hi`", "not told")]))
        self.assertEqual(self.depth(0, 9, 204), [])
        self.assertEqual(self.typed(v, "pressure off")[0], [])
        self.assertEqual(self.typed(v, "pressure on"), ([], [self.SOUND]))
        self.assertEqual(self.depth(0, 7, 204, 9, 204), ["press 9 0.5"])    # as far down as it is
        self.assertEqual(self.typed(v, "pressure 153")[1],
                         [self.SOUND.replace("each tile's `hi`", "depth 153")])
        self.assertEqual(self.typed(v, "pressure on")[1], [self.SOUND])     # each tile's again
        v.his({0: 0})
        self.assertEqual(self.depth(0, 9, 51), ["press 9 0.2"])
        v.his({1: 0})                                   # and what a tile has not said is as built
        self.assertEqual(self.depth(0, 9, 204), ["press 9 0.5"])

    def test_every_patch_is_told_the_same(self):
        v = self.started()
        for n, name in enumerate(test_play.PATCHES):
            self.assertEqual(self.typed(v, "patch " + name.lower())[0], ["patch %d" % n])
            self.assertEqual(self.down(0, 7, 5 + n), ["on 7 66.0000 %d" % (5 + n)])
            self.assertEqual(self.depth(0, 7, 204), ["press 7 0.5"])
            self.assertEqual(self.up(0, 7), ["off 7"])
            self.assertEqual(self.depth(0, 7, 0), [])           # and all the way up again

    def test_the_keys_in_the_order_they_went_down(self):
        self.started()
        self.down(0, 9), self.down(0, 7), self.down(1, 3)
        self.assertEqual(self.depth(0, 7, 255, 9, 255), ["press 9 1", "press 7 1"])
        self.assertEqual(self.depth(1, 3, 204), ["press 43 0.5"])
        # one that is struck again keeps its place among them
        self.assertEqual(self.down(0, 9, 50), ["off 9", "on 9 80.0000 50", "press 9 1"])
        self.assertEqual(self.depth(0, 7, 204, 9, 204), ["press 9 0.5", "press 7 0.5"])
        # and one that was let go between is the last
        self.up(0, 9)
        self.assertEqual(self.down(0, 9), ["on 9 80.0000 90", "press 9 0.5"])
        self.assertEqual(self.depth(0, 7, 255, 9, 255), ["press 7 1", "press 9 1"])
        self.model.take_tiles(test_play.TILES[1:])      # the first tile is gone
        self.assertEqual(self.lines(), ["off 7", "off 9"])
        self.model.offline("the hub's serial port has gone")
        self.assertEqual(self.lines(), ["off 43"])

    def all_depths(self):
        """Every depth there is, to one key or another of the first tile."""
        got = []
        for first in range(0, 256, 40):
            got += self.depth(0, *[x for key in range(40) if first + key < 256
                                   for x in (key, first + key)])
        return got

    def test_every_depth_from_every_start(self):
        v = self.started()
        for key in range(40):
            self.assertEqual(len(self.down(0, key)), 1, key)    # each of them sounds
        told = 0
        for start in range(255):
            v.typed("pressure %d" % start)
            told += len(self.all_depths())
        self.assertGreater(told, 255 * 128)

    def test_a_depth_between_two_numbers_that_can_be_said(self):
        v = self.started()
        self.down(0, 7)
        self.assertEqual(self.typed(v, "pressure 239")[0], [])
        # exactly between: the even one of the two
        self.assertEqual([self.depth(0, 7, d) for d in range(240, 255, 2)],
                         [["press 7 " + p] for p in ("0.062", "0.188", "0.312", "0.438", "0.562",
                                                     "0.688", "0.812", "0.938")])

    def test_every_depth_from_where_a_tiles_notes_begin(self):
        v = self.started()
        for key in range(40):
            self.down(0, key)
        told = 0
        for hi in list(range(0, 1001, 3)) + [997, 998, 1000, 1001, 5000, -5, -3000, 10 ** 18]:
            v.his({0: hi, 1: 0})
            told += len(self.all_depths())
        self.assertGreater(told, 300 * 60)
        v.his({0: 996})                                 # the last a key can still be pressed from
        self.depth(0, 7, 0)
        self.assertEqual(self.depth(0, 7, 254) + self.depth(0, 7, 255), ["press 7 0.02",
                                                                         "press 7 1"])

    def test_numbers_as_python_reads_them(self):
        v = self.started()
        self.assertEqual(self.typed(v, "pressure 1_0")[1],
                         ["the sound: KEYS, match 1, pressure from depth 10"])
        self.assertEqual(self.typed(v, "pressure +0_07")[1],
                         ["the sound: KEYS, match 1, pressure from depth 7"])
        for text in ("pressure 99999999999999999999", "pressure -99999999999999999999",
                     "pressure 9223372036854775808"):
            self.assertEqual(self.refused(v, text),
                             "the depth that pressure counts from is 0 to 254")
        self.assertEqual(self.refused(v, "steps 99999999999999999999 -99999999999999999999"),
                         "steps: -9007199254740991 to 9007199254740991")
        # 2 to the 64th and a little more: it is not what is left of it that counts
        for text in ("pressure 18446744073709551616", "pressure 18446744073709551626",
                     "pressure -18446744073709551606"):
            self.assertEqual(self.refused(v, text),
                             "the depth that pressure counts from is 0 to 254")
        self.assertEqual(self.refused(v, "steps 18446744073709551616 36893488147419103233"),
                         "steps: -9007199254740991 to 9007199254740991")
        for text in ("pressure 1__0", "pressure _1", "pressure 1_", "pressure -", "pressure +",
                     "pressure --1", "pressure 0x10", "pressure 1e1", "pressure 1 2"):
            self.assertIn("pressure: on, off, or", self.refused(v, text), text)
        self.assertEqual(self.typed(v, "steps 0_1 -0")[1][0].split(", ")[1], "custom 1 0")
        self.assertEqual(self.typed(v, "volume -0")[0], ["volume 0"])
        self.assertEqual(self.typed(v, "volume 1e-400")[0], ["volume 0"])
        self.assertEqual(self.typed(v, "volume -1e-7")[0], ["volume 0"])
        self.assertEqual(self.typed(v, "volume 1E5")[0], ["volume 100000"])
        self.assertEqual(self.typed(v, "volume 0.1234564999")[0], ["volume 0.123456"])
        self.assertEqual(self.typed(v, "volume 2.5e-6")[0], ["volume 0.000003"])
        self.assertEqual(self.typed(v, "volume 1.5e-6")[0], ["volume 0.000002"])
        self.assertEqual(self.typed(v, "volume 4.5e-6")[0], ["volume 0.000005"])
        self.assertEqual(self.typed(v, "volume 5e-7")[0], ["volume 0"])
        self.assertEqual(self.typed(v, "volume +.5e1")[0], ["volume 5"])
        self.assertEqual(self.typed(v, "volume 5.")[0], ["volume 5"])
        for text in ("volume 1e400", "volume -1e400", "volume infinity", "volume -INF",
                     "volume NaN", "volume .", "volume e5", "volume 1e", "volume 1e+",
                     "volume 5-", "volume 1_", "volume _1", "volume 1__0", "volume 1_.5",
                     "volume 1._5", "volume 1e_5", "volume 0x10", "volume 1,5", "volume 1 2"):
            self.assertEqual(self.refused(v, text), "volume: a number", text)
        self.assertEqual(self.typed(v, "match 1_0e-1")[0], ["match 1"])
        self.assertEqual(self.typed(v, "match 0_0.2_5")[0], ["match 0.25"])
        self.assertEqual(self.typed(v, "equal 1_2 1_200.5")[0],
                         ["alloff", "tuning equal 12 1200.5", "base 48"])
        self.assertEqual(self.typed(v, "equal 1.9e1")[0],
                         ["alloff", "tuning equal 19 1200", "base 48"])
        self.assertIn("1 to 1200 steps", self.refused(v, "equal 1e300"))
        self.assertIn("1 to 1200 steps", self.refused(v, "equal -0.0"))
        self.assertIn("1 to 1200 steps", self.refused(v, "equal 12 12000.5"))
        self.assertEqual(self.typed(v, "base 4_8.2_5")[0],
                         ["alloff", "tuning equal 19 1200", "base 48.25"])
        self.assertEqual(self.refused(v, "base 1_0.2_5e1_0"), "base: -500 to 500")

    def test_words_and_the_space_between_them(self):
        v = self.started()
        self.assertEqual(self.typed(v, "\t patch \t pipes\r\n")[0], ["patch 7"])
        self.assertEqual(self.typed(v, "equal \x0b19 \x0c 1200\x1f")[0],
                         ["alloff", "tuning equal 19 1200", "base 48"])
        self.assertEqual(self.refused(v, "equal\x0b19"),
                         "equal\x0b19: not a word here (`help` lists them)")
        # what Python takes for space is more than most take for it
        self.assertEqual(self.typed(v, "\x1c\x1fpatch \x1dreed\x1e")[0], ["patch 4"])
        self.assertEqual(self.typed(v, "equal 31\x1f1200.5\x1c")[0],
                         ["alloff", "tuning equal 31 1200.5", "base 48"])
        self.assertEqual(self.typed(v, "\x1fpanic\x1c")[0], ["alloff"])
        self.assertEqual(self.typed(v, "steps \x1c3\x1d\x1e5")[1][0].split(", ")[1], "custom 3 5")
        self.assertEqual(self.refused(v, "steps\x1c 3 5"),
                         "steps\x1c: not a word here (`help` lists them)")
        # only a space ends the first word
        self.assertEqual(self.refused(v, "panic\tnow"),
                         "panic\tnow: not a word here (`help` lists them)")
        self.assertEqual(self.refused(v, "Panic"), "Panic: not a word here (`help` lists them)")
        self.assertEqual(self.refused(v, "été 3"),
                         "été: not a word here (`help` lists them)")
        for text in ("panic now", "show all of it", "hub 3", "patches x", "pressure  on",
                     "pressure on ", "pressure On", "pressure on off", "layout  wicki ",
                     "layout wicki 7 2", "layout Wicki", "patch  tine  ep", "patch tine ep "):
            try:
                v.typed(text)
            except play.Failure:
                pass

    def test_patches_with_other_names(self):
        bank = ["BRASS 1", "  SPACED", "spaced", "3", "E.PIANO #1", "Café ", "straße"]
        with mock.patch.object(test_play.FakeSound, "patches", bank):
            v = self.voice()
            self.assertEqual(self.lines()[0], "patch 0")        # none of them is KEYS
            self.heard()
            self.assertEqual(self.typed(v, "patches"),
                             ([], ["0 BRASS 1  1 SPACED  2 spaced  3 3  4 E.PIANO #1  5 Café  "
                                   "6 straße"]))
            for text, n in (("spaced", 2), ("SPACED", 1), ("Spaced", 1), ("3", 3), ("4", 4),
                            ("e.piano #1", 4), ("CAFÉ", 5), ("STRASSE", 6), ("brass 1", 0),
                            ("03", 3), ("6", 6)):
                self.assertEqual(self.typed(v, "patch " + text)[0], ["patch %d" % n], text)
            self.assertEqual(self.typed(v, "patch 5")[1],
                             ["the sound: Café, match 1, pressure from each tile's `hi`"])
            for text in ("patch 7", "patch -1", "patch brass", "patch", "patch 1_0", "patch +3"):
                self.assertIn("there is BRASS 1, SPACED, spaced, 3, E.PIANO #1, Café, "
                              "straße", self.refused(v, text))
            for name, n in (("  SPACED", 1), ("spaced", 2), (" spaced ", 1), ("4", 4), ("3", 3)):
                self.voice("--patch", name, layout=None)
                self.assertEqual(self.lines()[0], "patch %d" % n)

    def test_a_patch_there_is_not(self):
        for name, said in (("nothing", "nothing"), ("14", "14"), ("", "without a name"),
                           ("  ", "without a name"), (" pipe ", "pipe")):
            with self.assertRaises(play.Failure) as failed:
                self.voice("--patch", name)
            self.assertEqual(str(failed.exception),
                             "no patch %s: there is %s" % (said, ", ".join(test_play.PATCHES)))
        for name, n in (("9", 9), ("bell", 9), (" Tine EP ", 0), ("0", 0), ("007", 7)):
            self.voice("--patch", name, layout=None)
            self.assertEqual(self.lines(), ["patch %d" % n, "match 1"])

    def test_the_least_and_the_most_of_a_tuning(self):
        v = self.started()
        for text, line in (("equal 1", "tuning equal 1 1200"), ("equal 1200", "tuning none"),
                           ("equal 12 1", "tuning equal 12 1"),
                           ("equal 12 12000", "tuning equal 12 12000"),
                           ("equal 256", "tuning equal 256 1200"), ("equal 257", "tuning none")):
            self.assertEqual(self.typed(v, text)[0], ["alloff", line, "base 48"], text)
        for text in ("equal 0", "equal 1201", "equal 12 0.999", "equal 12 12000.001"):
            self.assertIn("1 to 1200 steps", self.refused(v, text), text)
        # as many notes as the sound can be fitted to, and one more
        self.assertEqual(self.typed(v, "equal 256")[1],
                         ["plays 256 equal steps to 1200 cents, harmonic 82 150, from note 48 "
                          "(the tuning chosen here)"])
        self.assertEqual(self.typed(v, "equal 257")[1],
                         ["plays 257 equal steps to 1200 cents (more than the sound is fitted "
                          "to), harmonic 83 150, from note 48 (the tuning chosen here)"])

    def test_an_interval_exactly_between_two_steps(self):
        v = self.started()
        v.typed("layout fifths")                        # a fifth and an octave
        self.lines(), self.heard()
        # the octave is half a step, and one and a half: the higher of the two
        for text, steps in (("equal 1 2400", "0 1"), ("equal 1 800", "1 2"),
                            ("equal 3 2400", "1 2"), ("equal 5 2400", "1 3")):
            self.assertEqual(self.typed(v, text)[1][0].split(", ")[1], "fifths " + steps, text)

    def test_a_note_between_two_that_can_be_said(self):
        """Where a note's last digit hangs on the order its sum is made in."""
        v = self.started()
        for n, period, steps, note in ((3, "3663.005", 3, "84.6300"),
                                       (3, "982.005", 19, "110.1937"),
                                       (7, "1003.005", 35, "98.1503"),
                                       (7, "506.005", 21, "63.1801"),
                                       (13, "7569.005", 13, "123.6901"),
                                       (13, "8416.005", 5, "80.3692"),
                                       (19, "7653.005", 19, "124.5301"),
                                       (19, "2088.005", 27, "77.6716"),
                                       (31, "9249.005", 23, "116.6217"),
                                       (31, "5994.005", 11, "69.2691"),
                                       (53, "3635.005", 13, "56.9160"),
                                       (53, "5861.005", 11, "60.1643")):
            v.typed("equal %d %s" % (n, period))
            v.typed("steps %d 0" % steps)               # the sixth key is one of them up
            self.lines()
            self.assertEqual(self.down(0, 5), ["on 5 %s 90" % note], (n, period, steps))
            self.assertEqual(self.up(0, 5), ["off 5"])

    def test_settings_that_a_hub_does_not_say(self):
        self.voice(layout=None)
        self.lines()
        self.model.take_settings(["velcurve = 1"], "")
        self.assertEqual(self.heard(), ["plays 12 equal steps to 1200 cents, custom 4 7, from note "
                                        "48 (as the hub has it)"])
        self.assertEqual(self.lines(), ["alloff", "tuning equal 12 1200", "base 48"])
        self.model.take_tiles(test_play.TILES)
        self.assertEqual(self.down(0, 7), ["on 7 66.0000 90"])

    def test_how_it_begins_as_the_options_have_it(self):
        self.voice("--equal", "13", "--period", "1901.955", "--layout", "fifths", "--base", "59.5",
                   "--volume", "0.25", "--match", "0.75", "--press-from", "17", "--patch", "reed")
        self.assertEqual(self.lines(), ["patch 4", "volume 0.25", "match 0.75", "alloff",
                                        "tuning equal 13 1901.955", "base 59.5"])
        self.assertEqual(self.heard(), ["plays 13 equal steps to 1901.955 cents, fifths 5 8, from "
                                        "note 59.5 (the tuning, the layout, the base chosen "
                                        "here)"])
        self.down(0, 7)
        self.assertEqual(self.depth(0, 7, 136), ["press 7 0.5"])
        v = self.voice("--steps", "-3", "5", "--no-pressure", "--volume=-1.5e-3")
        self.assertEqual(self.lines()[:3], ["patch 5", "volume -0.0015", "match 1"])
        plays = ("plays 12 equal steps to 1200 cents, custom -3 5, from note 48 (the layout "
                 "chosen here)")
        self.assertEqual(self.heard(), [plays])
        self.assertEqual(self.typed(v, "show")[1],
                         [plays, "the sound: KEYS, match 1, volume -0.0015, pressure not told"])
        self.down(0, 7)
        self.assertEqual(self.depth(0, 7, 255), [])             # as it was asked

    def scale(self, name, data):
        """A scale file with this in it, to name in a typed line."""
        if not os.path.exists(play.SYNTHSIM):
            self.skipTest("the synth, which reads a scale for the script, is not built")
        if not hasattr(self, "where"):
            where = tempfile.TemporaryDirectory()
            self.addCleanup(where.cleanup)
            self.where = os.path.realpath(where.name)
        path = os.path.join(self.where, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def laid_out(self, v, name):
        """The steps of a named layout in the tuning that plays."""
        said = self.typed(v, "layout " + name)[1]
        return re.search(r", %s (-?\d+) (-?\d+), from note " % name, said[0]).groups()

    def test_a_scale_and_what_is_made_of_it(self):
        fifths = self.scale("fifths.scl", test_play.FIFTHS)
        v = self.started()
        self.assertEqual(self.typed(v, "scale " + fifths)[0],
                         ["alloff", "tuning scale " + fifths, "base 48"])
        self.assertEqual([self.laid_out(v, name) for name in play.LAYOUTS],
                         [("1", "1"), ("1", "0"), ("1", "0"), ("1", "2")])
        # 5, 6 and 9 steps from the first key: so many octaves, and a fifth for an odd one
        self.assertEqual(self.down(0, 7) + self.down(0, 3) + self.down(-1, 39, at=(-1, 0)),
                         ["on 7 79.0195 90", "on 3 84.0000 90", "on -1 103.0195 90"])
        v.state()
        self.assertEqual(self.lines(), ["patch 5", "match 1", "tuning scale " + fifths,
                                        "base 48"])
        # a step down is a fourth down: an octave less, and a fifth more
        self.assertEqual(self.typed(v, "steps -1 0")[0], ["alloff", "tuning scale " + fifths,
                                                          "base 48"])
        self.assertEqual(self.down(0, 7) + self.down(0, 10),
                         ["on 7 43.0196 90", "on 10 36.0000 90"])
        # the file again is nothing new, and what it says it is plays nothing
        plays = "plays fifths.scl (%s2 notes to 1200 cents), custom -1 0, from note 48 (the " \
                "tuning, the layout chosen here)"
        self.assertEqual(self.typed(v, "scale " + fifths), ([], [plays % "Fifths and octaves, "]))
        self.scale("fifths.scl", b"Another name\n2\n701.955\n1200.0")
        self.assertEqual(self.typed(v, "scale " + fifths), ([], [plays % "Another name, "]))
        self.scale("fifths.scl", b"\n2\n701.955\n1200.0")
        self.assertEqual(self.typed(v, "scale " + fifths), ([], [plays % ""]))
        # another file with the same notes is another scale, and so is this file with others
        more = self.scale("more.scl", test_play.FIFTHS)
        self.assertEqual(self.typed(v, "scale " + more)[0], ["alloff", "tuning scale " + more,
                                                             "base 48"])
        self.scale("more.scl", b"\n2\n701.956\n1200.0")
        self.assertEqual(self.typed(v, "scale " + more),
                         (["alloff", "tuning scale " + more, "base 48"],
                          [(plays % "").replace("fifths.scl", "more.scl")]))
        # a file that is no scale changes nothing
        said = self.typed(v, "show")[1]
        none = "the line that says how many notes there are is missing, or is no number"
        for name, data, why in (
                ("bad.scl", b"not a scale\n", "line 2 of it: " + none),
                ("bad.scl", b"", "line 1 of it: " + none),
                ("bad.scl", b"x\n1\n0.0", "line 3 of it: its last note is not above its first, or "
                 "a note is too far off"),
                ("bad.scl", test_play.FIFTHS + b"!" * (1 << 18), "it cannot be read, or is longer "
                 "than a scale file is")):
            path = self.scale(name, data)
            self.assertEqual(self.refused(v, "scale " + path), "%s: %s" % (path, why))
        long = self.scale("d" * 200 + "/" + "f" * 200 + ".scl", b"")
        self.assertEqual(self.refused(v, "scale " + long),
                         "%s: line 1 of it: %s" % (long[:300], none))
        self.assertEqual(self.typed(v, "show")[1], said)
        # and the hub's tuning is still there to go back to, and equal steps to choose
        self.assertEqual(self.typed(v, "hub"), (["alloff", "tuning equal 12 1200", "base 48"],
                                                [test_play.VoiceTest.AS_THE_HUB]))
        self.assertEqual(self.typed(v, "scale " + more)[1],
                         ["plays more.scl (2 notes to 1200 cents), harmonic 1 1, from note 48 (the "
                          "tuning chosen here)"])
        self.assertEqual(self.typed(v, "equal 19")[0], ["alloff", "tuning equal 19 1200",
                                                        "base 48"])

    def test_scales_whose_notes_lie_anywhere(self):
        v = self.started()
        # notes in no order, and further from the first than the period: steps 0, 1 and 2
        # are 0, 2500 and -1300 cents (test_play.py, test_a_scale, has the steps by hand)
        odd = self.scale("odd.scl", b"in no order\n3\n2500.\n-1300.\n1200.\n")
        self.assertEqual(self.typed(v, "scale " + odd)[1],
                         ["plays odd.scl (in no order, 3 notes to 1200 cents), harmonic -5 8, from "
                          "note 48 (the tuning chosen here)"])
        self.assertEqual([self.laid_out(v, name) for name in play.LAYOUTS],
                         [("-5", "8"), ("-31", "13"), ("8", "13"), ("8", "3")])
        # with `fifths 8 3`, the key beside the first is 1100 cents up, and the next 1200
        self.assertEqual(self.down(0, 5) + self.down(0, 1), ["on 5 59.0000 90", "on 1 60.0000 90"])
        # 400000 of their periods apart: no step of every period is gone through for these
        far = self.scale("far.scl", b"far apart\n3\n100000.\n-100000.\n0.5\n")
        self.typed(v, "scale " + far)
        # (386.5, 702 and 1200 cents are steps 602321, 604214 and 607202: 200773, 201404 and
        # 202400 periods above its third note)
        self.assertEqual([self.laid_out(v, name) for name in play.LAYOUTS],
                         [("602321", "604214"), ("-1199464", "601226"), ("604214", "601226"),
                          ("604214", "607202")])
        # one step of the layout is a fifth, and two are no note that there is
        self.assertEqual(self.down(0, 5) + self.down(0, 6), ["on 5 55.0200 90"])
        self.assertEqual(self.typed(v, "steps 3 0")[1],
                         ["plays far.scl (far apart, 3 notes to 0.5 cents), custom 3 0, from note "
                          "48 (the tuning, the layout chosen here)"])
        self.assertEqual(self.down(0, 6), ["on 6 48.0050 90"])
        # the least period there is, and the notes as far off as they may be
        least = self.scale("least.scl", b"\n256\n" + b"100000.\n-100000.\n" * 127
                           + b"99999.999\n0.01\n")
        self.typed(v, "scale " + least)
        # a fifth is 701.959 cents, 9929804 periods below the last note, and the octave is
        # 10120000 of them above a note of the lowest: of these, the one that counts highest
        self.assertEqual(self.laid_out(v, "fifths"), ("-2542029569", "2590720254"))
        self.assertEqual(self.down(0, 5), ["on 5 55.0196 90"])
        # what a scale says it is: 60 letters of it, and no space where they end
        cut = self.scale("cut.scl", b"  " + b"x" * 59 + b" " + b"y" * 10 + b"\n1\n2/1\n")
        self.assertEqual(self.typed(v, "scale " + cut)[1][0].split(", ")[0],
                         "plays cut.scl (" + "x" * 59)
        # as many notes as a scale has
        many = self.scale("many.scl", b"\n256\n" + b"".join(b"%d.125\n" % n for n in range(256)))
        self.assertEqual(self.typed(v, "scale " + many)[0], ["alloff", "tuning scale " + many,
                                                             "base 48"])
        # (two of its periods and its note 193, four of them and its note 180)
        self.assertEqual(self.laid_out(v, "fifths"), ("705", "1204"))

    def test_how_it_begins_with_a_scale(self):
        fifths = self.scale("my scales/fifths 1.scl", test_play.FIFTHS)
        v = self.voice("--scale", fifths, "--layout", "fifths", "--base", "60")
        self.assertEqual(self.lines(), ["patch 5", "match 1", "alloff", "tuning scale " + fifths,
                                        "base 60"])
        self.assertEqual(self.heard(), ["plays fifths 1.scl (Fifths and octaves, 2 notes to 1200 "
                                        "cents), fifths 1 2, from note 60 (the tuning, the layout, "
                                        "the base chosen here)"])
        self.assertEqual(self.down(0, 7), ["on 7 91.0195 90"])
        self.assertEqual(self.typed(v, "hub")[0], ["alloff", "tuning equal 12 1200", "base 48"])

    def test_scale_files_made_up(self):
        """Files that are scales or nearly, each typed to the two voices
        and played a little."""
        r = random.Random(1213)
        v = self.started()
        count = collections.Counter()
        for _ in range(400):
            path = self.scale(r.choice(("a.scl", "b.scl", "deep/in/c.scl")), scale_made_up(r))
            try:
                count["retold"] += bool(self.typed(v, "scale " + path)[0])
                count["taken"] += 1
            except play.Failure:
                count["refused"] += 1
            # what is typed then is done to whichever scale was last taken
            text = r.choice(["layout " + name for name in play.LAYOUTS]
                            + ["steps %d %d" % (r.randint(-9, 9), r.randint(-9, 9)), "hub", "show",
                               "base %d" % r.randint(20, 100), "equal %d" % r.randint(1, 60)])
            if r.random() < 0.7:
                v.typed(text)
            self.lines()
            for _ in range(r.randrange(4)):
                tile, key = r.choice((0, 1, 2)), r.randrange(40)
                count["sounded"] += bool(self.down(tile, key))
                if r.random() < 0.8:
                    self.up(tile, key)
        for what, least in (("taken", 150), ("refused", 80), ("retold", 120), ("sounded", 100)):
            self.assertGreater(count[what], least, count)

    def test_whatever_is_played_and_typed(self):
        """Twenty thousand things that happen, in an order nobody would
        play them in."""
        r = random.Random(8137)
        v = self.started()
        numbers = ["0", "1", "-1", "2", "0.5", "5", "7", "12", "13", "19", "31", "53", "60", "100",
                   "254", "255", "300", "1200", "1201", "1901.955", "12000", "1e3", "1_0", ".5",
                   "5.", "+7", "-0", "1e400", "nan", "inf", "x", "0.0625", "1e-7", "-1e-7", "0x10",
                   "99999999999999999999", "-501", "500", "0.999999", "0.9999995", "47.8"]
        names = ["pipes", "KEYS", "tine ep", "swell", "bell", "nothing", "on", "off", "harmonic",
                 "janko", "wicki", "fifths", "sideways"]
        first = ["patch", "match", "volume", "pressure", "equal", "layout", "steps", "base",
                 "hub", "panic", "show", "patches", "nonsense", ""]
        layouts = ["harmonic 4 7", "custom 3 5", "", "  ", "wicki", "janko 1 2", "odd name 1 2",
                   "fifths 7 12"]
        near = ["at %d,%d" % (u, w) for u in range(-2, 3) for w in range(-2, 3)]
        far = ["at %d,%d" % (u, w) for u in (-1000, -30, 30, 1000) for w in (-1000, 0, 1000)]

        def a_number():
            how = r.randrange(6)
            if how == 0:
                return r.choice(numbers)
            if how == 1:
                return "%d" % r.randint(-20, 300)
            if how == 2:
                return repr(r.uniform(-600, 600))
            if how == 3:
                return "%.3f" % r.uniform(0, 1.2)
            if how == 4:
                return "%d" % r.randint(1, 60)
            return "%r" % (r.randint(-64, 64) / 64.0)

        def setting(name, usual, lo, hi, least, most):
            how = r.random()
            if how < 0.5:
                return {}
            return {name: r.randint(lo, hi) if how < 0.9 else r.randint(least, most)}

        last = (0, 0)
        for _ in range(20000):
            what = r.random()
            if what < 0.2:
                words = [r.choice(first)] + [r.choice(names) if r.random() < 0.2 else a_number()
                                             for _ in range(r.choice((0, 1, 1, 1, 2, 2, 3)))]
                try:
                    v.typed(r.choice((" ", "  ", "\t")).join(words))
                except play.Failure:
                    pass
            elif what < 0.22:
                v.typed("hub")                          # the keyboard's own again
            elif what < 0.24:
                v.typed(r.choice(("pressure on", "pressure off", "pressure %d" % r.randrange(255),
                                  "patch %d" % r.randrange(10), "panic",
                                  "patch " + r.choice(test_play.PATCHES).lower())))
            elif what < 0.55:
                last = (r.choice((0, 0, 0, 1, 1, 2, 2, 3, 4)), r.randrange(40))
                place = ""
                if r.random() >= 0.1:
                    place = " " + r.choice(near if r.random() < 0.9 else far)
                self.model.stream("ev %d %d on %d -1 %d%s" % (last + (
                    r.randint(1, 20000), r.randint(1, 127), place)))
            elif what < 0.75:
                self.model.stream("ev %d %d off %d -1" % (r.randrange(5), r.randrange(40),
                                                          r.randint(1, 20000)))
            elif what < 0.9:                            # often the key that went down last
                tile, key = last if r.random() < 0.6 else (r.randrange(5), -1)
                self.model.stream("depth %d %s" % (tile, " ".join(
                    "%d %d" % (key if n == 0 and key >= 0 else r.randrange(40), r.randint(0, 255))
                    for n in range(r.randint(1, 6)))))
            elif what < 0.94:
                changed = {}
                for args in (("base", 48, 30, 70, -700, 700), ("tune", 0, -100, 100, -100, 100),
                             ("divisions", 12, 5, 53, 0, 1210),
                             ("period", 1200, 600, 1902, 0, 12010),
                             ("stepa", 4, -9, 9, -1300, 1300), ("stepb", 7, -9, 9, -1300, 1300)):
                    changed.update(setting(*args))
                self.model.take_settings(test_play.get(**changed), r.choice(layouts))
            elif what < 0.97:
                self.model.take_tiles(["%d %08x %s fw 0003"
                                       % (n, 0x1000 + n + 16 * r.randrange(2),
                                          "unplaced" if r.random() < 0.1
                                          else r.choice(near if r.random() < 0.9 else far))
                                       for n in range(4) if r.random() < 0.95])
            elif what < 0.98:
                v.his({n: r.randint(0, 1100) for n in range(4) if r.random() < 0.7})
            elif what < 0.99:
                self.model.take_info(r.randrange(4), ["heard 3 ms ago, %d keys down"
                                                      % r.randrange(2)])
            elif what < 0.997:
                v.state()
            else:
                self.model.offline("the hub's serial port has gone")
        # that keys did sound all the while, and were pressed, and let go
        told = self.lines()
        count = {begins: len([line for line in told if line.startswith(begins)])
                 for begins in ("on ", "press ", "off ", "alloff", "tuning equal ", "tuning none",
                                "base ", "patch ", "volume ", "match ")}
        count["notes"] = len(set(line.split()[2] for line in told if line.startswith("on ")))
        count["velocities"] = len(set(line.split()[3] for line in told if line.startswith("on ")))
        count["pressures"] = len(set(line.split()[2] for line in told if line.startswith("press ")))
        count["said"] = len(self.heard())
        for what, least in (("on ", 1500), ("press ", 300), ("off ", 250), ("alloff", 700),
                            ("tuning equal ", 500), ("tuning none", 50), ("base ", 600),
                            ("patch ", 100), ("volume ", 30), ("match ", 8), ("notes", 1200),
                            ("velocities", 126), ("pressures", 200), ("said", 1500)):
            self.assertGreater(count[what], least, what)


class VoiceAlone(unittest.TestCase):
    """What pianotool's voice has that the script's has not: its own
    `help`, and the names of the patches it is built with."""

    def setUp(self):
        if not os.path.exists(PIANOTOOL):
            raise unittest.SkipTest("pianotool is not built (`make pianotool` builds it)")
        self.rust = Asked()
        self.addCleanup(self.rust.end)

    def test_how_it_begins(self):
        self.assertEqual(json.loads(self.rust.first),
                         {"gave": None, "told": ["patch 5", "match 1"], "said": []})

    def test_the_help(self):
        # the script's, less the two words that are the script's alone
        ours = [line for line in play.HELP.splitlines() if line.split()[0] not in ("scale", "quit")]
        self.assertEqual(len(ours), len(play.HELP.splitlines()) - 2)
        self.assertEqual(self.rust.typed("help"), {"gave": None, "told": [],
                                                   "said": ["\n".join(ours)]})
        self.assertEqual(self.rust.typed("quit"), {"gave": "quit: not a word here (`help` lists "
                                                   "them)", "told": [], "said": []})
        # a scale is a file that the page sends, and no line holds one
        for text in ("scale", "scale x.scl", " scale  /dev/null "):
            self.assertEqual(self.rust.typed(text),
                             {"gave": "scale: a file is not named in a line here: the page's Sound "
                              "tab has a button that chooses one", "told": [], "said": []})
        # and every word of it is a word
        words = set(re.findall(r"(?m)^([a-z]+)", "\n".join(ours))) | {"patches"}
        self.assertEqual(len(words), 12)
        for word in sorted(words):
            self.assertNotIn("not a word here", self.rust.typed(word)["gave"] or "", word)

    def test_the_patches_it_is_built_with(self):
        if not os.path.exists(play.SYNTHSIM):
            self.skipTest("the synth is not built")
        listed = subprocess.run([play.SYNTHSIM, "-l"], capture_output=True, check=True,
                                timeout=10).stdout.decode().splitlines()
        self.assertEqual([line.split(" ", 1)[1] for line in listed], test_play.PATCHES)
        self.assertEqual(self.rust.typed("patches")["said"],
                         ["  ".join(line.strip() for line in listed)])
        for n, name in enumerate(test_play.PATCHES):
            self.assertEqual(self.rust.typed("patch " + name.lower())["told"], ["patch %d" % n])


# ---------------------------------------------------------------------------
# Scala scale files


# What a note's line may be, and what it may not.
PITCHES = (
    "701.955", " 701.955", "701.955 cents", "1200.0", "1200.", ".5", "0.5", "-12.5", "+3.25",
    "-.5", "100.0\tC", "\t386.3137", "701.9550008654", "3/2", " 3/2", "3/2 fifth", "2/1", "2",
    " 2 ",
    "81/64", "1/3", "2/3", "1/1", "1", "4294967296/4294967295", "1000000/1", "3 /2", "3/ 2",
    "3/2/2", "3/2.5", "3/-2", "0", "0/1", "1/0", "-3/2", "+2", "+2/1", "1e3", "1.5e3", "abc", "",
    "  ", ".", "-.", "+.", "-", "+", "/", "/2", "1.5/2", "2/1.", "2//1", "7/4!", "5/4\x00", "2\x00",
    "100000.0", "100000.01", "-100000.0", "-100000.01", "99999.9999", "0.0", "-0.0", "-0.0001",
    # halves of a thousandth that a float holds as they are, and what is next to one
    "0.0625", "0.1875", "0.3125", "0.4375", "1200.0625", "1200.1875", "-0.0625", "-700.1875",
    "0.0005", "0.0015", "1200.0005", "1200.00049999", "0.06250001", "0.06249999",
    "9" * 400, "9" * 400 + "/" + "9" * 400, "2/" + "9" * 400, "9" * 400 + ".5", "1." + "9" * 400,
    "0." + "0" * 17 + "9", "0." + "0" * 18 + "9", "1200." + "123456789" * 4,
)
PERIODS = ("1200.0", "2/1", "2", "1200.", "1901.955", "3/1", "0.01", "100000.0", " 2/1 octave")
COUNTS = ("%d", "%d", "%d", " %d", "%d ", "\t%d\t", "%d notes", "0%d", "%d\ta dozen or so")
NO_COUNTS = ("", " ", "x", "%dx", "-%d", "+%d", "%d.0", "%d/1", "0", "00", "257", "256", "1000",
             "1" * 30, "9" * 400, "%d\x00")
WHATS = ("A scale", "", "  \tspaced out \t ", "café ♯, and \U0001d11e", "x" * 198,
         "x" * 199, "x" * 200, " " + "y" * 250 + " ", "5", " !no comment", "\x01\x7f a tab\there",
         "12 notes")
SCALE_WHYS = ("the line that says how many notes there are is missing, or is no number",
              "it has no note but the first", "it has more notes than are taken (256)",
              "a line that should be a note's pitch is not one",
              "it ends before the last of its notes",
              "its last note is not above its first, or a note is too far off")


def scale_made_up(r):
    """The bytes of a file that is a scale, or nearly one."""
    end = r.choice(("\n", "\n", "\n", "\r\n", "\r"))
    lines = []

    def comments():
        while r.random() < 0.25:
            lines.append(r.choice(("!", "! a comment", "!\t", "!5", "! 3/2", "!!")))

    def pitch():
        kind = r.random()
        if kind < 0.3:
            return r.choice(PITCHES)
        if kind < 0.6:
            return "%.*f" % (r.randint(1, 25), r.uniform(-200.0, 2500.0))
        if kind < 0.9:
            return "%d/%d" % (r.randint(1, 4000), r.randint(1, 4000))
        return "%d/%d" % (r.randrange(10 ** r.randint(1, 60)),
                          r.randrange(1, 10 ** r.randint(1, 60)))

    comments()
    lines.append(r.choice(WHATS))
    comments()
    n = r.choice((1, 2, 3, 5, 7, 12, 31, 255, 256) if r.random() < 0.05 else (1, 2, 3, 5, 7, 12))
    lines.append(r.choice(COUNTS if r.random() < 0.93 else NO_COUNTS).replace("%d", str(n)))
    for at in range(n if r.random() < 0.92 else r.randint(0, n + 2)):
        comments()
        lines.append(r.choice(PERIODS) if at == n - 1 and r.random() < 0.8 else pitch())
    while r.random() < 0.2:
        lines.append(r.choice(("", "junk", "3/2", "!", "1200.0")))
    data = (end.join(lines) + end * (r.random() < 0.8)).encode()
    if r.random() < 0.1:
        data = b"\xef\xbb\xbf" + data
    if r.random() < 0.12 and data:      # and one that has come to harm
        at = r.randrange(len(data))
        odd = r.choice((b"\r", b"\n", b" ", b"\x00", b"/", b"."))
        data = r.choice((data[:at], data[:at] + data[at + 1:], data[:at] + odd + data[at:],
                         data[:at] + bytes([r.randrange(256)]) + data[at + 1:]))
    return data


class ScaleFiles(unittest.TestCase):
    """pianotool's reader of Scala scale files (pianotool/src/scale.rs)
    beside the synth's, which is the one tools/play.py asks (`synthsim
    -t`). The same files are scales to both, with the same notes to the
    thousandth of a cent, and the others are refused in the same words."""

    def setUp(self):
        if not os.path.exists(PIANOTOOL):
            raise unittest.SkipTest("pianotool is not built (`make pianotool` builds it)")
        if not os.path.exists(play.SYNTHSIM):
            raise unittest.SkipTest("the synth is not built")
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.path = os.path.join(self.dir.name, "a scale.scl")
        self.rust = subprocess.Popen([PIANOTOOL, "--served", "scale"], stdin=subprocess.PIPE,
                                     stdout=subprocess.PIPE)
        self.addCleanup(end_model, self.rust)

    def ours(self, name, data):
        self.rust.stdin.write(("%s %s\n" % (hexed(name), data.hex() or "-")).encode())
        self.rust.stdin.flush()
        return json.loads(self.rust.stdout.readline())

    def theirs(self, path):
        done = subprocess.run([play.SYNTHSIM, "-t", path], stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
        return (done.returncode, done.stdout.decode("utf-8", "replace"),
                done.stderr.decode("utf-8", "replace"))

    def both(self, data, path=None):
        """A file of these bytes, read by both: what pianotool's reader made
        of it, which is what `synthsim -t` did."""
        path = path or self.path
        with open(path, "wb") as f:
            f.write(data)
        return self.agreed(path, data, self.theirs(path))

    def agreed(self, path, data, theirs):
        got = self.ours(path, data)
        if "refused" in got:
            self.assertEqual(theirs, (1, "", "synthsim: %s\n" % got["refused"]), data[:300])
            self.assertEqual(list(got), ["refused"])
        else:
            cents = got["cents"]
            told = "%s\n%d notes to a period of %s cents\n" % (got["what"], len(cents), cents[-1])
            told += "".join("%4d  %10s\n" % (n + 1, c) for n, c in enumerate(cents))
            self.assertEqual(theirs, (0, told, ""), data[:300])
            self.assertEqual(list(got), ["what", "cents"])
        return got

    def refused(self, data, line, why):
        said = "%s: line %d of it: %s" % (self.path, line, why)
        self.assertEqual(self.both(data), {"refused": said}, data[:300])

    def test_what_a_file_holds(self):
        self.assertEqual(self.both(test_play.FIFTHS),
                         {"what": "Fifths and octaves", "cents": ["701.955", "1200.000"]})
        # what the scale is, in the letters that every terminal has
        dressed = (b"\xef\xbb\xbf! x.scl\r\n \t Caf\xc3\xa9\t\x01~ \r\n! \r\n3 notes\r\n"
                   b" 5/4 E\r\n-50.\r\n!\r\n\t1200.0005 cents\r\nand what not\r\n")
        self.assertEqual(self.both(dressed),
                         {"what": "Caf????~", "cents": ["386.314", "-50.000", "1200.000"]})
        # lines that end as an old Mac's did, and no end to the last
        self.assertEqual(self.both(b"\r1\r81/80"), {"what": "", "cents": ["21.506"]})
        # of what the scale is, as much as the synth keeps
        self.assertEqual(self.both(b" " + b"x" * 250 + b"\n1\n2\n"), {"what": "x" * 199,
                                                                    "cents": ["1200.000"]})
        most = self.both(b"The most\n256\n" + b"".join(b" %d.5\n" % n for n in range(1, 257)))
        self.assertEqual(most["cents"], ["%d.500" % n for n in range(1, 257)])
        # a thousandth is rounded as the synth's printf rounds it: a half goes to the even one
        halves = b"Halves\n6\n0.0625\n0.1875\n-0.0625\n-0.0001\n-0.0\n1200.1875\n"
        self.assertEqual(self.both(halves)["cents"],
                         ["0.062", "0.188", "-0.062", "-0.000", "0.000", "1200.188"])

    def test_what_is_wrong_with_one(self):
        no_count, no_notes, too_many, bad_pitch, too_short, bad_notes = SCALE_WHYS
        for data, line, why in ((b"", 1, no_count), (b"! only this\n", 2, no_count),
                                (b"No count\n", 2, no_count), (b"x\n!\n!\ntwo\n9/8\n", 4, no_count),
                                (b"x\n-2\n", 2, no_count), (b"x\n2.0\n", 2, no_count),
                                (b"x\n0\n", 2, no_notes), (b"x\n 000 \n2/1\n", 2, no_notes),
                                (b"x\n257\n", 2, too_many),
                                (b"x\n" + b"9" * 400 + b"\n", 2, too_many),
                                (b"x\n 2\n 9/8\n two\n", 4, bad_pitch),
                                (b"x\n2\n\n2/1\n", 3, bad_pitch),
                                (b"x\n1\n3 /2\n", 3, bad_pitch), (b"x\n1\n-2/1\n", 3, bad_pitch),
                                (b"x\n1\n0\n", 3, bad_pitch), (b"x\n1\n.\n", 3, bad_pitch),
                                (b"x\n1\n2/1/1\n", 3, bad_pitch), (b"x\n1\n2/1.0\n", 3, bad_pitch),
                                (b"x\n 3\n 9/8\n 2/1\n", 5, too_short), (b"x\n1", 3, too_short),
                                (b"x\n2\n!\n!\r\n9/8\r!", 7, too_short),
                                (b"x\n 2\n 9/8\n 1/2\n", 4, bad_notes),
                                (b"x\n1\n0.0\n", 3, bad_notes), (b"x\n1\n1/1\n", 3, bad_notes),
                                (b"x\n1\n0.009\n!\n", 3, bad_notes),
                                (b"x\n2\n100000.01\n2/1\n", 4, bad_notes),
                                (b"x\n2\n-100000.01\n2/1\n! and\nmore\n", 4, bad_notes),
                                (b"x\n1\n" + b"9" * 400 + b"\n", 3, bad_notes),
                                (b"x\n1\n" + b"9" * 400 + b"/" + b"9" * 400 + b"\n", 3, bad_notes)):
            self.refused(data, line, why)
        # the least and the most that a period and a note may be
        self.assertEqual(self.both(b"x\n2\n-100000.0\n0.01\n")["cents"], ["-100000.000", "0.010"])
        self.assertEqual(self.both(b"x\n2\n100000.0\n100000.0\n")["cents"], ["100000.000"] * 2)

    def test_a_file_that_is_too_long(self):
        scale = b"As long as one may be\n1\n2/1\n"
        longest = scale + b"!" * ((1 << 18) - len(scale))
        self.assertEqual(self.both(longest),
                         {"what": "As long as one may be", "cents": ["1200.000"]})
        self.assertEqual(self.both(longest + b"!"), {
            "refused": "%s: it cannot be read, or is longer than a scale file is" % self.path})
        # and it is not read to see what else is wrong with it
        self.assertEqual(self.both(b"x\n0\n" + b"!" * (1 << 18)), {
            "refused": "%s: it cannot be read, or is longer than a scale file is" % self.path})

    def test_a_long_name(self):
        """Of a file's name the synth says 300 bytes, wherever in a letter
        that may end."""
        seen = set()
        for letter in ("é", "♯", "\U0001d11e", "e"):
            for shift in range(4):
                deep = os.path.join(self.dir.name, "d" * (200 + shift))
                os.makedirs(deep, exist_ok=True)
                path = os.path.join(deep, letter * (200 // len(letter.encode())) + ".scl")
                self.assertGreater(len(path.encode()), 400)
                why = self.both(b"x\n0\n", path)["refused"]
                self.assertTrue(why.endswith(": line 2 of it: it has no note but the first"), why)
                seen.add(why.count("�"))
                self.assertTrue(path.startswith(why.partition(":")[0].rstrip("�")), why)
                self.assertEqual(self.both(b"x\n1\n2\n", path), {"what": "x", "cents": ["1200.000"]})
        self.assertEqual(seen, {0, 1})          # ended in a letter, and between two
        # a name that is no path, as a page gives one
        self.assertEqual(self.ours("slendro.scl", b"x\n1\nno\n"), {
            "refused": "slendro.scl: line 3 of it: a line that should be a note's pitch is not one"})
        self.assertEqual(self.ours("", b""), {"refused": ": line 1 of it: " + SCALE_WHYS[0]})

    def test_files_made_up(self):
        r = random.Random(1213)
        files = [(os.path.join(self.dir.name, "%d.scl" % at), scale_made_up(r)) for at in range(6000)]
        for path, data in files:
            with open(path, "wb") as f:
                f.write(data)
        with concurrent.futures.ThreadPoolExecutor(16) as pool:     # the synth starts slowly
            theirs = list(pool.map(self.theirs, [path for path, _ in files]))
        good, whys = 0, {}
        for (path, data), said in zip(files, theirs):
            got = self.agreed(path, data, said)
            if "refused" in got:
                why = got["refused"].rpartition(" of it: ")[2]
                whys[why] = whys.get(why, 0) + 1
            else:
                good += 1
        # every kind of file was among them, and often
        self.assertGreater(good, 2000)
        self.assertEqual(sorted(whys), sorted(SCALE_WHYS))
        self.assertGreater(min(whys.values()), 40, whys)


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

        code, out, err = run("polish")
        self.assertEqual((code, out), (2, ""))
        self.assertIn("pianotool: error: no command is called 'polish'", err)
        # no command is the page, with the options of the script that shows it
        code, out, err = run("--help")
        self.assertEqual((code, err), (0, ""))
        self.assertTrue(out.startswith("usage: pianotool [-h] [--port PORT]"), out)
        self.assertIn("\n       pianotool COMMAND [-h] ...\n", out)
        for line in out.splitlines():
            self.assertLessEqual(len(line), 80, line)
        with contextlib.redirect_stdout(io.StringIO()) as theirs, self.assertRaises(SystemExit):
            monitor.parse(["--help"])
        # and one more, for the scales its page has to choose from (`Scales`)
        options, _, commands = out.partition("\nThe commands, for a terminal:\n")
        self.assertEqual(sorted(set(re.findall(r"--[a-z][-a-z]*", options))),
                         sorted(set(re.findall(r"--[a-z][-a-z]*", theirs.getvalue()))
                                | {"--scales"}))
        code, out, err = run("--scales")
        self.assertEqual((code, out), (2, ""))
        self.assertTrue(err.endswith("pianotool: error: argument --scales: expected one "
                                     "argument\n"), err)
        # a directory that is none ends it before there is a page, or a hub is looked for
        missing = os.path.join(HERE, "no", "such")
        self.assertEqual(run("--scales", missing, "--port", os.path.join(HERE, "no", "port")),
                         (1, "error: %s: No such file or directory\n" % missing, ""))
        self.assertEqual(run("--scales", os.path.join(HERE, "..", "pianotool", "src")),
                         (1, "error: %s: there is no scale file (.scl) in it\n"
                          % os.path.join(HERE, "..", "pianotool", "src"), ""))
        self.assertEqual(re.findall(r"(?m)^  (\w+) ", commands),
                         ["flash", "update", "hub", "console"])
        code, out, err = run("--polish")
        self.assertEqual((code, out), (2, ""))
        self.assertTrue(err.endswith("pianotool: error: unrecognized arguments: --polish\n"), err)
        code, out, err = run("--http-port", "65536")
        self.assertEqual((code, out), (2, ""))
        self.assertIn("--http-port", err)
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
        for argv in (["--raw"], ["--raw", "--check"]):
            code, out, err = run("flash", *argv)
            self.assertEqual((code, out), (2, ""))
            self.assertTrue(err.endswith("\npianotool flash: error: --raw goes with a file\n"), err)
        code, out, err = run("flash", "--raw", "--blank", "x.bin")
        self.assertEqual((code, out), (2, ""))
        self.assertTrue(err.endswith(
            "\npianotool flash: error: --blank needs a factory file, with the bootloader in it: "
            "--raw does not go with it\n"), err)
        # the hub's first program has no script: its own tests are test_dfu's
        code, out, err = run("hub", "--help")
        self.assertEqual((code, err), (0, ""))
        self.assertTrue(out.startswith(test_dfu.USAGE + "\nThe hub's first program, over USB"),
                        out)
        for line in out.splitlines():
            self.assertLessEqual(len(line), 80, line)
        code, out, err = run("hub", "--polish")
        self.assertEqual((code, out), (2, ""))
        self.assertEqual(err, test_dfu.USAGE
                         + "pianotool hub: error: unrecognized arguments: --polish\n")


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


def screen(printed):
    """What a terminal shows of that in the end: a carriage return goes
    back to the start of the line, and what comes then is written over what
    is there."""
    lines = []
    for printed_line in printed.split("\n"):
        line = ""
        for piece in printed_line.split("\r"):
            line = piece + line[len(piece):]
        lines.append(line.rstrip(" "))
    return "\n".join(lines)


class RealTime:
    """A test case of the scripts' whose world keeps this computer's time
    while the program runs, started as a person starts it."""

    def launch(self, *argv, terminal=False):
        """Start it. `terminal`: what it prints goes to a terminal (a
        pseudo one), as it does for a person, and not into a pipe."""
        self.mark = len(self.world.typed_lines)
        self.bridge = Bridge(self.world, self.dir.name)
        self.terminal = None
        out = subprocess.PIPE
        if terminal:
            import tty
            self.terminal, out = open_pty()
            self.addCleanup(close, self.terminal)
            tty.setraw(out)             # what is printed, byte for byte
        self.child = subprocess.Popen([PIANOTOOL] + list(argv) + ["--port", self.bridge.name],
                                      stdin=subprocess.DEVNULL, stdout=out,
                                      stderr=subprocess.STDOUT)
        self.addCleanup(end, self.child)
        if terminal:
            os.close(out)
        self.printed = self.terminal if terminal else self.child.stdout.fileno()

    def finish(self, seconds=120):
        """The exit code; what the program printed is in self.out. With a
        terminal that is what the terminal shows at the end, and self.shown
        is all that was printed."""
        out = b""
        end = time.monotonic() + seconds
        while True:                     # until it has closed what it prints to
            piece = take(self.printed, 65536, 0.2)
            out += piece
            if not piece and self.child.poll() is not None:
                break
            if time.monotonic() > end:
                self.child.kill()
                out += b"\n(killed: it did not end)"
                break
        self.child.wait()
        self.bridge.end()
        self.shown = out.decode()
        self.out = screen(self.shown) if self.terminal is not None else self.shown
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
        w = self.start()
        new = self.build(test_update.NEW)
        self.assertEqual(self.run_tool("update", "--build", new.dir), 0, self.out)
        self.check_runs(0, new.tile[1])
        self.check_runs("h", new.hub[1])
        self.assertTrue(self.out.endswith("done: 1 tile now runs version 0102 and the hub now "
                                          "runs version 0102\n"), self.out)
        self.assertEqual(self.typed("reboot"), ["reboot hub"])
        self.check_console()
        self.assertNotIn("\r", self.out)        # into a pipe: lines, and no more
        self.assertNotRegex(self.out, r"\d+ of \d+ bytes")

    def test_on_a_terminal(self):
        w = self.start()
        new = self.build(test_update.NEW)
        self.launch("update", "--build", new.dir, terminal=True)
        self.assertEqual(self.finish(), 0, self.out)
        self.check_runs(0, new.tile[1])
        self.check_runs("h", new.hub[1])
        # how far it is, on one line that is written over and over
        for who in ("tile " + w.ids[0], "the hub"):
            under_way = re.findall(r"\r%s: (\d+) of \d+ bytes *(?=\r)" % who, self.shown)
            self.assertGreater(len(under_way), 5, self.shown)
            self.assertEqual(under_way, sorted(under_way, key=int))
        # and nothing of that is left when the next line comes
        self.assertNotRegex(self.out, r"\d+ of \d+ bytes")
        lines = self.out.splitlines()
        self.assertEqual([line.split(" ")[0] for line in lines],
                         ["hub:", "the", "the", "tile", "the", "sending", "sending",
                          "restarting", "the", "done:"], self.out)
        self.assertEqual(lines[-1], "done: 1 tile now runs version 0102 and the hub now runs "
                         "version 0102")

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


# ---------------------------------------------------------------------------
# The monitor: the talk with the hub, and the page's server


class Parts:
    """One `pianotool --served parts`: the program's feed with its model,
    and what a test makes around them. The test calls; while a call runs,
    this is the program's port and clock."""

    made = []           # the ones of the test that is running

    def __init__(self):
        if not os.path.exists(PIANOTOOL):
            raise unittest.SkipTest("pianotool is not built (`make pianotool` builds it)")
        self.errors = tempfile.TemporaryFile()
        self.child = subprocess.Popen([PIANOTOOL, "--served", "parts"], stdin=subprocess.PIPE,
                                      stdout=subprocess.PIPE, stderr=self.errors)
        self.lock = threading.RLock()
        self.port = None                    # a session's
        self.out = io.StringIO()
        self.stop = never
        Parts.made.append(self)

    def end(self):
        self.child.kill()
        self.child.wait()
        self.child.stdin.close()
        self.child.stdout.close()
        self.errors.seek(0)
        said = self.errors.read().decode("utf-8", "replace")
        self.errors.close()
        if said:
            sys.stderr.write(said)

    def call(self, *words):
        with self.lock:
            # what it asks before it takes a call: the time, when it starts
            serve(self.child, None, None, self.out, None, never, ends=("next",))
            self.child.stdin.write(("data %s %r\n" % (" ".join(words).encode().hex(),
                                                      flash_tile.now())).encode())
            self.child.stdin.flush()
            word, rest = serve(self.child, None, None, self.out, None, self.stop,
                               ends=("done", "raise"), port=self.port)
        if word == "done":
            return json.loads(text_of(rest))
        kind, *more = rest.split(" ")
        if kind == "failure":
            raise flash_tile.Failure(text_of(more[0]))
        if kind == "noanswer":
            raise flash_tile.NoAnswer()
        if kind == "hub":
            raise flash_tile.HubError(text_of(more[0]), json.loads(text_of(more[1])))
        if kind == "stop":
            raise KeyboardInterrupt
        if kind == "eof":
            raise EOFError
        if kind == "os":
            raise OSError(text_of(more[0]))
        raise AssertionError("pianotool raised %r" % rest)

    def model(self, name, *given):
        """A call of the model's, as `--served model` has them."""
        return self.call(name, *[(one.encode().hex() or "-") if isinstance(one, str)
                                 else repr(one) for one in given])


def never():
    return False


class RemoteModel:
    """What a test does with monitor.Model, done to the program's."""

    def __init__(self):
        self.parts = Parts()

    def state(self):
        return self.parts.call("state")

    def stream(self, text):
        self.parts.model("stream", text)

    def changes(self):
        return self.parts.call("changes")

    def take_tiles(self, lines):
        return self.parts.model("tiles", *lines)


class RemoteListener:
    """monitor.Listener, and its queue."""

    def __init__(self, parts, number):
        self.parts = parts
        self.number = str(number)
        self.queue = self

    def get_nowait(self):
        got = self.parts.call("get", self.number)
        if got is None:
            raise queue.Empty
        return got["got"]

    def empty(self):
        return self.parts.call("waiting", self.number) == 0

    @property
    def dead(self):
        return self.parts.call("dead", self.number)


class RemoteFeed:
    def __init__(self, model):
        self.model = model
        self.parts = model.parts
        self.joined = []

    def join(self):
        one = RemoteListener(self.parts, self.parts.call("join"))
        self.joined.append(one)
        return one

    def leave(self, one):
        self.parts.call("leave", one.number)

    def publish(self, message):
        self.parts.call("publish", packed(message).encode().hex())

    def close(self):
        self.parts.call("close")

    @property
    def listeners(self):
        return [self.joined[n] for n in self.parts.call("listeners")]


class RemoteSession:
    def __init__(self, port, model, feed, out, keep_posmode=False, sound=False):
        self.parts = model.parts
        self.parts.port = port
        self.parts.out = out.stream
        self.parts.call("session", "1" if keep_posmode else "0", "1" if sound else "0")

    def begin(self):
        return self.parts.call("begin")

    def listen(self, seconds, stop):
        self.parts.stop = stop
        try:
            self.parts.call("listen", repr(seconds))
        finally:
            self.parts.stop = never

    def round(self):
        self.parts.call("round")

    def end(self):
        self.parts.call("end")

    def ask(self, command):
        return self.parts.call("ask", command.encode().hex())

    @property
    def was(self):
        return self.parts.call("was")


class RemoteServer:
    """What monitor.serve gives, as far as the tests use it."""

    def __init__(self, parts, number, port):
        self.parts = parts
        self.number = str(number)
        self.server_address = ("127.0.0.1", port)

    def shutdown(self):
        if self.number is not None:
            self.parts.call("unserve", self.number)
            self.number = None

    def server_close(self):
        pass


def remote_serve(feed, port):
    gave = feed.parts.call("serve", str(port))
    return RemoteServer(feed.parts, gave["id"], gave["port"])


class ServedMonitor:
    """A test case of the monitor's, with the program for the script: its
    main, and the pieces that the tests take by themselves."""

    def setUp(self):
        Parts.made = []
        self.addCleanup(self.end_parts)
        for name, ours in (("main", served("monitor", monitor.main)), ("Model", RemoteModel),
                           ("Feed", RemoteFeed), ("Session", RemoteSession),
                           ("serve", remote_serve)):
            patch = mock.patch.object(monitor, name, ours)
            patch.start()
            self.addCleanup(patch.stop)
        super().setUp()

    def end_parts(self):
        for one in Parts.made:
            one.end()
        Parts.made = []


class Sounds(test_monitor.Events):
    """A page's connection to /sound."""

    def __init__(self, port, host=None):
        self.conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        self.conn.request("GET", "/sound", headers={"Host": host} if host else {})
        self.answer = self.conn.getresponse()

    def lines(self, last):
        """The lines for the instrument as they come, up to the one that
        `last` says is the last waited for."""
        lines = []
        while not any(last(line) for line in lines):
            message = self.next()
            if message is None:
                raise AssertionError("the end came after %r" % lines)
            lines += message.get("lines", [])
        return lines


def until(what, seconds=10.0):
    """Wait until what() is true."""
    end = time.monotonic() + seconds
    while not what():
        if time.monotonic() > end:
            raise AssertionError("that did not come in %g s" % seconds)
        time.sleep(0.02)


class MorePage:
    """What test_monitor.py leaves open about the page's server. (For each
    of these there was a changed line of the program that its tests let
    through.) They hold for the script too."""

    def pages(self):
        """How many pages the feed has, and the most that waits for one."""
        return tuple(self.feed.parts.call("pages"))

    def raw(self, text, seconds=10.0, small=False):
        """A connection that has sent `text`."""
        sock = socket.socket()
        self.addCleanup(sock.close)
        if small:                       # it holds little that is not read
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
        sock.settimeout(seconds)
        sock.connect(("127.0.0.1", self.port))
        sock.sendall(text)
        return sock

    def rest(self, sock):
        """All that comes until the other end closes."""
        data = b""
        while True:
            piece = sock.recv(1 << 20)
            if not piece:
                return data
            data += piece

    def deaf_page(self):
        """A page that has asked for the events and reads nothing."""
        sock = self.raw(b"GET /events HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", small=True)
        until(lambda: self.pages()[0] == 1)
        return sock

    def test_the_state_is_spread(self):
        self.model.take_tiles(test_monitor.TILES)
        body = self.get("/state")[2]
        self.assertEqual(body.decode(), json.dumps(json.loads(body), indent=1))

    def test_nothing_is_kept(self):
        for path in ("/", "/state", "/events", "/nothing"):
            conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
            conn.request("GET", path)
            answer = conn.getresponse()
            self.addCleanup(answer.close)
            self.assertEqual(answer.getheader("Cache-Control"), "no-store", path)

    def test_still_here(self):
        page = test_monitor.Events(self.port)
        self.addCleanup(page.close)
        self.assertEqual(page.next()["kind"], "state")
        self.assertEqual(page.answer.fp.readline(), b"\n")
        start = time.monotonic()
        self.assertEqual(page.answer.fp.readline(), b": still here\n")
        self.assertTrue(1.5 < time.monotonic() - start < 4.0)
        self.assertEqual(page.answer.fp.readline(), b"\n")
        self.feed.publish({"kind": "keys"})                 # and it is a page still
        self.assertEqual(page.next(), {"kind": "keys"})

    def test_a_page_that_is_closed(self):
        page = test_monitor.Events(self.port)
        self.assertEqual(page.next()["kind"], "state")
        self.assertEqual(self.pages(), (1, 0))
        page.close()

        def left():                     # the server sees it when it sends
            self.feed.publish({"kind": "keys"})
            return self.pages()[0] == 0

        until(left)

    def test_a_page_that_does_not_read(self):
        sock = self.deaf_page()
        message = {"kind": "keys", "pad": "x" * 4000}
        sent = 0
        while self.pages()[0] == 1:
            self.feed.publish(message)
            sent += 1
            self.assertLess(sent, 20000, "it was never cut off")
        # It was cut off at the last of these: so many waited for it then,
        # and it gets none of them. It asks again and begins with the state.
        got = self.rest(sock).count(b"data: ")
        self.assertGreater(got, 1)
        self.assertEqual(got, sent - monitor.FEED_QUEUE)


class MoreKeyboard:
    """And about the session, likewise."""

    def infos(self, start=0):
        """The tiles that were asked how they do."""
        return [int(line.split()[1]) for line in self.world.typed_lines[start:]
                if line.startswith("info ")]

    def odd_session(self, answers, **more):
        """A session at a port where the lines in `answers` do not reach the
        hub: what the test says comes back for them. With it, those lines
        as they were typed."""
        kept = []

        class Odd(test_update.FakePort):
            def write(self, data):
                line = bytes(data).decode().rstrip("\r")
                if line not in answers:
                    return super().write(data)
                self.check()
                kept.append(line)
                self.world.to_pc += answers[line].encode()

        with mock.patch.object(test_update, "FakePort", Odd):
            return self.session(**more), kept

    def test_a_tile_that_is_gone_when_it_is_asked(self):
        w = self.start()
        gone = "error: no such tile\r\n"
        s, kept = self.odd_session({"info 1": gone, "tset 1 posmode 2": gone,
                                    "tset 1 posmode 0": gone})
        s.begin()
        self.rounds(s, 1)
        self.assertEqual(len(self.model.state()["tiles"]), 3)
        s.end()
        self.assertEqual(kept, ["info 1", "tset 1 posmode 2"] * 2 + ["tset 1 posmode 0"])
        self.assertEqual(self.typed("tset"),
                         ["tset %d posmode %d" % (n, value) for value in (2, 0) for n in (0, 2)])

    def test_keys_while_the_console_answers(self):
        w = self.start()
        s = self.session()
        s.begin()
        self.rounds(s, 1)
        self.sent()
        n = self.number(0)
        w.pipe("v 0 3 65535 150")
        said = []
        for i in range(60):             # and never a moment of only listening
            s.round()
            said += self.sent()
        state = self.model.state()
        self.assertEqual((state["depth"], [(e["key"], e["on"]) for e in state["on"]]),
                         ([[n, 3, 255]], [(3, True)]))
        self.assertEqual(len(state["tiles"]), 3)
        # the pages were told of the key before each state that has it so
        last, states = None, 0
        for message in said:
            if message["kind"] == "keys" and message["depth"]:
                last = message["depth"]
            elif message["kind"] == "state" and last is not None:
                self.assertEqual(message["depth"], last)
                states += 1
        self.assertGreater(states, 3)

    def test_a_slow_key_is_told_now_and_then(self):
        w = self.start()
        s = self.session()
        s.begin()
        self.sent()
        w.pipe("v 0 3 65535 150")
        s.listen(0.5, never)
        keys = [message for message in self.sent() if message["kind"] == "keys"]
        self.assertEqual(keys[-1]["depth"], [[self.number(0), 3, 255]])
        # the hub said it in some thirty lines; the pages hear every 30 ms
        self.assertTrue(3 <= len(keys) <= 8, len(keys))

    def test_listening_ends_when_asked(self):
        w = self.start()
        s = self.session()
        s.begin()
        end = w.ms + 200
        s.listen(1.0, lambda: w.ms >= end)
        self.assertLess(w.ms - end, 50)

    def test_lines_that_are_no_streams(self):
        w = self.start()
        s = self.session()
        s.begin()
        self.sent()
        before = self.model.state()
        w.to_pc += b"depth\t0 7 200\r\npower:\r\n"         # nothing of the hub's begins so
        s.listen(0.1, never)
        self.assertEqual(self.model.state(), before)
        self.assertEqual(self.sent(), [])

    def test_events_then_depth(self):
        w = self.start()
        self.session().begin()
        self.assertEqual([line for line in w.typed_lines if line.endswith(" on")],
                         ["events on", "depth on"])

    def test_the_settings_every_fifth_round(self):
        w = self.start()
        s = self.session()
        s.begin()
        base = self.model.state()["settings"]["base"]
        s.ask("set base %d" % (base + 2))
        self.rounds(s, 4)
        self.assertEqual((self.typed("get"), self.model.state()["settings"]["base"]),
                         (["get"], base))
        self.rounds(s, 1)
        self.assertEqual(self.model.state()["settings"]["base"], base + 2)
        self.rounds(s, 5)
        self.assertEqual([len(self.typed(word)) for word in ("get", "layout", "power")], [3] * 3)

    def test_many_tiles(self):
        w = self.start(tiles=10, cables=None, dark=(9,))
        s = self.session()
        s.begin()
        numbers = sorted(t["n"] for t in self.model.state()["tiles"])
        self.assertEqual(len(numbers), 9)
        self.assertEqual(self.infos(), numbers)             # at first every one is asked
        # one more: it is asked at once, beside the eight whose turn it is
        w.pipe("p 1 9")
        s.listen(4.0, never)
        start = len(w.typed_lines)
        s.round()
        self.assertEqual(len(self.model.state()["tiles"]), 10)
        new = self.number(9)
        self.assertEqual(self.infos(start), numbers[:8] + [new])
        # and from then on eight a round, each in its turn
        numbers = sorted(numbers + [new])
        for turn in (8, 6, 4):
            start = len(w.typed_lines)
            self.rounds(s, 1)
            self.assertEqual(self.infos(start), [numbers[(turn + i) % 10] for i in range(8)])

    def test_the_end_after_a_tile_went(self):
        w = self.start()
        for n in range(3):
            self.assertIn("ok", w.console("tset %d posmode 1" % n, 100))
        s = self.session()
        s.begin()
        self.assertEqual(s.was, dict.fromkeys(w.ids, 1))
        w.pipe("p 0 1")
        for i in range(10):             # and no round: the model has the three still
            s.listen(1.0, never)
            if not any(w.ids[1] in line for line in s.ask("tiles")):
                break
        else:
            self.fail("the hub has the tile still")
        self.assertEqual(len(self.model.state()["tiles"]), 3)
        start = len(w.typed_lines)
        s.end()
        # the tiles that are there now, by the numbers they have now
        self.assertEqual(w.typed_lines[start:start + 3], ["depth off", "events off", "tiles"])
        self.assertEqual(len(w.typed_lines) - start, 5, w.typed_lines[start:])
        self.assertEqual(self.posmodes(), {w.ids[0]: 1, w.ids[2]: 1})
        self.assertEqual(s.was, {w.ids[1]: 1})  # the one that was not there to be told

    def test_a_tile_that_was_at_2(self):
        w = self.start()
        mine = w.tiles().index(w.ids[1])
        self.assertIn("ok", w.console("tset %d posmode 2" % mine, 100))
        start = len(w.typed_lines)
        s = self.session()
        s.begin()
        before = {w.ids[0]: 0, w.ids[1]: 2, w.ids[2]: 0}
        self.assertEqual(s.was, before)
        s.end()
        others = sorted(set(range(3)) - {self.number(1)})
        self.assertEqual([line for line in w.typed_lines[start:] if line.startswith("tset")],
                         ["tset %d posmode %d" % (n, value) for value in (2, 0) for n in others])
        self.assertEqual(self.posmodes(), before)

    def test_posmode_left_alone(self):
        super().test_posmode_left_alone()
        self.assertEqual(self.world.typed_lines[-1], "events off")      # no more is asked

    def test_the_console_stops_answering(self):
        w = self.start()
        deaf = w.ms + 2500

        class Deaf(test_update.FakePort):   # from then on nothing that is typed arrives
            def write(self, data):
                if w.ms < deaf:
                    return super().write(data)
                self.check()

        code, said, seen = self.run_main(12000, port=Deaf, looks=(2000, 11000))
        self.assertEqual(code, 0, said)
        self.assertEqual(said[2], "lost the hub: the hub's console stopped answering (looking "
                         "for it; Ctrl-C ends)")
        self.assertEqual([seen[at]["connected"] for at in (2000, 11000)], [True, False])
        self.assertIn("the hub was not there at the end", said[3])
        self.assertEqual(said[4:], ["stopped"])
        self.assertGreater(len(w.ports), 1)                 # it went on trying


class MonitorFeed(ServedMonitor, test_monitor.FeedTest):
    pass


class MonitorPage(ServedMonitor, MorePage, test_monitor.PageTest):
    def behind(self):
        """A page that does not read, and how much was published for it:
        some of that waits in the program."""
        sock = self.deaf_page()
        message = {"kind": "keys", "pad": "x" * 16000}
        sent = 0
        while self.pages()[1] < 50:
            self.feed.publish(message)
            sent += 1
            self.assertLess(sent, 5000, "nothing ever waited")
        return sock, sent

    # The script's pages may miss the last of what was published before
    # the end. The program's get it: what a page shows when the program
    # has gone is how it ended.
    def test_the_last_of_it_goes_out(self):
        sock, sent = self.behind()
        self.feed.close()
        self.assertEqual(self.rest(sock).count(b"data: "), 1 + sent)

    def test_the_end_waits_for_the_pages(self):
        sock, sent = self.behind()
        self.feed.close()
        got = []

        def late():
            time.sleep(0.3)
            got.append(self.rest(sock))

        reader = threading.Thread(target=late)
        reader.start()
        start = time.monotonic()
        self.server.shutdown()
        took = time.monotonic() - start
        reader.join(10)
        self.assertEqual(got[0].count(b"data: "), 1 + sent)
        self.assertGreater(took, 0.25)

    def test_the_end_does_not_wait_long(self):
        self.behind()                   # and it never reads
        start = time.monotonic()
        self.server.shutdown()
        self.assertTrue(0.9 < time.monotonic() - start < 3.0)

    def test_too_many_pages(self):
        idle = [self.raw(b"") for i in range(64)]
        answer = self.rest(self.raw(b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"))
        self.assertTrue(answer.startswith(b"HTTP/1.1 503 Service Unavailable\r\n"), answer[:80])
        self.assertTrue(answer.endswith(b"\r\n\r\ntoo many pages are open\n"), answer[-80:])
        idle.pop().close()
        until(lambda: self.get("/")[0] == 200)

    def test_what_is_no_request(self):
        get = b"GET / HTTP/1.1\r\nHost: 127.0.0.1\r\nX: "
        for text, status in ((b"GET / SPDY/3\r\nHost: 127.0.0.1\r\n\r\n", b"400 Bad Request"),
                             (b"polish\r\n\r\n", b"400 Bad Request"),
                             (b"GET /\r\n\r\n", b"400 Bad Request"),
                             (get + b"a" * 60000 + b"\r\n\r\n", b"200 OK"),
                             (get + b"a" * 65537, b"431 Request Header Fields Too Large")):
            answer = self.rest(self.raw(text, 5.0))
            self.assertEqual(answer.split(b"\r\n")[0], b"HTTP/1.1 " + status, text[:40])

    def test_only_for_this_computer(self):
        super().test_only_for_this_computer()
        # the address in the test above is the one this file says it is:
        # here is what the program's server has to say about it
        for address in ("127.0.0.2", "127.1.2.3"):
            with self.assertRaises(ConnectionRefusedError):
                socket.create_connection((address, self.port), timeout=5).close()
        socket.create_connection(("127.0.0.1", self.port), timeout=5).close()

    # ---- The program's page is more than the script's: the keyboard is in
    # it, and it asks for jobs. Here is the server's side of that, with the
    # test in the place of the thread that has the hub.

    def send(self, path, body="", **more):
        return send(self.port, path, body, **more)

    def job(self, number=0, after=0):
        return job_of(self.port, number, after)

    def desk(self, name, text=None):
        """The desk, as the thread that has the hub uses it."""
        return self.feed.parts.call(name, *([] if text is None else [text.encode().hex() or "-"]))

    def test_the_page(self):
        status, kind, body = self.get("/")
        self.assertEqual((status, kind), (200, "text/html; charset=utf-8"))
        with open(PAGE, "rb") as f:
            page = f.read()
        self.assertEqual(page.count(b"@TOKEN@"), 1)
        self.assertEqual(body, page.replace(b"@TOKEN@", token_of(self.port).encode()))
        self.assertIn(b'<iframe src="monitor"', body)
        # the keyboard in it is the script's page, as it is
        status, kind, keyboard = self.get("/monitor")
        self.assertEqual((status, kind), (200, "text/html; charset=utf-8"))
        with open(monitor.PAGE, "rb") as f:
            self.assertEqual(keyboard, f.read())
        self.assertIn(b'new EventSource("events")', keyboard)
        # both are whole by themselves: they ask nobody else for anything
        for elsewhere in (b"http://", b"https://", b"//cdn", b"@import"):
            self.assertNotIn(elsewhere, body)
            self.assertNotIn(elsewhere, keyboard.replace(b"http://www.w3.org/2000/svg", b""))

    def test_nothing_else(self):
        for path in ("/monitor.py", "/../flash_tile.py", "/monitor/", "/answer", "/stop", "/jobs"):
            self.assertEqual(self.get(path)[0], 404, path)
        token = {TOKEN: token_of(self.port)}
        for method in ("PUT", "DELETE", "OPTIONS", "PATCH"):
            self.assertEqual(fetch(self.port, "/job", method, b"update", token)[0], 501, method)
        self.assertEqual(self.send("/", "update"), (404, "there is /job, /answer, /stop, "
                                                    "/console, /voice and /scale to send to\n"))
        self.assertEqual(self.get("/console")[0], 404)
        status, kind, body = self.get("/voice")
        self.assertEqual((status, body), (404, b"there is /, /monitor, /state, /events, /job, "
                                          b"/scales, /sound, /sound.js and /sound.wasm\n"))
        self.assertEqual(self.send("/state", "update")[0], 404)
        self.assertEqual(self.job()["state"], "")

    # ---- And it has the sound of the keys for a page: the instrument, and
    # what it is to play.

    def sound_pages(self):
        return tuple(self.feed.parts.call("sound_pages"))

    def test_the_instrument(self):
        status, kind, body = self.get("/sound.js")
        self.assertEqual((status, kind), (200, "text/javascript; charset=utf-8"))
        with open(SOUND_JS, "rb") as f:
            self.assertEqual(body, f.read())
        status, kind, body = self.get("/sound.wasm")
        self.assertEqual((status, kind), (200, "application/wasm"))
        with open(SOUND_WASM, "rb") as f:
            self.assertEqual(body, f.read())
        self.assertEqual(body[:4], b"\0asm")
        for path in ("/sound.js/", "/sound.wasm?", "/sound/", "/sounds", "/voice"):
            self.assertEqual(self.get(path)[0], 404 if path != "/sound.wasm?" else 200, path)

    def test_what_the_keys_play(self):
        page = Sounds(self.port)
        self.addCleanup(page.close)
        self.assertEqual((page.answer.status, page.answer.getheader("Content-Type"),
                          page.answer.getheader("Cache-Control")),
                         (200, "text/event-stream", "no-store"))
        self.assertEqual(page.next(), {"lines": ["alloff", "patch 5", "match 1"],
                                       "voice": UNPLANNED})
        keyboard = test_monitor.Events(self.port)
        self.addCleanup(keyboard.close)
        self.assertEqual(keyboard.next()["kind"], "state")
        self.assertEqual((self.pages(), self.sound_pages()), ((1, 0), (1, 0)))
        # a line for the voice: the answer is what the voice says to it,
        # and the page that makes the sound is told what comes of it
        sound = "the sound: BELL, match 1, %spressure from each tile's `hi`\n"
        self.assertEqual(self.send("/voice", " patch  bell \r\n"), (200, sound % ""))
        self.assertEqual(page.next(), {"lines": ["patch 9"], "voice": dict(UNPLANNED, patch=9)})
        self.assertEqual(self.send("/voice", "panic"), (200, ""))
        self.assertEqual(page.next(), {"lines": ["alloff"]})
        said = self.send("/voice", "help\n")
        self.assertEqual((said[0], len(said[1].splitlines())), (200, 13))
        # the hub's settings come, as the session brings them
        self.feed.parts.model("settings", "harmonic", "divisions = 19", "base = 50")
        plays = "plays 19 equal steps to 1200 cents, harmonic 4 7, from note 50 (as the hub has it)"
        shown = dict(UNPLANNED, patch=9, plays=plays,
                     plan=equal_steps(19, "1200", [4, 7], "50"))
        self.assertEqual(page.next(), {"lines": ["alloff", "tuning equal 19 1200", "base 50"],
                                       "voice": shown})
        # what is not taken: why, and nothing comes of it
        for text, why in (("frob", "frob: not a word here (`help` lists them)"),
                          ("volume loud", "volume: a number"),
                          ("patch bell\nvolume 2", "that is more than one line"),
                          ("patch bell\rvolume 2", "that is more than one line"),
                          ("patch bell\n ", "that is more than one line"),
                          ("patch bell\tvolume", "no patch bell\tvolume: there is "
                           + ", ".join(test_play.PATCHES))):
            self.assertEqual(self.send("/voice", text), (400, why + "\n"), text)
        # and who may not, as for a job
        self.assertEqual(self.send("/voice", "patch 1", token=None)[0], 403)
        self.assertEqual(self.send("/voice", "patch 1", origin="http://evil.example")[0], 403)
        self.assertEqual(self.send("/voice", "patch 1", host="evil.example")[0], 403)
        self.assertEqual(Sounds(self.port, "evil.example").answer.status, 403)
        # the keyboard's page hears none of this, and this one nothing of the keyboard
        self.feed.publish({"kind": "keys"})
        self.assertEqual(keyboard.next(), {"kind": "keys"})
        self.assertEqual(self.send("/voice", "volume 2"), (200, sound % "volume 2, "))
        self.assertEqual(page.next(), {"lines": ["volume 2"], "voice": dict(shown, volume="2")})
        self.feed.close()
        self.assertIsNone(page.next())

    def test_a_scale_file(self):
        page = Sounds(self.port)
        self.addCleanup(page.close)
        page.next()
        self.feed.parts.model("settings", "harmonic", "divisions = 12", "base = 48")
        self.assertEqual(page.next(), {"lines": ["alloff"] + AS_THE_HUB, "voice": PLANNED})
        # a file as the page sends it: its name in the address, and the bytes it is
        fifths = "%s (Fifths and octaves, 2 notes to 1200 cents)"
        plays = "plays %s, harmonic 1 1, from note 48 (the tuning chosen here)"
        notes = ["alloff", "tuning notes 701.955 1200", "base 48"]

        def shown(name):
            return dict(PLANNED, plays=plays % fifths % name, own=dict(PLANNED["own"], tuning=True),
                        plan={"equal": None, "period": "1200", "scale": fifths % name,
                              "steps": [1, 1], "base": "48", "notes": [0, 701955]})

        def nothing_new():
            self.assertEqual(self.send("/voice", "panic"), (200, ""))
            self.assertEqual(page.next(), {"lines": ["alloff"]})

        self.assertEqual(self.send("/scale?name=fifths.scl", test_play.FIFTHS),
                         (200, plays % fifths % "fifths.scl" + "\n"))
        self.assertEqual(page.next(), {"lines": notes, "voice": shown("fifths.scl")})
        # the same again is nothing new to the instrument, and is said again
        self.assertEqual(self.send("/scale?after=1&name=fifths.scl&more", test_play.FIFTHS),
                         (200, plays % fifths % "fifths.scl" + "\n"))
        nothing_new()
        # the name is as the page wrote it into the address: its last part, what can be
        # shown of that, and no more than a hundred letters
        for sent, name in (("my%20scales%2F%E2%99%AF%20one.scl", "♯ one.scl"),
                           ("C%3A%5Cscales%5Cb.scl", "b.scl"),
                           ("a%0Ab%00c%E2%80%A8d%7f%e2%80%a9.scl", "a?b?c?d??.scl"),
                           ("a%5Cb%2Fc%2Fd.scl", "d.scl"), ("a%2Fb%5Cc%5Ce.scl", "e.scl"),
                           ("%zz%4%", "%zz%4%"), ("%ff.scl", "�.scl"), ("%2520", "%20"),
                           ("%20" + "n" * 150 + ".scl", "n" * 100), ("+a%20b+", "+a b+"),
                           ("n" * 99 + "%20m.scl", "n" * 99)):
            said = self.send("/scale?name=" + sent, test_play.FIFTHS)
            self.assertEqual(said, (200, plays % fifths % name + "\n"), sent)
            self.assertEqual(page.next(), {"lines": notes, "voice": shown(name)}, sent)
        # with no name it is no file
        for path in ("/scale", "/scale?", "/scale?name=", "/scale?name=%20", "/scale?name=a%2F",
                     "/scale?named=a.scl", "/scale?Name=a.scl", "/scale?name"):
            self.assertEqual(self.send(path, test_play.FIFTHS), (400, WHICH_FILE), path)
        # what is no scale: why not, as the script says it of a file. Nothing changes
        none = "the line that says how many notes there are is missing, or is no number"
        for sent, why in ((b"", "line 1 of it: " + none), (b"nothing\n", "line 2 of it: " + none),
                          (b"x\n1\n1/1\n", "line 3 of it: its last note is not above its first, or "
                           "a note is too far off"),
                          (b"\xff\n2\n3/2\n", "line 4 of it: it ends before the last of its "
                           "notes")):
            self.assertEqual(self.send("/scale?name=no.scl", sent), (400, "no.scl: %s\n" % why))
        nothing_new()
        # as long as a scale file may be, and longer. Nothing else that is sent is so long
        long = test_play.FIFTHS + b"!" * ((1 << 18) - len(test_play.FIFTHS))
        self.assertEqual(self.send("/scale?name=long.scl", long)[0], 200)
        self.assertEqual(page.next(), {"lines": notes, "voice": shown("long.scl")})
        self.assertEqual(self.send("/scale?name=long.scl", long + b"!"),
                         (413, "that is longer than a scale file is\n"))
        self.assertEqual(self.send("/voice", long[:65537]), (413, "that is too much to ask\n"))
        # a file is bytes, and need not be text
        said = self.send("/scale?name=bytes.scl", b"\xe9t\xe9\n2\n3/2\n2/1\n")
        self.assertEqual(said, (200, "plays bytes.scl (?t?, 2 notes to 1200 cents), harmonic 1 1, "
                                "from note 48 (the tuning chosen here)\n"))
        self.assertEqual(page.next()["lines"], notes)
        # and who may not, as for a job
        for more in ({"token": None}, {"origin": "http://evil.example"}, {"host": "evil.example"}):
            self.assertEqual(self.send("/scale?name=evil.scl", test_play.FIFTHS, **more)[0], 403)
        self.assertEqual(self.get("/scale?name=fifths.scl")[0], 404)
        nothing_new()
        # the hub's tuning is there to go back to
        self.assertEqual(self.send("/voice", "hub"), (200, PLAYS + "\n"))
        self.assertEqual(page.next(), {"lines": ["alloff"] + AS_THE_HUB, "voice": PLANNED})

    def test_a_sound_page_that_is_closed(self):
        page = Sounds(self.port)
        self.assertEqual(sorted(page.next()), ["lines", "voice"])
        self.assertEqual((self.pages(), self.sound_pages()), ((0, 0), (1, 0)))
        page.close()

        def left():                     # the server sees it when it sends
            self.send("/voice", "panic")
            return self.sound_pages()[0] == 0

        until(left)

    def test_a_token_of_its_own(self):
        other = monitor.serve(monitor.Feed(monitor.Model()), 0)
        self.addCleanup(other.shutdown)
        theirs = token_of(other.server_address[1])
        self.assertNotEqual(theirs, token_of(self.port))
        self.assertEqual(token_of(self.port), token_of(self.port))
        self.assertEqual(self.send("/job", "update", token=theirs)[0], 403)
        self.assertEqual(self.job()["state"], "")

    def test_who_may_send(self):
        token = token_of(self.port)
        here = "http://127.0.0.1:%d" % self.port
        other = (403, "that page is not this program's\n")
        for origin in ("null", "http://127.0.0.1", "http://127.0.0.1:%d" % (self.port + 1),
                       "https://127.0.0.1:%d" % self.port, "http://evil.example",
                       "http://evil.example:%d" % self.port, here + ".evil.example",
                       "http://127.0.0.1.evil.example:%d" % self.port):
            self.assertEqual(self.send("/job", "update", origin=origin), other, origin)
        stale = (403, "this page is of another run of pianotool: load it again\n")
        for wrong in (None, "0" * 32, token[:-1], token + "0", " ".join(token), token[::-1]):
            if wrong != token:
                self.assertEqual(self.send("/job", "update", token=wrong, origin=here), stale,
                                 wrong)
        self.assertEqual(self.send("/job", "update", host="evil.example:%d" % self.port),
                         (403, "ask for http://127.0.0.1 itself\n"))
        self.assertEqual(self.job()["state"], "")           # and nothing came of all that
        nothing = (409, "nothing runs\n")
        self.assertEqual(self.send("/stop"), nothing)       # what is no browser names no page
        self.assertEqual(self.send("/stop", origin=here), nothing)
        self.assertEqual(self.send("/stop", origin="http://localhost:%d" % self.port), nothing)
        self.assertEqual(self.send("/stop", host="localhost:%d" % self.port), nothing)

    def test_what_is_sent_has_a_length(self):
        head = ("POST /job HTTP/1.1\r\nHost: 127.0.0.1\r\n%s: %s\r\n"
                % (TOKEN, token_of(self.port))).encode()
        unsaid = (b"411 Length Required", b"how long is what was sent? (Content-Length)\n")
        for more, (status, text) in (
                (b"\r\nupdate", unsaid), (b"Content-Length: many\r\n\r\nupdate", unsaid),
                (b"Content-Length: -6\r\n\r\nupdate", unsaid),
                (b"Content-Length: 65537\r\n\r\n",
                 (b"413 Content Too Large", b"that is too much to ask\n"))):
            answer = self.rest(self.raw(head + more, 5.0))
            self.assertEqual(answer.split(b"\r\n")[0], b"HTTP/1.1 " + status, more[:30])
            self.assertTrue(answer.endswith(b"\r\n\r\n" + text), answer[-80:])
        # less than was said, and then nothing: there is nobody to answer
        sock = self.raw(head + b"Content-Length: 14\r\n\r\nupdate\n")
        sock.shutdown(socket.SHUT_WR)
        self.assertEqual(self.rest(sock), b"")
        self.assertEqual(self.job()["state"], "")
        # it may come in pieces, and what is beyond its length is not it
        sock = self.raw(head + b"content-length:14\r\n\r\nupd")
        time.sleep(0.2)
        sock.sendall(b"ate\n--check--frob")
        self.assertTrue(self.rest(sock).endswith(b"\r\n\r\nok\n"))
        self.assertEqual(self.job()["job"], "update --check")

    def test_as_much_as_may_be_sent(self):
        body = b"update\r\n\r\n  --check \n" + b"\n" * 65536
        head = ("POST /job HTTP/1.1\r\nHost: 127.0.0.1\r\n%s: %s\r\nContent-Length: 65536"
                "\r\n\r\n" % (TOKEN, token_of(self.port))).encode()
        answer = self.rest(self.raw(head + body[:65536]))
        self.assertEqual(answer.split(b"\r\n")[0], b"HTTP/1.1 200 OK")
        self.assertEqual(self.job()["job"], "update --check")

    def test_a_job_and_what_it_says(self):
        nothing = {"number": 0, "job": "", "state": "", "code": None, "from": 0, "lines": [],
                   "progress": "", "question": None}
        self.assertEqual(self.job(), nothing)
        self.assertEqual(self.job(7, 7), nothing)
        self.assertEqual(json.loads(self.get("/job")[2]), nothing)
        self.assertIsNone(self.desk("take"))
        self.assertEqual(self.send("/answer", "y"), (409, "nothing is asked\n"))

        self.assertEqual(self.send("/job", "  update \r\n\r\n\t--check\n\n"), (200, "ok\n"))
        asked = dict(nothing, number=1, job="update --check", state="waiting")
        self.assertEqual(self.job(), asked)
        self.assertEqual(self.send("/job", "flash"), (409, "`update --check` is not done yet\n"))
        self.assertEqual(self.desk("take"), "update --check")
        self.assertIsNone(self.desk("take"))
        self.assertEqual(self.job(), dict(asked, state="running"))
        self.assertEqual(self.send("/job", "flash"), (409, "`update --check` is not done yet\n"))

        for text in ("one", "", "three \u00b5 \"3\""):
            self.desk("say", text)
        self.desk("progress", "  4 %")
        running = dict(asked, state="running", lines=["one", "", "three \u00b5 \"3\""],
                       progress="  4 %")
        self.assertEqual(self.job(), running)
        self.assertEqual(self.job(1, 0), running)
        self.assertEqual(self.job(1, 2), dict(running, **{"from": 2, "lines": running["lines"][2:]}))
        self.assertEqual(self.job(1, 3), dict(running, **{"from": 3, "lines": []}))
        self.assertEqual(self.job(1, 99), dict(running, **{"from": 3, "lines": []}))
        self.assertEqual(self.job(2, 2), running)       # it has another job's lines: all of this
        self.desk("progress", " 50 %")
        self.assertEqual(self.job(1, 3)["progress"], " 50 %")
        self.desk("say", "four")                        # a line ends what was under way
        self.assertEqual(self.job(1, 3), dict(running, **{"from": 3, "lines": ["four"],
                                                          "progress": ""}))

        self.desk("progress", " 60 %")
        self.assertIsNone(self.desk("answered"))
        self.desk("question", "Ready? ")
        self.assertEqual(self.job(1, 4), dict(running, **{"from": 4, "lines": [],
                                                          "progress": "", "question": "Ready? "}))
        self.assertIsNone(self.desk("answered"))
        self.assertEqual(self.send("/answer", "yes, I am \r\n"), (200, "ok\n"))
        self.assertEqual(self.send("/answer", "again"), (409, "nothing is asked\n"))
        self.assertEqual(self.job(1, 4), dict(running, **{"from": 4, "progress": "",
                                                          "lines": ["Ready? yes, I am "]}))
        self.assertEqual(self.desk("answered"), "yes, I am ")
        self.assertIsNone(self.desk("answered"))
        self.desk("question", "Nobody waits for this. ")
        self.assertEqual(self.send("/answer", "late"), (200, "ok\n"))
        self.desk("question", "And now? ")              # an answer is to one question
        self.assertIsNone(self.desk("answered"))
        self.assertEqual(self.send("/answer", ""), (200, "ok\n"))
        self.assertEqual(self.desk("answered"), "")
        self.assertEqual(self.job(1, 5)["lines"], ["Nobody waits for this. late", "And now? "])

        self.assertFalse(self.desk("stopped"))
        self.assertEqual(self.send("/stop"), (200, "ok\n"))
        self.assertTrue(self.desk("stopped"))
        self.assertFalse(self.desk("stopped"))          # it is said once
        self.assertEqual(self.send("/stop"), (200, "ok\n"))
        self.assertEqual(self.send("/stop"), (200, "ok\n"))
        self.assertTrue(self.desk("stopped"))
        self.assertFalse(self.desk("stopped"))
        self.assertEqual(self.send("/stop"), (200, "ok\n"))
        self.desk("question", "Still? ")
        self.desk("progress", " 70 %")
        self.feed.parts.call("done", "130")
        done = dict(running, state="done", code=130, progress="",
                    lines=running["lines"] + ["four", "Ready? yes, I am ",
                                              "Nobody waits for this. late", "And now? "])
        self.assertEqual(self.job(), done)
        self.assertFalse(self.desk("stopped"))
        self.assertEqual(self.send("/stop"), (409, "nothing runs\n"))
        self.assertFalse(self.desk("stopped"))
        self.assertEqual(self.send("/answer", "y"), (409, "nothing is asked\n"))
        self.assertEqual(self.job(), done)

        # the next one begins with nothing of the last
        self.assertEqual(self.send("/job", "flash\n--blank"), (200, "ok\n"))
        self.assertEqual(self.job(1, 7), dict(nothing, number=2, job="flash --blank",
                                              state="waiting"))
        self.assertFalse(self.desk("stopped"))
        self.assertEqual(self.desk("take"), "flash --blank")
        self.feed.parts.call("done", "0")
        self.assertEqual(self.job(2, 0), dict(nothing, number=2, job="flash --blank",
                                              state="done", code=0))

    def test_a_job_that_is_stopped_before_it_began(self):
        self.assertEqual(self.send("/job", "update"), (200, "ok\n"))
        self.assertEqual(self.send("/stop"), (200, "ok\n"))
        self.assertEqual(self.job(), {
            "number": 1, "job": "update", "state": "done", "code": 130, "from": 0,
            "lines": ["stopped before it began"], "progress": "", "question": None})
        self.assertIsNone(self.desk("take"))
        self.assertFalse(self.desk("stopped"))
        self.assertEqual(self.send("/stop"), (409, "nothing runs\n"))
        self.assertEqual(self.send("/job", "update\n-v"), (200, "ok\n"))
        self.assertEqual(self.desk("take"), "update -v")
        self.assertFalse(self.desk("stopped"))

    def test_lines_that_are_kept_no_more(self):
        self.send("/job", "update")
        self.desk("take")
        for i in range(4000):
            self.desk("say", "line %d" % i)
        job = self.job(1, 3998)
        self.assertEqual((job["from"], job["lines"]), (3998, ["line 3998", "line 3999"]))
        self.assertEqual(len(self.job()["lines"]), 4000)
        self.desk("say", "line 4000")
        job = self.job(1, 3998)                         # what it asks for is there still
        self.assertEqual((job["from"], job["lines"]),
                         (3998, ["line 3998", "line 3999", "line 4000"]))
        job = self.job(1, 990)                          # and this is not
        self.assertEqual((job["from"], len(job["lines"]), job["lines"][0]),
                         (1000, 3001, "line 1000"))
        job = self.job()
        self.assertEqual((job["from"], len(job["lines"])), (1000, 3001))
        job = self.job(2, 4000)
        self.assertEqual((job["from"], len(job["lines"])), (1000, 3001))
        self.assertEqual(self.job(1, 5000)["from"], 4001)
        self.feed.parts.call("done", "0")               # and the next job's are its own
        self.send("/job", "update")
        self.assertEqual((self.job(1, 4001)["from"], self.job(2, 4001)["from"]), (0, 0))
        self.desk("take")
        self.desk("say", "its first")
        self.assertEqual(self.job(2, 0)["lines"], ["its first"])
        self.assertEqual(self.job(2, 4001), dict(self.job(2, 1), lines=[]))

    # ---- A line for the hub's console: the page's request waits for the
    # thread with the hub, which asks the hub and has the answer.

    def typing(self, line, **more):
        """A line for the console, sent as the page sends it. What the page
        gets comes into the list that this gives, when it comes."""
        got = []
        thread = threading.Thread(target=lambda: got.append(self.send("/console", line, **more)),
                                  daemon=True)
        thread.start()
        self.addCleanup(thread.join, 30)
        return got

    def taken(self, seconds=5.0):
        """The next line for the console, as the thread with the hub takes
        it; None if none comes."""
        end = time.monotonic() + seconds
        while True:
            line = self.desk("typed")
            if line is not None or time.monotonic() > end:
                return line
            time.sleep(0.01)

    def reply(self, status, text):
        self.feed.parts.call("reply", str(status), text.encode().hex() or "-")

    def untyped(self, status, text):
        self.feed.parts.call("untyped", str(status), text.encode().hex() or "-")

    def test_a_line_for_the_console(self):
        self.assertIsNone(self.desk("typed"))
        got = self.typing("  tiles \r\n")
        self.assertEqual(self.taken(), "tiles")
        self.assertIsNone(self.desk("typed"))           # once
        time.sleep(0.1)
        self.assertEqual(got, [])                       # the page waits for the answer
        self.reply(200, "0 f804fd21 at 0,0\n1 9e8d454f at 1,0\nok")
        until(lambda: got)
        self.assertEqual(got, [(200, "0 f804fd21 at 0,0\n1 9e8d454f at 1,0\nok\n")])
        # they are taken in the order they came in
        first = self.typing("get base")
        time.sleep(0.2)
        second = self.typing("set base 61")
        self.assertEqual(self.taken(), "get base")
        self.reply(200, "base = 60\nok")
        self.assertEqual(self.taken(), "set base 61")
        self.reply(200, "")
        until(lambda: first and second)
        self.assertEqual((first, second), ([(200, "base = 60\nok\n")], [(200, "\n")]))
        self.assertEqual(self.job()["state"], "")       # and none of that is a job

    def test_what_is_no_line_for_the_console(self):
        ascii_only = "the console takes one line of letters, digits and signs (ASCII)"
        bridge = ("`bridge` turns the hub's serial port into a UART on the cable, and its "
                  "console is gone until the port is closed: the page has no use for that "
                  "(flash does it by itself)")
        for body, why in (
                ("", "nothing was typed"), (" \r\n\t", "nothing was typed"),
                ("tïles", ascii_only), ("tiles\nget", ascii_only), ("tiles\tget", ascii_only),
                ("get\x7f", ascii_only), ("\x1b[A", ascii_only),
                ("x" * 160, "the console takes 159 characters in a line, and this has 160"),
                ("bridge 115200", bridge), ("  bridge", bridge)):
            self.assertEqual(self.send("/console", body), (400, why + "\n"), body)
        for more in ({"token": False}, {"token": "0" * 32}, {"origin": "http://example.com"}):
            self.assertEqual(self.send("/console", "tiles", **more)[0], 403, more)
        self.assertIsNone(self.desk("typed"))
        # what is nearly that is a line
        for line in ("x" * 159, "bridges", "Bridge 9600", "~ !"):
            got = self.typing(" " + line)
            self.assertEqual(self.taken(), line)
            self.reply(200, "error: no such command (try help)")
            until(lambda: got)
            self.assertEqual(got, [(200, "error: no such command (try help)\n")])

    def test_a_job_has_the_hub_and_not_the_console(self):
        busy = "`update --check` has the hub: the console is free when it is done\n"
        got = self.typing("tiles")
        time.sleep(0.2)
        self.assertEqual(self.send("/job", "update\n--check"), (200, "ok\n"))
        until(lambda: got)
        self.assertEqual(got, [(409, busy)])
        self.assertIsNone(self.desk("typed"))           # it was not sent, and will not be
        self.assertEqual(self.send("/console", "tiles"), (409, busy))   # while the job waits
        self.assertEqual(self.desk("take"), "update --check")
        self.assertEqual(self.send("/console", "tiles"), (409, busy))   # and while it runs
        self.assertIsNone(self.desk("typed"))
        self.feed.parts.call("done", "0")
        # a line that was taken has its answer, whatever is asked for meanwhile
        got = self.typing("stats")
        self.assertEqual(self.taken(), "stats")
        self.assertEqual(self.send("/job", "update"), (200, "ok\n"))
        time.sleep(0.1)
        self.assertEqual(got, [])
        self.reply(200, "ok")
        until(lambda: got)
        self.assertEqual(got, [(200, "ok\n")])

    def test_lines_for_the_console_that_are_not_sent(self):
        lines = [self.typing("info %d" % i) for i in range(3)]
        time.sleep(0.3)
        self.untyped(409, "there is no hub: it has gone")
        until(lambda: all(lines))
        self.assertEqual(lines, [[(409, "there is no hub: it has gone\n")]] * 3)
        self.assertIsNone(self.desk("typed"))
        # so many wait, and no more
        lines = [self.typing("info %d" % i) for i in range(16)]
        time.sleep(0.5)
        full = (503, "too many lines wait for the hub\n")
        self.assertEqual(self.send("/console", "one more"), full)
        self.assertRegex(self.taken(), r"^info \d+$")
        self.reply(200, "ok")
        one_more = self.typing("one more")
        time.sleep(0.3)
        self.assertEqual(self.send("/console", "and another"), full)
        self.untyped(503, "pianotool is ending")
        until(lambda: all(lines) and one_more)
        self.assertEqual(sorted(lines + [one_more]),
                         [[(200, "ok\n")]] + [[(503, "pianotool is ending\n")]] * 16)

    def test_the_end_of_the_thread_with_the_hub(self):
        lines = [self.typing("info %d" % i) for i in range(2)]
        time.sleep(0.3)
        self.assertIsNone(self.feed.parts.call("ended"))
        until(lambda: all(lines))
        ending = (503, "pianotool is ending\n")
        self.assertEqual(lines, [[ending]] * 2)
        self.assertEqual(self.send("/console", "tiles"), ending)
        self.assertEqual(self.send("/job", "update"), ending)
        self.assertEqual(self.send("/job", "frob"),         # what is wrong with it comes first
                         (400, "no job is called 'frob': there is flash, update and hub\n"))
        self.assertEqual(self.job()["state"], "")
        self.assertIsNone(self.desk("typed"))
        self.assertIsNone(self.desk("take"))

    def test_a_job_that_waits_at_the_end(self):
        self.assertEqual(self.send("/job", "update\n--check"), (200, "ok\n"))
        self.assertEqual(self.feed.parts.call("ended"), "update --check")
        job = self.job()
        self.assertEqual((job["state"], job["code"], job["lines"]),
                         ("done", 130, ["not begun: pianotool is ending"]))
        self.assertIsNone(self.feed.parts.call("ended"))
        self.assertIsNone(self.desk("take"))
        self.assertEqual(self.send("/stop"), (409, "nothing runs\n"))

    def test_a_line_for_the_console_that_nobody_takes(self):
        self.feed.parts.call("patience", "400")
        start = time.monotonic()
        self.assertEqual(self.send("/console", "tiles"),
                         (504, "not sent: pianotool did not get to it\n"))
        self.assertTrue(0.35 < time.monotonic() - start < 3.0)
        self.assertIsNone(self.desk("typed"))           # and it is not sent later
        self.untyped(409, "there is no hub")            # nor answered twice
        # what was given up is in nobody's way
        self.feed.parts.call("patience", "300")
        given_up = []
        for i in range(20):
            given_up.append(self.typing("info %d" % i))
            time.sleep(0.6 if i == 9 else 0.01)
        until(lambda: all(given_up))
        self.assertEqual(given_up, [[(504, "not sent: pianotool did not get to it\n")]] * 20)
        # one that was taken is waited for
        got = self.typing("stats")
        self.assertEqual(self.taken(), "stats")
        time.sleep(0.8)
        self.assertEqual(got, [])
        self.reply(200, "ok")
        until(lambda: got)
        self.assertEqual(got, [(200, "ok\n")])

    def test_what_is_no_job(self):
        for body, why in (
                ("", "no job was named: there is flash, update and hub"),
                (" \n\r\n", "no job was named: there is flash, update and hub"),
                ("console", "no job is called 'console': there is flash, update and hub"),
                ("update --check",
                 "no job is called 'update --check': there is flash, update and hub"),
                ("flash\ntile.bin", "the page gives the program that is inside pianotool: no file"),
                ("flash\ntile.bin\n--raw",
                 "the page gives the program that is inside pianotool: no file"),
                ("hub\n--check\nhub_factory.bin",
                 "the page gives the program that is inside pianotool: no file"),
                ("flash\n--port\n/dev/ttyACM0",
                 "the port is the one this pianotool was started with: no --port"),
                ("update\n--port\n/dev/ttyACM0",
                 "the port is the one this pianotool was started with: no --port"),
                ("update\n--build\nbuild",
                 "the page gives the programs that are inside pianotool: no --build")):
            self.assertEqual(self.send("/job", body), (400, why + "\n"), body)
        # the help is the terminal's
        terminal = subprocess.run([PIANOTOOL, "update", "-h"], capture_output=True, timeout=20)
        status, said = self.send("/job", "update\n-h")
        self.assertEqual(status, 400)
        self.assertEqual(said, terminal.stdout.decode())
        self.assertIn("--only {tiles,hub}", said)
        terminal = subprocess.run([PIANOTOOL, "hub", "-h"], capture_output=True, timeout=20)
        self.assertEqual(self.send("/job", "hub\n-h"), (400, terminal.stdout.decode()))
        self.assertEqual((terminal.returncode, terminal.stderr), (0, b""))
        self.assertIn("\n  --device VVVV:PPPP  ", terminal.stdout.decode())
        self.assertEqual(self.send("/job", "hub\n--device\n2e3c"), (400, (
            test_dfu.USAGE + "pianotool hub: error: argument --device: a USB ID is two numbers "
            "in hex, the vendor's and the product's, as in 2e3c:df11; not '2e3c'\n")))
        status, said = self.send("/job", "flash\n--frob")
        self.assertEqual(status, 400)
        self.assertRegex(said, r"^usage: pianotool flash \[-h\]")
        self.assertTrue(said.endswith("\npianotool flash: error: unrecognized arguments: --frob\n"),
                        said[-100:])
        # the program inside is a factory file, and the page has no other
        status, said = self.send("/job", "flash\n--raw")
        self.assertEqual(status, 400)
        self.assertTrue(said.endswith("\npianotool flash: error: --raw goes with a file\n"),
                        said[-100:])
        self.assertEqual(self.job()["state"], "")


WHICH_FILE = "which file is it? (?name= with the file, or ?library=)\n"

def scl(what, *notes):
    """A scale file: what it says it is (text, or the bytes of it), and its
    notes."""
    what = what.encode() if isinstance(what, str) else what
    lines = "".join(" %s\n" % note for note in notes)
    return b"! made up\n" + what + ("\n %d\n!\n" % len(notes)).encode() + lines.encode()


NO_SCALE = "line 2 of it: the line that says how many notes there are is missing, or is no number"
NONE_HERE = "%s: that is none of the scales here\n"
NO_SCALES = {"from": "", "credit": "", "refused": 0, "why": [], "scales": []}
CREDIT = "Scala scale archive \u00a9 Manuel Op de Coul, huygens-fokker.org/scala"


class Scales(unittest.TestCase):
    """The scales the page has to choose from (pianotool/src/library.rs):
    the scale files of a directory, or the ones the program was built with,
    which are a pack's.
    What the notes of a file are is ScaleFiles'. This is which files they
    are, what the page is told of each, and that one of them plays as a
    file that a page sent does."""

    # A file's name, what it says it is and its notes; and what the page is
    # told of it: that, how the scale is made (3 equal steps, 1 ratios,
    # 0 cents, 2 some of either), and the notes in thousandths of a cent.
    # They are in the order that the page gets them in.
    ONE = ("2/1",)
    FILES = (
        ("all cents.scl", "", ("100.0", "350.5", "1200.0"), "", 0, [100000, 350500, 1200000]),
        ("almost.scl", "its steps differ by a hundredth of a cent",
         ("240.005", "480.0", "720.0", "960.0", "1200.0"),
         "its steps differ by a hundredth of a cent", 3, [240005, 480000, 720000, 960000, 1200000]),
        ("B.scl", "upper", ONE, "upper", 3, [1200000]),
        ("b.scl", "lower", ONE, "lower", 3, [1200000]),
        ("cents.scl", "cents, and the period as most files write it", ("100.0", "350.5", "2/1"),
         "cents, and the period as most files write it", 0, [100000, 350500, 1200000]),
        ("Edo5.SCL", "five equal", ("240.0", "480.0", "720.0", "960.0", "2/1"),
         "five equal", 3, [240000, 480000, 720000, 960000, 1200000]),
        ("equal ratios.scl", "octaves", ("2/1", "4/1"), "octaves", 3, [1200000, 2400000]),
        ("fifths.scl", "Fifths and octaves", ("3/2", "2/1"), "Fifths and octaves", 1,
         [701955, 1200000]),
        ("mixed.scl", "some of either", ("9/8", "400.0", "2/1"), "some of either", 2,
         [203910, 400000, 1200000]),
        ("nearly.scl", "its steps differ by more", ("240.015", "480.0", "720.0", "960.0", "1200.0"),
         "its steps differ by more", 0, [240015, 480000, 720000, 960000, 1200000]),
        ("octave.scl", "one note", ONE, "one note", 3, [1200000]),
        ("period in cents.scl", "the other way round", ("3/2", "1200.0"), "the other way round", 2,
         [701955, 1200000]),
        # what a file says it is, is bytes: Latin-1 as the archive's are (and Windows'
        # letters where Latin-1 has none), or UTF-8; one line of it, and not all of a long one
        ("told 1.scl", b"\xe9t\xe9  de\tla   musique ", ONE, "\u00e9t\u00e9 de la musique", 3,
         [1200000]),
        ("told 2.scl", b"it\x92s \x80 \x8d \x9f", ONE, "it\u2019s \u20ac ? \u0178", 3, [1200000]),
        ("told 3.scl", "\u266f and \u266d", ONE, "\u266f and \u266d", 3, [1200000]),
        ("told 4.scl", b"a\x01b\x7fc\x81d\xa0e", ONE, "a?b?c?d\u00a0e", 3, [1200000]),
        ("told 5.scl", "a\u0085b\u2028c\u2029d\x1be", ONE, "a?b?c?d?e", 3, [1200000]),
        ("told 6.scl", "x" * 300, ONE, "x" * 200, 3, [1200000]),
        ("told 7.scl", "y" * 199 + " z", ONE, "y" * 199, 3, [1200000]),
    )

    def setUp(self):
        Parts.made = []
        self.addCleanup(self.end_parts)
        self.parts = Parts()
        self.dir = tempfile.TemporaryDirectory()
        self.addCleanup(self.dir.cleanup)
        self.here = self.dir.name

    def end_parts(self):
        for one in Parts.made:
            one.end()
        Parts.made = []

    def put(self, name, data):
        with open(os.path.join(os.fsencode(self.here), os.fsencode(name)), "wb") as f:
            f.write(data)

    def taken(self, path=None):
        """How many scales the directory has for the program."""
        return self.parts.call("scales", hexed(path or self.here))

    def refused(self, path=None):
        """Why the directory is none to take scales from."""
        with self.assertRaises(flash_tile.Failure) as raised:
            self.taken(path)
        return str(raised.exception)

    def page(self):
        """A page's server with the scales taken last; its port."""
        return self.parts.call("serve", "0")["port"]

    def listing(self, port=None):
        status, kind, body = fetch(port or self.page(), "/scales")
        self.assertEqual((status, kind), (200, "application/json"))
        return json.loads(body)

    def listed(self, scales, why=()):
        """What the page is sent of this directory, with these scales."""
        return {"from": self.here, "credit": "", "refused": len(why), "why": list(why),
                "scales": [list(one) for one in scales]}

    def test_the_scales_of_a_directory(self):
        names = [one[0] for one in self.FILES]
        self.assertEqual(names, sorted(names, key=lambda name: (name.lower(), name)))
        for name, what, notes, told, made, cents in reversed(self.FILES):
            self.put(name, scl(what, *notes))
        self.assertEqual(self.taken(), len(self.FILES))
        port = self.page()
        self.assertEqual(self.listing(port),
                         self.listed([name, told, made, cents]
                                     for name, what, notes, told, made, cents in self.FILES))
        # as it is sent: nothing in it but the numbers and the texts
        body = fetch(port, "/scales")[2]
        self.assertTrue(body.startswith(b'{"from":"%s","credit":"","refused":0,"why":[],"scales":'
                                        b'[["all cents.scl","",0,[100000,350500,1200000]],["almost'
                                        % self.here.encode()), body[:200])
        # the page's own, and nobody else's, as the rest of what there is to get
        self.assertEqual(fetch(port, "/scales?now=1")[2], body)
        self.assertEqual(fetch(port, "/scales", headers={"Host": "evil.example"})[0], 403)
        self.assertEqual(fetch(port, "/scales/")[0], 404)
        self.assertEqual(fetch(port, "/scales/fifths.scl")[0], 404)
        self.assertEqual(send(port, "/scales")[0], 404)

    def test_with_no_scales(self):
        port = self.page()
        self.assertEqual(fetch(port, "/scales"),
                         (200, "application/json", packed(NO_SCALES).encode()))
        self.assertEqual(send(port, "/scale?library=fifths.scl"),
                         (400, NONE_HERE % "fifths.scl"))

    def test_what_else_is_in_the_directory(self):
        self.put("fifths.scl", test_play.FIFTHS)
        self.put("notes.txt", test_play.FIFTHS)
        self.put("scl", test_play.FIFTHS)
        self.put("fifths.scl.old", test_play.FIFTHS)
        inner = os.path.join(self.here, "dir.scl")
        os.mkdir(inner)
        with open(os.path.join(inner, "inner.scl"), "wb") as f:
            f.write(test_play.FIFTHS)
        # what is no file to read to its end is not opened: this would never end
        os.mkfifo(os.path.join(self.here, "fifo.scl"))
        os.symlink(os.path.join(self.here, "gone"), os.path.join(self.here, "gone.scl"))
        # a link to a file is that file
        os.symlink(os.path.join(inner, "inner.scl"), os.path.join(self.here, "link.scl"))
        os.symlink(inner, os.path.join(self.here, "linked dir.scl"))
        self.assertEqual(self.taken(), 2)
        fifths = ["Fifths and octaves", 1, [701955, 1200000]]
        self.assertEqual(self.listing(),
                         self.listed([["fifths.scl"] + fifths, ["link.scl"] + fifths]))

    def test_files_that_are_no_scales(self):
        most = test_play.FIFTHS + b"!" * ((1 << 18) - len(test_play.FIFTHS))
        self.put("bad.scl", b"nothing\n")
        self.put("empty.scl", b"")
        self.put("most.scl", most)
        self.put("more.scl", most + b"!")
        self.put("far more.scl", most * 5)
        self.put("no notes.scl", scl("no notes"))
        why = ["bad.scl: " + NO_SCALE,
               "empty.scl: line 1 of it: the line that says how many notes there are is missing, "
               "or is no number",
               "far more.scl: it cannot be read, or is longer than a scale file is",
               "more.scl: it cannot be read, or is longer than a scale file is",
               "no notes.scl: line 3 of it: it has no note but the first"]
        scales = [["most.scl", "Fifths and octaves", 1, [701955, 1200000]]]
        if os.geteuid() != 0:           # there is nothing that root cannot read
            self.put("unreadable.scl", test_play.FIFTHS)
            os.chmod(os.path.join(self.here, "unreadable.scl"), 0)
            why.append("unreadable.scl: it cannot be read")
        self.assertEqual(self.taken(), 1)
        port = self.page()
        self.assertEqual(self.listing(port), self.listed(scales, why))
        # and none of them is there to play
        for name in ("bad.scl", "more.scl", "unreadable.scl"):
            self.assertEqual(send(port, "/scale?library=" + name), (400, NONE_HERE % name))

    def test_more_that_are_no_scales_than_the_page_is_told_of(self):
        for i in range(105):
            self.put("%03d.scl" % i, b"nothing\n")
        self.put("fifths.scl", test_play.FIFTHS)
        self.assertEqual(self.taken(), 1)
        listing = self.listing()
        self.assertEqual((listing["refused"], len(listing["scales"])), (105, 1))
        self.assertEqual(listing["why"], ["%03d.scl: %s" % (i, NO_SCALE) for i in range(100)])

    def test_the_names_of_files(self):
        """A name is shown as a file's that a page sends is: see
        MonitorPage.test_a_scale_file. Two files can be shown the same
        then, and the first of them is the one."""
        for name, what in (("a?b.scl", "second"), ("a\rb.scl", "third"), ("a\nb.scl", "first"),
                           ("n" * 150 + ".scl", "long"), ("n" * 100 + "m.scl", "as long"),
                           (" spaced.scl", "spaced"), ("\u266f one.scl", "sharp"),
                           (b"\xff.scl", "bytes"), ("C:\\scales\\d.scl", "from elsewhere"),
                           (".scl", "no more of a name"), ("A?B.scl", "upper")):
            self.put(name, scl(what, "2/1"))
        self.assertEqual(self.taken(), 8)
        port = self.page()
        listing = self.listing(port)
        self.assertEqual([one[:2] for one in listing["scales"]],
                         [[".scl", "no more of a name"], ["A?B.scl", "upper"], ["a?b.scl", "first"],
                          ["d.scl", "from elsewhere"], ["n" * 100, "as long"],
                          ["spaced.scl", "spaced"], ["\u266f one.scl", "sharp"],
                          ["\ufffd.scl", "bytes"]])
        self.assertEqual((listing["refused"], listing["why"]),
                         (3, ["a?b.scl: there is another file of that name"] * 2
                          + ["n" * 100 + ": there is another file of that name"]))
        # by the name that is shown, the file that is shown plays
        self.parts.model("settings", "harmonic", "divisions = 12", "base = 48")
        for asked, name, told in (("a%3Fb.scl", "a?b.scl", "first"),
                                  ("a%0Ab.scl", "a?b.scl", "first"),
                                  ("a%0Db.scl", "a?b.scl", "first"),
                                  ("A%3FB.scl", "A?B.scl", "upper"),
                                  ("n" * 100, "n" * 100, "as long"),
                                  ("n" * 150 + ".scl", "n" * 100, "as long"),
                                  ("%E2%99%AF%20one.scl", "\u266f one.scl", "sharp"),
                                  ("%EF%BF%BD.scl", "\ufffd.scl", "bytes"),
                                  ("%ff.scl", "\ufffd.scl", "bytes"),
                                  ("some%2Fwhere%5Cd.scl", "d.scl", "from elsewhere"),
                                  ("%20spaced.scl%20", "spaced.scl", "spaced"),
                                  (".scl", ".scl", "no more of a name")):
            status, said = send(port, "/scale?library=" + asked)
            self.assertEqual((status, said.split(", ")[0]), (200, "plays %s (%s" % (name, told)),
                             asked)

    def test_one_of_them_plays_as_a_file_that_is_sent_does(self):
        self.put("fifths.scl", test_play.FIFTHS)
        self.put("Edo5.SCL", scl("five equal", "240.0", "480.0", "720.0", "960.0", "2/1"))
        self.put("bad.scl", b"nothing\n")
        self.assertEqual(self.taken(), 2)
        port = self.page()
        page = Sounds(port)
        self.addCleanup(page.close)
        page.next()
        self.parts.model("settings", "harmonic", "divisions = 12", "base = 48")
        self.assertEqual(page.next(), {"lines": ["alloff"] + AS_THE_HUB, "voice": PLANNED})
        fifths = "fifths.scl (Fifths and octaves, 2 notes to 1200 cents)"
        plays = "plays %s, harmonic 1 1, from note 48 (the tuning chosen here)"
        notes = ["alloff", "tuning notes 701.955 1200", "base 48"]
        shown = dict(PLANNED, plays=plays % fifths, own=dict(PLANNED["own"], tuning=True),
                     plan={"equal": None, "period": "1200", "scale": fifths, "steps": [1, 1],
                           "base": "48", "notes": [0, 701955]})

        def nothing_new():
            self.assertEqual(send(port, "/voice", "panic"), (200, ""))
            self.assertEqual(page.next(), {"lines": ["alloff"]})

        self.assertEqual(send(port, "/scale?library=fifths.scl"), (200, plays % fifths + "\n"))
        self.assertEqual(page.next(), {"lines": notes, "voice": shown})
        # the file itself, sent, is the same again: nothing new to the instrument
        self.assertEqual(send(port, "/scale?name=fifths.scl", test_play.FIFTHS),
                         (200, plays % fifths + "\n"))
        nothing_new()
        # another; what is sent with a name of the library's is not looked at
        status, said = send(port, "/scale?after=1&library=x%2FEdo5.SCL&more", b"nothing\n")
        self.assertEqual((status, said.split(", harmonic")[0]),
                         (200, "plays Edo5.SCL (five equal, 5 notes to 1200 cents)"))
        self.assertEqual(page.next()["lines"],
                         ["alloff", "tuning notes 240 480 720 960 1200", "base 48"])
        self.assertEqual(send(port, "/scale?library=fifths.scl")[0], 200)
        self.assertEqual(page.next(), {"lines": notes, "voice": shown})
        # what is none of them, by the name as it would be shown. A name is its letters
        for asked, name in (("fifth.scl", "fifth.scl"), ("FIFTHS.SCL", "FIFTHS.SCL"),
                            ("edo5.scl", "edo5.scl"), ("bad.scl", "bad.scl"), ("fifths", "fifths"),
                            ("fifths.scl%00", "fifths.scl?"), ("..%2F..%2Fetc%2Fpasswd", "passwd"),
                            ("notes.txt", "notes.txt"), ("n" * 200, "n" * 100)):
            self.assertEqual(send(port, "/scale?library=" + asked, test_play.FIFTHS),
                             (400, NONE_HERE % name), asked)
        # which file it is, is said one way or the other
        for path in ("/scale?library=", "/scale?library=%20", "/scale?library",
                     "/scale?library=a%2F", "/scale?Library=fifths.scl",
                     "/scale?name=fifths.scl&library=fifths.scl",
                     "/scale?library=fifths.scl&name=more.scl", "/scale?libraries=fifths.scl"):
            self.assertEqual(send(port, path, test_play.FIFTHS), (400, WHICH_FILE), path)
        # and who may not, as for a job
        for more in ({"token": None}, {"origin": "http://evil.example"}, {"host": "evil.example"}):
            self.assertEqual(send(port, "/scale?library=Edo5.SCL", **more)[0], 403)
        self.assertEqual(fetch(port, "/scale?library=Edo5.SCL")[0], 404)
        nothing_new()

    def test_what_is_no_directory_of_scales(self):
        missing = os.path.join(self.here, "none")
        self.assertEqual(self.refused(missing), "%s: No such file or directory" % missing)
        self.put("notes.txt", test_play.FIFTHS)
        a_file = os.path.join(self.here, "notes.txt")
        self.assertEqual(self.refused(a_file), "%s: Not a directory" % a_file)
        nothing = "%s: there is no scale file (.scl) in it" % self.here
        self.assertEqual(self.refused(), nothing)
        os.mkdir(os.path.join(self.here, "dir.scl"))
        with open(os.path.join(self.here, "dir.scl", "inner.scl"), "wb") as f:
            f.write(test_play.FIFTHS)
        self.assertEqual(self.refused(), nothing)
        # files that are no scales are some: the page says what they are
        self.put("bad.scl", b"nothing\n")
        self.assertEqual(self.taken(), 0)
        self.assertEqual(self.listing(), self.listed([], ["bad.scl: " + NO_SCALE]))
        # what was taken stays when the next is refused
        self.put("fifths.scl", test_play.FIFTHS)
        self.assertEqual(self.taken(), 1)
        self.refused(missing)
        self.assertEqual(self.listing()["scales"],
                         [["fifths.scl", "Fifths and octaves", 1, [701955, 1200000]]])

    def test_no_more_files_than_so_many(self):
        for i in range(20000):
            self.put("%05d.scl" % i, b"")
        self.put("more.txt", b"")
        os.mkdir(os.path.join(self.here, "dir.scl"))
        self.assertEqual(self.taken(), 0)
        self.assertEqual(self.listing()["refused"], 20000)
        self.put("one more.scl", b"")
        self.assertEqual(self.refused(),
                         "%s: it has more scale files than are taken (20000)" % self.here)

    def test_no_more_bytes_than_so_many(self):
        most = b"!" * (1 << 18)
        for i in range(256):
            self.put("%03d.scl" % i, most)
        self.put("more.txt", most)
        self.assertEqual(self.taken(), 0)
        self.put("one more.scl", b"!")
        self.assertEqual(self.refused(), "%s: its scale files are more than are taken (67108864 "
                         "bytes)" % self.here)

    # A pack that is made up: two scales and a file that is none, and what a
    # page is told of the two.
    WHOSE = "Some scales \u00a9 Somebody, some.where/scales"
    EDO5 = ["Edo5.scl", "five equal", 3, [240000, 480000, 720000, 960000, 1200000]]
    FIFTHS = ["fifths.scl", "Fifths and octaves", 1, [701955, 1200000]]
    FIFTHS_FILE = scl("Fifths and octaves", "3/2", "2/1")

    def a_pack(self):
        five = scl("five equal", "240.0", "480.0", "720.0", "960.0", "2/1")
        return scales_pack.pack({"fifths.scl": self.FIFTHS_FILE, "Edo5.scl": five,
                                 "none.scl": b"nothing\n"}, self.WHOSE)

    def of_pack(self, pack):
        """How many scales the program has of this pack, and what a page is
        sent of them."""
        count = self.parts.call("pack", pack.hex() or "-")
        return count, self.listing()

    def both(self, **other):
        """What a page is sent of the pack's two scales, and no more."""
        return dict({"from": "", "credit": self.WHOSE, "refused": 0, "why": [],
                     "scales": [self.EDO5, self.FIFTHS]}, **other)

    def test_a_pack(self):
        """What the program reads of a pack that is not the one inside it:
        one as the script writes it (tools/scales_pack.py)."""
        count = self.parts.call("pack", self.a_pack().hex())
        port = self.page()
        self.assertEqual((count, self.listing(port)),
                         (2, self.both(refused=1, why=["none.scl: " + NO_SCALE])))
        self.parts.model("settings", "harmonic", "divisions = 12", "base = 48")
        said = send(port, "/scale?library=fifths.scl")
        self.assertEqual((said[0], said[1].split(" (")[0]), (200, "plays fifths.scl"))
        self.assertEqual(send(port, "/scale?name=fifths.scl", self.FIFTHS_FILE), said)
        self.assertEqual(send(port, "/scale?library=none.scl"), (400, NONE_HERE % "none.scl"))

    def test_a_pack_that_is_cut_short_is_the_files_before_that(self):
        pack = self.a_pack()
        at = pack.index(b"none.scl\n")
        for cut in (pack[:-1], pack[:at + len(b"none.scl\n8")], pack[:at + len(b"none.scl")],
                    pack[:at + 4], pack[:at]):
            with self.subTest(cut=len(cut)):
                self.assertEqual(self.of_pack(cut), (2, self.both()))
        self.assertEqual(self.of_pack(pack[:at - 1]), (1, self.both(scales=[self.EDO5])))

    def test_what_does_not_go_on_as_a_pack_ends_it(self):
        pack, more = self.a_pack(), self.FIFTHS_FILE
        before = pack[:pack.index(b"none.scl\n")]
        for after in (b"x.scl\nmany\n" + more, b"x.scl\n-1\n" + more, b"x.scl\n\n" + more,
                      b"x.scl\n%d\n" % (len(more) + 1) + more, b"x.scl\n1e1\n" + more,
                      b"\xff.scl\n%d\n" % len(more) + more, b"x.scl\n"):
            with self.subTest(after=after[:12]):
                self.assertEqual(self.of_pack(before + after), (2, self.both()))
        # and what does go on is one more
        self.assertEqual(self.of_pack(before + b"x.scl\n%d\n" % len(more) + more)[0], 3)

    def test_what_does_not_begin_as_a_pack_has_nothing(self):
        pack = self.a_pack()
        rest = pack[pack.index(b"Edo5.scl\n"):]
        whose = self.WHOSE.encode()
        for data in (b"", b"piano scales 2", b"piano scales 2\n", b"piano scales 2\n" + whose,
                     b"piano scales 1\n" + rest, b"piano scales 1\n" + whose + b"\n" + rest,
                     b"Piano scales 2\n" + whose + b"\n" + rest, b"\n" + pack,
                     b"piano scales 2\r\n" + whose + b"\r\n" + rest,
                     b"piano scales 2\n\xa9 in other letters\n" + rest):
            with self.subTest(data=data[:40]):
                self.assertEqual(self.of_pack(data), (0, NO_SCALES))

    def test_whose_the_scales_of_a_pack_are(self):
        """The pack says it, in its second line, and the page is told that:
        as much of it as can be shown."""
        pack = self.a_pack()
        rest = pack[pack.index(b"Edo5.scl\n"):pack.index(b"none.scl\n")]
        for line, credit in ((b"theirs", "theirs"), (b"  theirs \t", "theirs"), (b"", ""),
                             (b"a\x01b\x7fc\r", "a?b?c"),
                             ("a\u0085b\u2028c\u2029d".encode(), "a?b?c?d"),
                             ("a\x1fb\x9fc\xa0d".encode(), "a?b?c\xa0d"),
                             (b"x" * 300, "x" * 200), (b"y" * 199 + b" z", "y" * 199),
                             ("of/a\\place \u00a9".encode(), "of/a\\place \u00a9")):
            with self.subTest(line=line[:20]):
                self.assertEqual(self.of_pack(b"piano scales 2\n" + line + b"\n" + rest),
                                 (2, self.both(credit=credit)))
        # a pack with no scale in it is nobody's
        none = scales_pack.pack({"none.scl": b"nothing\n"}, self.WHOSE)
        self.assertEqual(self.of_pack(none),
                         (0, dict(NO_SCALES, refused=1, why=["none.scl: " + NO_SCALE])))

    def test_the_files_of_a_pack_in_any_order_and_one_name_twice(self):
        pack = self.a_pack()
        head = pack[:pack.index(b"Edo5.scl\n")]
        five = pack[len(head):pack.index(b"fifths.scl\n")]
        fifths = pack[pack.index(b"fifths.scl\n"):pack.index(b"none.scl\n")]
        again = b"fifths.scl\n8\nnothing\n"
        self.assertEqual(self.of_pack(head + fifths + again + five),
                         (2, self.both(refused=1,
                                       why=["fifths.scl: there is another file of that name"])))

    def test_the_scales_inside(self):
        """The ones the program was built with: the files of the pack that
        is in this repository (pianotool/scales.pack, which tools/
        scales_pack.py made of the Scala scale archive), and whose they are
        as that pack says it."""
        with open(os.path.join(HERE, "..", "pianotool", "scales.pack"), "rb") as f:
            credit, files = scales_pack.unpack(f.read())
        self.assertEqual(credit, CREDIT)
        count = self.parts.call("scales")
        port = self.page()
        listing = self.listing(port)
        reader = subprocess.Popen([PIANOTOOL, "--served", "scale"], stdin=subprocess.PIPE,
                                  stdout=subprocess.PIPE)
        self.addCleanup(end_model, reader)
        scales, why = [], []
        for name, data in files:
            reader.stdin.write(("%s %s\n" % (hexed(name), data.hex() or "-")).encode())
            reader.stdin.flush()
            read = json.loads(reader.stdout.readline())
            if "refused" in read:
                why.append((name, read["refused"]))
            else:
                scales.append((name, read))
        self.assertEqual(count, len(scales))
        self.assertGreater(count, 0)
        self.assertEqual((listing["from"], listing["credit"], listing["refused"], listing["why"]),
                         ("", CREDIT, len(why), [said for name, said in why[:100]]))
        self.assertEqual([one[0] for one in listing["scales"]], [name for name, read in scales])
        for (name, told, made, cents), (_, read) in zip(listing["scales"], scales):
            self.assertEqual(len(cents), len(read["cents"]), name)
            self.assertEqual(cents, [round(float(one) * 1000) for one in read["cents"]], name)
            self.assertIn(made, (0, 1, 2, 3), name)
            # what it says it is: all of it, where the script's way has all of it
            what = read["what"]
            if "?" not in what and len(what) < 199:
                self.assertEqual(told, " ".join(what.split()), name)
        # and one of them is the file that it is in the pack
        self.parts.model("settings", "harmonic", "divisions = 12", "base = 48")
        name = scales[len(scales) // 2][0]
        asked = urllib.parse.quote(name)
        said = send(port, "/scale?library=" + asked)
        self.assertEqual((said[0], said[1].split(" (")[0]), (200, "plays " + name))
        self.assertEqual(send(port, "/scale?name=" + asked, dict(files)[name]), said)
        for name, said in why[:3]:
            self.assertEqual(send(port, "/scale?library=" + urllib.parse.quote(name)),
                             (400, NONE_HERE % name))

    def test_a_narrow_scale_can_use_its_named_layout_as_custom_steps(self):
        self.put("narrow.scl", scl("A narrow period", "0.1"))
        self.assertEqual(self.taken(), 1)
        self.parts.model("settings", "harmonic 4 7", *test_play.get())
        port = self.page()
        listener = RemoteListener(self.parts, self.parts.call("join_sound"))
        listener.get_nowait()
        self.assertEqual(send(port, "/scale?library=narrow.scl")[0], 200)
        a, b = listener.get_nowait()["voice"]["plan"]["steps"]
        self.assertEqual((a, b), (3863, 7020))
        self.assertEqual(send(port, "/voice", f"steps {a} {b}")[0], 200)
        voice = listener.get_nowait()["voice"]
        self.assertEqual((voice["plan"]["steps"], voice["own"]["layout"]), ([a, b], "steps"))

    def test_the_scripts_twin_has_no_such_option(self):
        # tools/monitor.py has no scales to choose from, and `--served monitor` is that
        with contextlib.redirect_stderr(io.StringIO()) as said, \
                self.assertRaises(SystemExit) as raised:
            served("monitor", monitor.main)(["--scales", self.here], stream=io.StringIO())
        self.assertEqual(raised.exception.code, 2)
        self.assertIn("error: unrecognized arguments: --scales", said.getvalue())

NO_FAKE = "cannot open fake: No such file or directory"


class OnePort(test_update.FakePort):
    """The hub's port, which one at a time has."""

    def __init__(self, world):
        if any(port.is_open for port in world.ports):
            raise AssertionError("the port was opened while it was open")
        super().__init__(world)


CTRL_C = ("Ctrl-C: this goes on to its end, and then the program ends. Ctrl-C again stops "
          "it now.")


class Heard(io.StringIO):
    """What the program says in its terminal, and a test that is told each
    line as it comes: the program waits for its world then."""

    def __init__(self, hear):
        super().__init__()
        self.hear = hear

    def write(self, text):
        count = super().write(text)
        self.hear(text.rstrip("\n"))
        return count


class Jobs:
    """What the page asks to have done, with the simulator's keyboard and
    its clock. What the page does, the test does at a moment of that clock:
    the program has asked its world for something then and waits for it,
    and its server answers meanwhile."""

    def run_page(self, ms, steps, stop=None, hear=None, args=(), **more):
        """The program for so long, with a page that does `steps`: so many
        milliseconds in, what (it is given the page's port). The exit code
        and what the terminal has. `hear` is given each line of the
        terminal's as it comes, and the page's port. `args`: more of its
        command line. `more`: its find_hub."""
        w = self.world
        out = Heard(lambda line: hear(line, port())) if hear else io.StringIO()
        end = w.ms + ms

        def port():
            return int(re.search(r"http://127\.0\.0\.1:(\d+)/", out.getvalue()).group(1))

        for at, what in steps:
            w.after(at, lambda what=what: what(port()))
        code = monitor.main(["--http-port", "0", "--port", "fake"] + list(args),
                            open_port=lambda name: self.Port(w), stream=out,
                            stop=stop or (lambda: w.ms >= end), **more)
        for one in w.ports:
            self.assertFalse(one.is_open, "a port was left open")
        return code, out.getvalue().splitlines()

    def usb(self):
        """This world with USB devices in it: test_dfu's, on this clock."""
        class Devices(test_dfu.World):
            clock = property(lambda devices: flash_tile.now(), lambda devices, value: None)

        devices = Devices()
        patch = mock.patch.object(Usb, "answer", devices.usb)
        patch.start()
        self.addCleanup(patch.stop)
        return devices

    Port = OnePort

    def types(self, got, line):
        """A step: the page sends a line for the console. What it gets comes
        into `got` when it comes: the program has to go on for that."""
        def step(port):
            thread = threading.Thread(target=lambda: got.append(send(port, "/console", line)),
                                      daemon=True)
            thread.start()
            self.addCleanup(thread.join, 30)
            time.sleep(0.3)             # the program has it by now
        return step

    def has(self, got):
        """A step: the page has its answer by now."""
        return lambda port: until(lambda: got, 5.0)

    def clock(self, marks, *moments):
        """Steps that keep how many lines the hub was sent by then."""
        return [(at, lambda port: marks.append((self.world.ms, len(self.world.typed_lines))))
                for at in moments]

    def looks(self, seen, *moments):
        """Steps that keep what the page would see at those moments: the
        job, and the keyboard's state."""
        def look(at):
            return lambda port: seen.__setitem__(
                at, (job_of(port), json.loads(fetch(port, "/state")[2])))

        return [(at, look(at)) for at in moments]

    def slot_b(self):
        """Do all of them run the program that an update gave them?"""
        return [self.world.chip(node).slot for node in (0, 1, 2, "h")] == ["b"] * 4

    def test_a_look_at_the_programs(self):
        w = self.start()
        seen = {}

        def ask(port):
            seen["sent"] = send(port, "/job", "update\n--check")
            seen["asked"] = job_of(port)["state"]
            seen["typed"] = len(w.typed_lines)

        code, said = self.run_page(12000, self.looks(seen, 1000, 2100, 9000, 10600) + [
            (2000, ask), (10200, lambda port: w.pipe("v 0 3 65535 30"))])
        self.assertEqual(code, 0, said)
        self.assertEqual(seen["sent"], (200, "ok\n"))
        self.assertEqual(seen["asked"], "waiting")
        job, state = seen[1000]
        self.assertEqual((job["state"], state["connected"], state["posmode"]), ("", True, "2"))
        # It is begun before the keyboard is looked at again, and it has the
        # hub as it was found: the monitor has put back what it changed.
        job, state = seen[2100]
        self.assertEqual((job["state"], job["job"]), ("running", "update --check"))
        self.assertEqual((state["connected"], state["why"]),
                         (False, "`update --check` is running"))
        self.assertEqual(len(state["tiles"]), 3)            # as they were last seen
        typed = w.typed_lines
        begun = typed.index("tset 2 posmode 0")
        self.assertEqual(typed[seen["typed"]:begun + 1],        # and nothing before that
                         ["depth off", "events off", "tiles", "tset 0 posmode 0",
                          "tset 1 posmode 0", "tset 2 posmode 0"])
        self.assertNotIn("depth on", typed[begun:begun + 5])
        # What it said is on the page and in the terminal.
        job, state = seen[9000]
        self.assertEqual((job["state"], job["code"], job["progress"], job["question"]),
                         ("done", 0, "", None))
        self.assertEqual(job["lines"][-1], "--check: nothing was changed")
        self.assertRegex(said[1], "^piano hub, firmware ")
        self.assertEqual(said[2], "the page asks for `update --check`")
        self.assertEqual(said[3:], job["lines"] + [said[1], "stopped"])
        # And the keyboard is looked at again, as before.
        self.assertEqual((state["connected"], state["posmode"], len(state["tiles"])),
                         (True, "2", 3))
        job, state = seen[10600]
        self.assertEqual([depth for tile, key, depth in state["depth"]], [255])
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"] * 2)
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))
        self.assertFalse(self.slot_b())

    # ---- The hub's first program: over USB, to a chip that is no hub yet.

    def rom_and_no_hub(self):
        """A hub whose chip is in its ROM: no serial port for the monitor,
        and on USB a device that takes programs (test_dfu's imitation)."""
        w = self.start(fed=False)
        w.pipe("p 0 h")
        w.run(100)
        devices = self.usb()
        return w, devices, devices.rom()

    def hubs_file(self):
        with open(test_dfu.HUB_FACTORY, "rb") as f:
            data = f.read()
        image = test_dfu.mkimage.parse_factory(data)
        return data, ("program: the hub's factory file inside this program, 258048 bytes: the "
                      "bootloader, and in slot A the hub's program, version %04x, crc %08x"
                      % (image.version, image.crc))

    def test_the_hubs_first_program(self):
        """The page's job gives the chip its program, the ROM starts it,
        and the keyboard is on the page: nothing was typed at a terminal."""
        w, devices, rom = self.rom_and_no_hub()
        data, program = self.hubs_file()
        seen = {}

        def find_hub():
            """Its serial port is there a second and a half after the ROM
            let go of the chip."""
            if rom.started is None or flash_tile.now() < rom.started + 1.5:
                raise flash_tile.Failure(test_dfu.NO_HUB)
            if "back" not in seen:
                seen["back"] = True
                w.pipe("p 1 h")
            return "fake"

        code, said = self.run_page(20000, self.looks(seen, 1000, 4000, 9000, 12000, 19000) + [
            (2000, lambda port: seen.__setitem__("sent", send(port, "/job", "hub")))],
            find_hub=find_hub)
        self.assertEqual(code, 0, said)
        self.assertEqual(seen["sent"], (200, "ok\n"))
        job, state = seen[1000]
        self.assertEqual((job["state"], state["connected"], state["why"]), ("", False, NO_FAKE))
        for at, progress in ((4000, r"^erasing sector \d+ of 126$"),
                             (9000, r"^writing \d+ of 258048 bytes$"),
                             (12000, r"^waiting for the hub$")):
            job, state = seen[at]
            self.assertEqual((job["state"], job["job"]), ("running", "hub"), at)
            self.assertRegex(job["progress"], progress)
            self.assertEqual((state["connected"], state["why"]), (False, "`hub` is running"))
        job, state = seen[19000]
        self.assertEqual((job["state"], job["code"], job["progress"]), ("done", 0, ""))
        lines = job["lines"]
        self.assertEqual(lines[:5] + lines[8:], [
            program, test_dfu.CHIP, test_dfu.WORDS, test_dfu.PART, test_dfu.ANSWERS,
            test_dfu.STARTS, "the hub runs its program: its serial port is fake"])
        for line, wanted in zip(lines[5:8], (
                r"^erased 126 sectors, 0x08000000 to 0x0803efff \(5\.\d s\)$",
                r"^wrote 258048 bytes \(\d\.\d s\)$",
                r"^read back 258048 bytes: the same \(0\.\d s\)$")):
            self.assertRegex(line, wanted)
        # The chip has the file, and was asked as its documents have it.
        self.assertEqual(bytes(rom.flash[:len(data)]), data)
        self.assertEqual(rom.requests(), test_dfu.requests())
        self.assertEqual((rom.early, rom.wrong, devices.open), ([], [], None))
        # The terminal has what the page has, and then the hub.
        looking = "no hub yet: %s (looking for it; Ctrl-C ends)" % NO_FAKE
        self.assertEqual(said[1:3], [looking, "the page asks for `hub`"])
        self.assertEqual(said[3:3 + len(lines)], lines)
        rest = [line for line in said[3 + len(lines):] if line != looking]
        self.assertRegex(rest[0], "^piano hub, firmware ")
        self.assertEqual(rest[1:], ["stopped"])
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))

    def test_the_hubs_first_program_is_stopped(self):
        w, devices, rom = self.rom_and_no_hub()
        seen = {}
        code, said = self.run_page(9000, self.looks(seen, 5300, 8000) + [
            (2000, lambda port: send(port, "/job", "hub")),
            (5000, lambda port: seen.__setitem__("stop", send(port, "/stop")))])
        self.assertEqual(code, 0, said)
        self.assertEqual(seen["stop"], (200, "ok\n"))
        job, state = seen[5300]                 # at its next wait, which is not long
        self.assertEqual((job["state"], job["code"]), ("done", 130))
        self.assertEqual(job["lines"][4:], [test_dfu.ANSWERS, "stopped", test_dfu.TORN])
        self.assertTrue(60 <= len(rom.erased) <= 75, len(rom.erased))
        self.assertEqual((rom.written, rom.started, rom.early, rom.wrong), ([], None, [], []))
        self.assertIsNone(devices.open)
        job, state = seen[8000]
        self.assertEqual((state["connected"], state["why"]), (False, NO_FAKE))

    def test_the_hubs_first_program_and_a_hub_that_runs(self):
        """It is for a chip in its ROM. A hub that runs is none, is told
        so, and is on the page again as after any job."""
        w = self.start()
        data, program = self.hubs_file()
        devices = self.usb()
        devices.devices.append(test_dfu.Device(0x1209, 0x0001, "1-2", bus=1, address=7))
        seen = {}
        code, said = self.run_page(6000, self.looks(seen, 5000) + [
            (2000, lambda port: send(port, "/job", "hub\n--check"))])
        self.assertEqual(code, 0, said)
        job, state = seen[5000]
        self.assertEqual((job["state"], job["job"], job["code"]), ("done", "hub --check", 1))
        self.assertEqual(job["lines"], [
            program,
            "this computer's USB answers this program: its device 1209:0001 at 1-2 says what "
            "it is, and that is what the system has of it",
            test_dfu.NO_ROM + "\nThe hub that is plugged in runs its program. `bootloader hub` "
            "on its console\nputs it into its ROM without the button; and a newer program for "
            "a hub that\nruns goes through itself: pianotool update."])
        self.assertIsNone(devices.open)
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))

    # ---- The page's console: a line for the hub, between two looks at the
    # keyboard.

    ROUND = ["tiles", "grid", "info 0", "info 1", "info 2", "tget all posmode", "stats"]
    AFTER_A_LINE = ["events on", "depth on", "get", "layout", "power"] + ROUND

    def test_a_line_for_the_console(self):
        w = self.start()
        seen, tiles, wrong, marks = {}, [], [], []
        code, said = self.run_page(
            8000, self.looks(seen, 3700) + self.clock(marks, *range(1000, 8000, 50)) + [
                (2800, self.types(tiles, "tiles")), (3000, self.has(tiles)),
                (3100, lambda port: w.pipe("v 1 9 65535 30")),
                (4900, self.types(wrong, " frob 1\r\n")), (5100, self.has(wrong))])
        self.assertEqual(code, 0, said)
        self.assertEqual(len(tiles), 1)
        status, answer = tiles[0]
        self.assertEqual(status, 200)
        self.assertRegex(answer, r"^0 \w+ at 0,0 [^\n]+\n1 \w+ at [^\n]+\n2 \w+ at [^\n]+\n"
                         r"3 tiles\nok\n$")
        self.assertEqual(sorted(re.findall(r"(?m)^\d (\w+) at ", answer)), sorted(w.ids))
        self.assertEqual(wrong, [(200, "error: no such command (try help)\n")])
        self.assertRegex(said[1], "^piano hub, firmware ")
        self.assertEqual(said[2:], ["the page types `tiles`", "the page types `frob 1`",
                                    "stopped"])
        # The keyboard is as the page has it, whatever was typed: the hub
        # is told again what the monitor needs, and looked at all over.
        typed = w.typed_lines
        asked = [i for i, line in enumerate(typed) if typed[i + 1:i + 2] == ["events on"]][1:]
        self.assertEqual([typed[i] for i in asked], ["tiles", "frob 1"])
        for i in asked:
            self.assertEqual(typed[i - 1], "stats")         # between two looks
            self.assertEqual(typed[i + 1:i + 1 + len(self.AFTER_A_LINE)], self.AFTER_A_LINE)
        job, state = seen[3700]
        self.assertEqual((job["state"], state["connected"], len(state["tiles"])), ("", True, 3))
        self.assertEqual([depth for tile, key, depth in state["depth"]], [255])
        # And the looks come when they would have come: a second after the
        # last, however much of it went by before the line was typed.
        when = {}
        for ms, count in marks:
            for i in range(len(when), count):
                when[i] = ms
        after = {i + 1 + self.AFTER_A_LINE.index("grid") for i in asked}
        looks = [when[i] for i in when if typed[i] == "grid" and i not in after][1:]
        apart = [b - a for a, b in zip(looks, looks[1:])]
        self.assertGreater(len(apart), 5)
        for ms in apart:
            self.assertTrue(950 <= ms <= 1100, (looks, apart))
        typed_at = [when[i] for i in asked]
        last = [max(at for at in looks if at <= one) for one in typed_at]
        self.assertTrue(all(one - at >= 400 for one, at in zip(typed_at, last)), (typed_at, looks))

    def test_lines_at_once_and_what_comes_before_an_error(self):
        class Odd(OnePort):
            """The port of a hub that says more than `error` to `odd`."""
            def write(self, data):
                if not bytes(data).startswith(b"odd"):
                    return super().write(data)
                self.check()
                self.world.typed(data)
                self.world.to_pc += b"one\r\ntwo\r\nerror: not at all\r\n"

        self.Port = Odd
        w = self.start()
        odd, base, tiles = [], [], []

        def three(port):
            for got, line in ((odd, "odd"), (base, "get base"), (tiles, "tiles")):
                self.types(got, line)(port)

        code, said = self.run_page(5000, [(2500, three), (3500, self.has(tiles))])
        self.assertEqual(code, 0, said)
        self.assertEqual(odd, [(200, "one\ntwo\nerror: not at all\n")])
        self.assertEqual(base, [(200, "base = 48\nok\n")])
        self.assertEqual(len(tiles), 1)
        self.assertEqual(said[2:], ["the page types `odd`", "the page types `get base`",
                                    "the page types `tiles`", "stopped"])
        # one after the other, and then the hub is looked at once
        typed = w.typed_lines
        at = typed.index("odd")
        self.assertEqual(typed[at:at + 3 + len(self.AFTER_A_LINE)],
                         ["odd", "get base", "tiles"] + self.AFTER_A_LINE)
        self.assertEqual(typed.count("events on"), 2)

    def test_a_line_for_the_console_and_no_hub(self):
        w = self.start()
        w.pipe("p 0 h")
        w.run(100)
        first, second, third, marks = [], [], [], []
        code, said = self.run_page(11000, self.clock(marks, 2900, 8900) + [
            (2000, self.types(first, "tiles")), (2200, self.has(first)),
            (3000, lambda port: w.pipe("p 1 h")),
            (6000, self.types(second, "version")), (6200, self.has(second)),
            (7000, lambda port: w.pipe("p 0 h")),
            (9000, self.types(third, "tiles")), (9200, self.has(third))])
        self.assertEqual(code, 0, said)
        self.assertEqual(said[1], "no hub yet: %s (looking for it; Ctrl-C ends)" % NO_FAKE)
        self.assertEqual(first, [(409, "there is no hub: %s\n" % NO_FAKE)])
        self.assertEqual(marks[0][1], 0)                    # and nothing was sent anywhere
        self.assertRegex(said[2], "^piano hub, firmware ")
        self.assertEqual(second, [(200, said[2] + "\nok\n")])
        gone = "the hub's serial port has gone (Input/output error)"
        self.assertEqual(said[3:5] + said[6:],
                         ["the page types `version`",
                          "lost the hub: %s (looking for it; Ctrl-C ends)" % gone, "stopped"])
        self.assertRegex(said[5], "^the hub was not there at the end, so it was not left as ")
        self.assertEqual(third, [(409, "there is no hub: %s\n" % NO_FAKE)])
        self.assertEqual(marks[1][1], len(w.typed_lines))

    def test_a_line_that_the_hub_does_not_answer(self):
        class Deaf(OnePort):
            """The port of a hub that hears no `help`."""
            def write(self, data):
                if not bytes(data).startswith(b"help"):
                    return super().write(data)
                self.check()
                self.world.typed(data)

        self.Port = Deaf
        w = self.start()
        seen, first, second, third = {}, [], [], []
        code, said = self.run_page(18000, self.looks(seen, 11000, 14500) + [
            (2000, self.types(first, "help")), (2500, self.types(second, "tiles")),
            (11900, lambda port: self.assertEqual((first, second), ([], []))),
            (12300, self.has(first)), (12301, self.has(second)),
            (15000, self.types(third, "get base")), (15200, self.has(third))])
        self.assertEqual(code, 0, said)
        silent = "the hub's console stopped answering"
        self.assertEqual(first, [(502, "no answer: %s\n" % silent)])
        # the one behind it was not sent: the hub is looked for first
        self.assertEqual(second, [(409, "there is no hub: %s\n" % silent)])
        self.assertEqual(said[2:5], ["the page types `help`",
                                     "lost the hub: %s (looking for it; Ctrl-C ends)" % silent,
                                     said[1]])
        self.assertEqual(said[5:], ["the page types `get base`", "stopped"])
        self.assertEqual(seen[11000][1]["connected"], True)     # it waits for its answer
        job, state = seen[14500]
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))
        self.assertEqual(len(third), 1)
        self.assertRegex(third[0][1], r"^base = \d+\nok\n$")
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))

    # ---- The page's console and the tiles' posmode. The monitor has the
    # tiles at 2 while it runs, and a line that is about their posmode is
    # about their own: they have it while the line is asked.

    BACK = ["tiles"] + ["tset %d posmode 0" % n for n in range(3)]
    AGAIN = ["tget all posmode"] + ["tset %d posmode 2" % n for n in range(3)]
    THEIR_OWN = ("(their own `posmode` is set: `tget` says it, `save` keeps it, and they have\n"
                 "it when pianotool ends. Until then they send the whole travel of their keys\n"
                 "all the same, as with `posmode 2`: the page draws it.)\n")
    NOT_THEIR_OWN = ("not sent. pianotool has the tiles at `posmode 2`, and for a line about "
                     "their\n`posmode` or a `save` of them they get their own back first. Not "
                     "all of them\ntook it; try the line again. The console said: ")

    def in_flash(self, name="posmode"):
        """What every tile has of a setting when its power went and came:
        what its flash has."""
        w = self.world
        for tile in range(3):
            w.power_cycle(tile)
        w.run(3000)
        order = w.tiles()
        said = re.findall(r"^tile (\d+): %s = (\d+)" % name, w.console("tget all " + name, 600),
                          re.M)
        self.assertEqual(len(said), 3)
        return {order[int(n)]: int(value) for n, value in said}

    def around(self, line, after=None):
        """What the hub was sent before a line of the page's and after it,
        up to where the monitor says what it needs. `after`: a line that
        came before the page's, where the monitor asks the same by itself."""
        typed = self.world.typed_lines
        at = typed.index(line, typed.index(after) if after else 0)
        first = max(i for i in range(at) if typed[i] == "stats") + 1
        return typed[first:at], typed[at + 1:typed.index("events on", at)]

    def test_a_save_keeps_the_tiles_own_posmode(self):
        w = self.start()
        seen, step, saved = {}, [], []
        code, said = self.run_page(6000, self.looks(seen, 4500) + [
            (2500, self.types(step, "tset all posstep 9")), (2700, self.has(step)),
            (3100, self.types(saved, "save all")), (3400, self.has(saved)),
            (3900, lambda port: w.pipe("v 1 9 65535 30"))])
        self.assertEqual(code, 0, said)
        self.assertEqual((step, saved), ([(200, "ok\n")], [(200, "ok\n")]))
        self.assertEqual(self.around("tset all posstep 9"), ([], []))
        self.assertEqual(self.around("save all"), (self.BACK, self.AGAIN))
        typed = w.typed_lines
        at = typed.index("events on", typed.index("save all"))
        self.assertEqual(typed[at:at + len(self.AFTER_A_LINE)], self.AFTER_A_LINE)
        # the page has the keys' depth again
        job, state = seen[4500]
        self.assertEqual([depth for tile, key, depth in state["depth"]], [255])
        # and the tiles' flash has what was set, with their own posmode
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))
        self.assertEqual(self.in_flash(), dict.fromkeys(w.ids, 0))
        self.assertEqual(self.in_flash("posstep"), dict.fromkeys(w.ids, 9))

    def test_a_save_of_one_tile_and_of_the_hub(self):
        w = self.start()
        mine = w.tiles().index(w.ids[1])
        one, hub, plain = [], [], []
        code, said = self.run_page(6000, [
            (2500, self.types(one, "save %d" % mine)), (2800, self.has(one)),
            (3500, self.types(hub, "save hub")), (3800, self.has(hub)),
            (4500, self.types(plain, "save")), (4800, self.has(plain))])
        self.assertEqual(code, 0, said)
        self.assertEqual((one, hub, plain), ([(200, "ok\n")], [(200, "ok\n")], [(200, "ok\n")]))
        self.assertEqual(self.around("save %d" % mine), (self.BACK, self.AGAIN))
        # the hub's own flash has nothing of the tiles'
        self.assertEqual(self.around("save hub"), ([], []))
        self.assertEqual(self.around("save"), ([], []))
        self.assertEqual(self.in_flash(), dict.fromkeys(w.ids, 0))

    def test_a_posmode_that_is_set_at_the_console(self):
        w = self.start()
        seen, one, got, saved, zero, bad, two = {}, [], [], [], [], [], []
        code, said = self.run_page(10500, self.looks(seen, 9000) + [
            (2500, self.types(one, "tset all posmode 1")), (2800, self.has(one)),
            (3500, self.types(got, "tget all posmode")), (3800, self.has(got)),
            (4500, self.types(saved, "save all")), (4800, self.has(saved)),
            (5500, self.types(zero, "tset all posmode 0")), (5800, self.has(zero)),
            (6500, self.types(bad, "tset all posmode 7")), (6800, self.has(bad)),
            (7500, self.types(two, " tset  all posmode 2 ")), (7800, self.has(two)),
            (8400, lambda port: w.pipe("v 1 9 65535 30"))])
        self.assertEqual(code, 0, said)
        self.assertEqual(one, [(200, self.THEIR_OWN + "ok\n")])
        self.assertEqual([status for status, text in got], [200])
        self.assertEqual(sorted(got[0][1].splitlines()),
                         ["ok"] + ["tile %d: posmode = 1" % n for n in range(3)])
        self.assertEqual(saved, [(200, "ok\n")])
        self.assertEqual(zero, [(200, self.THEIR_OWN + "ok\n")])
        self.assertEqual([status for status, text in bad], [200])
        self.assertEqual(sorted(bad[0][1].splitlines()),    # the console's words, and no more
                         ["error: 3 failed"] + ["tile %d: value not allowed" % n for n in range(3)])
        self.assertEqual(two, [(200, "ok\n")])              # nothing to say of a 2
        ones = ["tiles"] + ["tset %d posmode 1" % n for n in range(3)]
        self.assertEqual(self.around("tset all posmode 1"), (self.BACK, self.AGAIN))
        self.assertEqual(self.around("tget all posmode", ones[-1]), (ones, self.AGAIN))
        self.assertEqual(self.around("save all"), (ones, self.AGAIN))
        self.assertEqual(self.around("tset all posmode 0"), (ones, self.AGAIN))
        self.assertEqual(self.around("tset all posmode 7"), (self.BACK, self.AGAIN))
        self.assertEqual(self.around("tset  all posmode 2"), (self.BACK, ["tget all posmode"]))
        job, state = seen[9000]
        self.assertEqual([depth for tile, key, depth in state["depth"]], [255])
        # The last that was set is what the tiles are left with, and what
        # was set when `save` came is what their flash has.
        self.assertEqual(w.typed_lines[-3:], ["depth off", "events off", "tiles"])
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 2))
        self.assertEqual(self.in_flash(), dict.fromkeys(w.ids, 1))

    def test_a_tile_that_does_not_take_its_own_posmode_back(self):
        class Stubborn(OnePort):
            """The port of a hub whose tile 1 is deaf to `posmode 0`, for a while."""
            deaf = True

            def write(self, data):
                if not (Stubborn.deaf and bytes(data).startswith(b"tset 1 posmode 0")):
                    return super().write(data)
                self.check()
                self.world.typed(data)
                self.world.to_pc += b"tile 1: no answer\r\nerror: 1 failed\r\n"

        self.Port = Stubborn
        w = self.start()
        first, got, second, marks = [], [], [], []
        code, said = self.run_page(8000, self.clock(marks, 4000) + [
            (2500, self.types(first, "save all")), (2800, self.has(first)),
            (3300, self.types(got, "tget 0 posmode")), (3600, self.has(got)),
            (4200, lambda port: setattr(Stubborn, "deaf", False)),
            (4500, self.types(second, "save all")), (4800, self.has(second))])
        self.assertEqual(code, 0, said)
        refused = [(409, self.NOT_THEIR_OWN + "tile 1: no answer\n")]
        self.assertEqual((first, got, second), (refused, refused, [(200, "ok\n")]))
        # Neither line was sent, and the tiles that took their own have the
        # monitor's again.
        typed = w.typed_lines
        early = typed[:marks[0][1]]
        self.assertEqual([line for line in early if line.startswith(("save", "tget 0"))], [])
        at = typed.index("tset 1 posmode 0")
        self.assertEqual(typed[at - 2:at + 6], self.BACK + ["tget all posmode", "tset 0 posmode 2",
                                                            "tset 2 posmode 2", "events on"])
        self.assertEqual(self.around("save all"), (self.BACK, self.AGAIN))
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))
        self.assertEqual(self.in_flash(), dict.fromkeys(w.ids, 0))

    def test_shutdown_reports_a_posmode_that_was_not_restored(self):
        class Stubborn(OnePort):
            def write(self, data):
                if not bytes(data).startswith(b"tset 1 posmode 0"):
                    return super().write(data)
                self.check()
                self.world.typed(data)
                self.world.to_pc += b"tile 1: no answer\r\nerror: 1 failed\r\n"

        self.Port = Stubborn
        self.start()
        code, said = self.run_page(3200, [])
        modes = self.posmodes()
        unrestored = [ident for ident, mode in modes.items() if mode == 2]
        self.assertEqual(len(unrestored), 1, modes)
        self.assertEqual(code, 1, said)
        self.assertEqual(said[-2:], ["could not restore the tiles' `posmode`: tile 1: no answer",
                                     f"error: could not restore `posmode` on tiles {unrestored[0]} (was 0)"])

    def test_the_console_with_posmode_left_alone(self):
        w = self.start()
        one, got, saved = [], [], []
        code, said = self.run_page(6000, [
            (2500, self.types(one, "tset all posmode 1")), (2800, self.has(one)),
            (3500, self.types(got, "tget all posmode")), (3800, self.has(got)),
            (4500, self.types(saved, "save all")), (4800, self.has(saved))],
            args=["--keep-posmode"])
        self.assertEqual(code, 0, said)
        self.assertEqual((one, saved), ([(200, "ok\n")], [(200, "ok\n")]))
        self.assertEqual(sorted(got[0][1].splitlines()),
                         ["ok"] + ["tile %d: posmode = 1" % n for n in range(3)])
        # the lines as they were typed, and nothing of the monitor's about posmode
        self.assertEqual([line for line in w.typed_lines if "posmode" in line or "save" in line],
                         ["tset all posmode 1", "tget all posmode", "save all"])
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 1))
        self.assertEqual(self.in_flash(), dict.fromkeys(w.ids, 1))

    def test_a_job_and_the_console(self):
        w = self.start()
        seen, lines = {}, {"before": []}

        def typed(name, line):
            got = lines.setdefault(name, [])
            return [self.types(got, line), self.has(got)]

        def both(port):                 # a line, and a job right behind it
            self.types(lines["before"], "get base")(port)
            seen["sent"] = send(port, "/job", "update\n--check")

        early, late = typed("while it runs", "tiles"), typed("after", "get base")
        code, said = self.run_page(12000, self.looks(seen, 11000) + [
            (2000, both), (2001, self.has(lines["before"])),
            (2300, early[0]), (2301, early[1]), (10000, late[0]), (10300, late[1])])
        self.assertEqual(code, 0, said)
        busy = (409, "`update --check` has the hub: the console is free when it is done\n")
        self.assertEqual(seen["sent"], (200, "ok\n"))
        self.assertEqual(lines["before"], [busy])
        self.assertEqual(lines["while it runs"], [busy])
        self.assertEqual(len(lines["after"]), 1)
        self.assertRegex(lines["after"][0][1], r"^base = \d+\nok\n$")
        self.assertEqual([line for line in said if line.startswith("the page ")],
                         ["the page asks for `update --check`", "the page types `get base`"])
        self.assertEqual(w.typed_lines.count("get base"), 1)
        job, state = seen[11000]
        self.assertEqual((job["state"], job["code"], state["connected"]), ("done", 0, True))

    def test_asked_for_as_the_program_ends(self):
        self.start()
        asked, seen = [], {}

        def ask(port):
            self.types(seen.setdefault("typed", []), "tiles")(port)
            asked.append(send(port, "/job", "update\n--check"))

        def hear(line, port):
            if line.endswith(" was not begun: pianotool is ending"):
                seen["job"] = job_of(port)
                seen["console"] = send(port, "/console", "tiles")
                seen["again"] = send(port, "/job", "update")

        code, said = self.run_page(20000, [(2000, ask)], stop=lambda: bool(asked), hear=hear)
        self.assertEqual(code, 0, said)
        self.assertEqual(asked, [(200, "ok\n")])
        self.assertEqual(said[2:], ["`update --check` was not begun: pianotool is ending",
                                    "stopped"])
        job = seen["job"]
        self.assertEqual((job["job"], job["state"], job["code"], job["lines"]),
                         ("update --check", "done", 130, ["not begun: pianotool is ending"]))
        ending = (503, "pianotool is ending\n")
        self.assertEqual((seen["console"], seen["again"]), (ending, ending))
        self.assertEqual(seen["typed"], [(409, "`update --check` has the hub: the console is "
                                          "free when it is done\n")])
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"])
        self.assertEqual(self.posmodes(), dict.fromkeys(self.world.ids, 0))

    def test_an_open_page_is_told(self):
        self.start()
        pages, told = [], []

        def join(port):
            pages.append(test_monitor.Events(port))
            self.addCleanup(pages[0].close)
            told.append(pages[0].next())

        def read(connected):
            def reader(port):
                message = pages[0].next()
                while message["kind"] != "state" or message["connected"] != connected:
                    message = pages[0].next()
                told.append(message)
            return reader

        code, said = self.run_page(9000, [
            (1000, join), (2000, lambda port: send(port, "/job", "update\n--check")),
            (2400, read(False)), (8000, read(True))])
        self.assertEqual(code, 0, said)
        self.assertEqual([(message["connected"], message["why"]) for message in told],
                         [(True, ""), (False, "`update --check` is running"), (True, "")])

    def test_an_update(self):
        w = self.start()
        seen = {}
        code, said = self.run_page(
            25000, self.looks(seen, *range(2100, 20000, 150), 23000, 24000)
            + [(2000, lambda port: send(port, "/job", "update")),
               (23500, lambda port: w.pipe("v 1 9 65535 30"))])
        self.assertEqual(code, 0, said)
        self.assertTrue(self.slot_b(), said)
        job, state = seen[23000]
        self.assertEqual((job["state"], job["code"], job["job"]), ("done", 0, "update"))
        self.assertRegex(job["lines"][-1], r"^done: 3 tiles now run version \w+ and the hub "
                         r"now runs version \w+$")
        self.assertEqual(said[2], "the page asks for `update`")
        self.assertEqual(said[3:], job["lines"] + [said[1], "stopped"])
        # while it ran: how far it was, and the lines one after another
        jobs = [seen[at][0] for at in sorted(seen)]
        under_way = {job["progress"] for job in jobs}
        self.assertGreater(len(under_way), 8)
        self.assertGreater(len([text for text in under_way
                                if re.search(r"^tile %s: \d+ of \d+ bytes$" % w.ids[0], text)]), 2)
        counts = [len(job["lines"]) for job in jobs]
        self.assertEqual(counts, sorted(counts))
        self.assertGreater(len(set(counts)), 6)
        # the page has no keyboard while it runs, and has it soon after
        done = min(at for at in seen if seen[at][0]["state"] == "done")
        self.assertGreater(done, 8000)
        for at, (job, state) in seen.items():
            if at < done or at >= done + 300:
                self.assertEqual(state["connected"], at > done, at)
        # the hub was restarted, and the page has the keyboard again
        job, state = seen[24000]
        self.assertEqual((state["connected"], state["posmode"], len(state["tiles"])),
                         (True, "2", 3))
        self.assertEqual([depth for tile, key, depth in state["depth"]], [255])

    def test_a_question(self):
        w = self.start()
        seen = {}
        sent = {}
        ending = []

        def hear(line, port):
            if line == "stopped" and not ending:
                ending.append(job_of(port))

        code, said = self.run_page(50000, self.looks(seen, 5000, 7000, 12000, 13000, 49000) + [
            (2000, lambda port: send(port, "/job", "flash\n--rom")),
            (6000, lambda port: sent.__setitem__(1, send(port, "/answer", "\n"))),
            (12500, lambda port: sent.__setitem__(2, send(port, "/stop")))], hear=hear)
        self.assertEqual(code, 0, said)
        self.assertEqual(sent, {1: (200, "ok\n"), 2: (200, "ok\n")})
        job, state = seen[5000]
        first = job["question"]
        self.assertRegex(first, r"(?s)^The tile has to be put into its ROM bootloader by hand: "
                         r".*\nPress Enter when you are ready to do it: $")
        self.assertEqual(job["state"], "running")
        self.assertNotIn("The tile has to be put", "".join(job["lines"]))
        job, state = seen[7000]
        second = job["question"]
        self.assertEqual(second, "The cables are quiet for 30 s. Restart the tile into its ROM "
                         "bootloader\nnow, then press Enter: ")
        self.assertEqual(job["lines"][-1], first)           # with what was answered: nothing
        self.assertEqual(seen[12000][0], job)               # it waits
        # stopped, it asks no more, whatever it still does
        self.assertEqual(ending, [dict(job, question=None)])
        job, state = seen[13000]
        self.assertEqual((job["state"], job["code"], job["question"]), ("done", 130, None))
        self.assertEqual(job["lines"][-2:], [first, "stopped"])
        # the terminal has the questions, and that nobody is asked there
        at = said.index("the page asks for `flash --rom`")
        text = "\n".join(said[at:])
        self.assertIn(first + "(the page asks this)\n" + second + "(the page asks this)\n"
                      "stopped\n", text)
        self.assertEqual(said[-2:], [said[1], "stopped"])
        job, state = seen[49000]                            # when the quiet is over
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))

    def test_stopped_from_the_page(self):
        w = self.start()
        seen = {}
        sent = []
        code, said = self.run_page(35000, self.looks(seen, 5900, 6500, 12000, 34000) + [
            (2000, lambda port: send(port, "/job", "update")),
            (6000, lambda port: sent.append(send(port, "/stop"))),
            (13000, lambda port: sent.append(send(port, "/job", "update")))])
        self.assertEqual(code, 0, said)
        self.assertEqual(sent, [(200, "ok\n")] * 2)
        job, state = seen[5900]
        self.assertEqual(job["state"], "running")
        self.assertRegex(job["lines"][-1], "^sending tile ")
        job, state = seen[6500]
        self.assertEqual((job["number"], job["state"], job["code"]), (1, "done", 130))
        self.assertRegex(job["lines"][-1], "^stopped\nNo node was restarted: ")
        job, state = seen[12000]
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))
        # and the next one is not stopped by what stopped the last
        job, state = seen[34000]
        self.assertEqual((job["number"], job["state"], job["code"]), (2, "done", 0), job)
        self.assertTrue(self.slot_b(), said)
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))

    def test_a_job_never_waits_long(self):
        """Ten times a second it looks at what the page says, whatever it
        waits for: no read of the port and no sleep is longer."""
        w = self.start()
        did = []                        # what it did, in its order
        sleep = flash_tile.sleep

        def read(port, wait):
            did.append(("read", wait))
            return test_update.FakePort.read(port, wait)

        def slept(seconds):
            did.append(("sleep", seconds))
            sleep(seconds)

        for patch in (mock.patch.object(OnePort, "read", read),
                      mock.patch.object(flash_tile, "sleep", slept)):
            patch.start()
            self.addCleanup(patch.stop)
        code, said = self.run_page(
            16000, [(2000, lambda port: send(port, "/job", "update"))],
            hear=lambda line, port: did.append(("said", line)))
        self.assertEqual(code, 0, said)
        self.assertTrue(self.slot_b(), said)
        begun = did.index(("said", "the page asks for `update`"))
        done, = [n for n, (what, line) in enumerate(did)
                 if what == "said" and line.startswith("done: 3 tiles now run ")]
        for what in ("read", "sleep"):
            waits = [wait for kind, wait in did[begun:done] if kind == what]
            self.assertEqual(max(waits), 0.1, what)
            self.assertGreater(waits.count(0.1), 5, what)
        # (and that is the job's doing: the monitor waits as long as it likes)
        self.assertGreater(max(wait for kind, wait in did[:begun] if kind == "read"), 0.1)

    def test_stopped_while_it_sleeps(self):
        w = self.start()
        heard, asked = [], []

        def stop(port):
            asked.append(w.ms)
            self.assertEqual(send(port, "/stop"), (200, "ok\n"))

        def hear(line, port):
            heard.append((w.ms, line))
            if line.startswith("restarting the hub"):       # and then it waits a second
                w.after(400, lambda: stop(port))

        seen = {}
        code, said = self.run_page(
            20000, self.looks(seen, 19000) + [(2000, lambda port: send(port, "/job", "update"))],
            hear=hear)
        self.assertEqual(code, 0, said)
        stopped = [at for at, line in heard if line.startswith("stopped\n")]
        self.assertEqual(len(stopped), 1, said)
        self.assertEqual(len(asked), 1)
        self.assertLessEqual(stopped[0] - asked[0], 100)
        job, state = seen[19000]
        self.assertEqual((job["state"], job["code"]), ("done", 130))
        self.assertRegex(job["lines"][-1], "^stopped\nThe nodes that restarted are trying ")
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))

    def test_the_tools_by_the_programs_names(self):
        w = self.start()
        w.pipe("u 1")                   # a tile from before the bootloader,
        w.pipe("u h")                   # and such a hub
        seen = {}
        code, said = self.run_page(9000, self.looks(seen, 8000) + [
            (2000, lambda port: send(port, "/job", "update\n--check"))])
        self.assertEqual(code, 0, said)
        job, state = seen[8000]
        self.assertEqual(job["state"], "done")
        text = "\n".join(job["lines"])
        self.assertIn("hub: its program knows nothing of slots: the chip was flashed "
                      "without the\n    bootloader, and takes no program this way. It needs\n"
                      "    its first program once, over USB: pianotool hub\n", text + "\n")
        self.assertIn("tile %s: its program knows nothing of slots: the chip was flashed "
                      "without the\n    bootloader, and takes no program through the hub. "
                      "pianotool flash gives\n    it the tile's factory file, with the hub's "
                      "cable in this tile's W or S port" % w.ids[1], text)
        # (here the terminal is the scripts' world: the program's own says it as the page does)
        self.assertIn("tools/flash_tile.py gives\n    it build/tile/tile_factory.bin",
                      "\n".join(said))

    def test_ctrl_c_lets_a_job_end(self):
        w = self.start()
        seen = {}
        end = w.ms + 6000
        code, said = self.run_page(
            0, self.looks(seen, 6400) + [(2000, lambda port: send(port, "/job", "update"))],
            stop=lambda: w.ms >= end)
        self.assertEqual(code, 0, said)
        self.assertTrue(self.slot_b(), said)
        job, state = seen[6400]
        self.assertEqual((job["state"], job["lines"].count(CTRL_C)), ("running", 1))
        self.assertEqual(said.count(CTRL_C), 1)
        self.assertRegex(said[-2], "^done: 3 tiles now run version ")
        self.assertEqual(said[-1], "stopped")
        self.assertEqual(len([line for line in said if line.startswith("piano hub, ")]), 1)

    def test_ctrl_c_twice_stops_a_job(self):
        w = self.start()
        first, second = w.ms + 6000, w.ms + 7000
        twice = []

        def stop():
            if w.ms >= second and not twice:
                twice.append(w.ms)
                raise KeyboardInterrupt
            return w.ms >= first

        code, said = self.run_page(0, [(2000, lambda port: send(port, "/job", "update"))],
                                   stop=stop)
        self.assertEqual(code, 0, said)
        self.assertLess(twice[0] - second, 150)
        self.assertEqual(said.count(CTRL_C), 1)
        self.assertEqual(said[-5], "stopped")
        self.assertRegex(said[-4], "^No node was restarted: ")
        self.assertEqual(said[-1], "stopped")
        self.assertFalse(self.slot_b())
        self.assertEqual(len([line for line in said if line.startswith("piano hub, ")]), 1)

    def test_ctrl_c_while_the_page_is_asked(self):
        w = self.start()
        code, said = self.run_page(5000, [(2000, lambda port: send(port, "/job", "flash\n--rom"))])
        self.assertEqual(code, 0, said)
        self.assertLess(w.ms - 3000 - 5000, 300)
        self.assertEqual(said[-2:], ["stopped", "stopped"])
        self.assertNotIn(CTRL_C, said)

    def test_a_job_and_no_hub(self):
        w = self.start(fed=False)
        seen = {}
        code, said = self.run_page(12000, self.looks(seen, 4200, 5000, 11000) + [
            (2500, lambda port: w.pipe("p 0 h")),
            (4000, lambda port: send(port, "/job", "update\n--check")),
            (6000, lambda port: w.pipe("p 1 h"))])
        self.assertEqual(code, 0, said)
        job, state = seen[4200]                 # it does not wait for the next look for the hub
        self.assertEqual((job["state"], job["code"]), ("done", 1))
        self.assertEqual(job["lines"], ["error: cannot open fake: No such file or directory"])
        job, state = seen[5000]
        self.assertEqual((state["connected"], state["why"]),
                         (False, "cannot open fake: No such file or directory"))
        job, state = seen[11000]
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))
        # the job has said that there is no hub; that it is looked for is said again
        self.assertRegex(said[2], r"^lost the hub: .* \(looking for it; Ctrl-C ends\)$")
        self.assertEqual(said[3:6], ["the page asks for `update --check`", "error: " + NO_FAKE,
                                     "no hub yet: %s (looking for it; Ctrl-C ends)" % NO_FAKE])
        self.assertEqual(said[6:], [said[1], "stopped"])

    def test_a_job_and_never_a_hub(self):
        w = self.start(fed=False)
        w.pipe("p 0 h")
        w.run(100)
        seen = {}
        code, said = self.run_page(9000, self.looks(seen, 2200, 8000) + [
            (2000, lambda port: send(port, "/job", "update\n--check")),
            (4000, lambda port: w.pipe("p 1 h"))])
        self.assertEqual(code, 0, said)
        job, state = seen[2200]
        self.assertEqual((job["state"], job["code"], job["lines"]),
                         ("done", 1, ["error: " + NO_FAKE]))
        self.assertEqual((state["connected"], state["why"]), (False, NO_FAKE))
        job, state = seen[8000]
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))
        looking = "no hub yet: %s (looking for it; Ctrl-C ends)" % NO_FAKE
        self.assertEqual(said[1:5], [looking, "the page asks for `update --check`",
                                     "error: " + NO_FAKE, looking])
        self.assertRegex(said[5], "^piano hub, firmware ")
        self.assertEqual(said[6:], ["stopped"])


class MonitorKeyboard(ServedMonitor, MoreKeyboard, Jobs, test_monitor.KeyboardTest):
    pass


# ---------------------------------------------------------------------------
# What the keys play, from the session to a page that makes the sound


class PlayedModel(RemoteModel):
    def numbers(self):
        return sorted(t["n"] for t in self.state()["tiles"])


class RemoteVoice:
    """What the player's tests look at of its voice, at the program's."""

    def __init__(self, parts):
        self.parts = parts

    @property
    def hi(self):
        return {int(n): hi for n, hi in self.parts.call("his")["hi"].items()}

    @property
    def held(self):
        return dict.fromkeys(range(self.parts.call("his")["held"]))


class Played:
    """The program's session, feed and voice (`pianotool --served parts`)
    at a simulated keyboard, as test_play.py has the script's: `session`
    takes that script's options. Where the script has a synth, there is a
    page here that listens to what the keys play."""

    def setUp(self):
        Parts.made = []
        self.addCleanup(ServedMonitor.end_parts, self)
        super().setUp()

    def session(self, *args):
        opt = play.parse(list(args))
        self.out = io.StringIO()
        self.model = PlayedModel()
        self.parts = parts = self.model.parts
        parts.call("voice", hexed("\n".join(voice_args(opt, play.chosen(opt)))))
        self.voice = RemoteVoice(parts)
        self.sound = self.page()
        self.first = self.sound.get_nowait()
        self.port = test_update.FakePort(self.world)
        self.addCleanup(self.port.close)
        return RemoteSession(self.port, self.model, None, play.Out(self.out, False),
                             opt.keep_posmode, sound=True)

    def page(self):
        """One more page that listens."""
        return RemoteListener(self.parts, self.parts.call("join_sound"))

    def heard(self, page=None):
        """The messages that wait for the page."""
        got = []
        while True:
            try:
                got.append((page or self.sound).get_nowait())
            except queue.Empty:
                return got
            self.assertIsNotNone(got[-1], "the page was cut off")

    def lines(self, start=""):
        """What the page's instrument has been told since the last look."""
        return [line for message in self.heard() for line in message.get("lines", [])
                if line.startswith(start)]

    def said(self):
        """What the terminal has been told since the last look."""
        said = self.out.getvalue().splitlines()
        self.out.seek(0)
        self.out.truncate()
        return said


class PlayedKeyboard(Played, test_play.KeyboardTest):
    # What is not a session's: the script's own sums, and its main().
    test_a_named_layout_is_the_hubs = None
    test_the_program = None
    test_the_program_leaves_the_tiles_alone = None
    test_typed_while_it_plays = None
    test_the_sound_ends_by_itself = None
    test_what_cannot_begin = None
    test_the_page_as_well = None
    test_the_pages_port_is_taken = None
    test_stopped_at_once = None
    test_the_hub_goes_and_comes = None
    test_a_key_into_a_file = None


class Answered:
    """A hub's port where a test says what some commands are answered: the
    lines, and the `ok` or `error: ...` that ends them. What else is asked
    is the hub's to answer."""

    def __init__(self, port, answers):
        self.port, self.answers, self.asked = port, answers, []

    def write(self, data):
        line = bytes(data).decode().rstrip("\r")
        self.asked.append(line)
        if line not in self.answers:
            return self.port.write(data)
        lines, last = self.answers[line]
        self.port.world.to_pc.extend("".join(text + "\r\n" for text in lines + [last]).encode())

    def __getattr__(self, name):
        return getattr(self.port, name)


# the voice as a page is shown it, with a hub as it comes: before the hub has
# said anything, and after
UNPLANNED = {"patches": test_play.PATCHES, "patch": 5, "match": "1", "volume": None,
             "pressure": "on", "can_press": True,
             "plays": "nothing plays: the hub has not said its settings yet", "plan": None,
             "own": {"tuning": False, "layout": None, "base": False}}


def equal_steps(count, period, steps, base):
    """What a voice shows of what plays, when that is equal steps."""
    return {"equal": count, "period": period, "scale": None, "steps": steps, "base": base}


PLANNED = dict(UNPLANNED, plays=PLAYS, plan=equal_steps(12, "1200", [4, 7], "48"))
AS_THE_HUB = ["tuning equal 12 1200", "base 48"]


@unittest.skipUnless(os.path.exists(test_update.HUBSIM), "build/host/hubsim is not built")
class PlayedOdd(Played, unittest.TestCase):
    """What those scenarios do not come to: the pages and what each is
    told, the voice as a page is shown it, and the lines that are typed
    for it there."""

    start = test_monitor.KeyboardTest.start
    number = test_monitor.KeyboardTest.number
    typed = test_monitor.KeyboardTest.typed
    console = test_play.KeyboardTest.console

    def voiced(self, text):
        """A line for the voice: what it said to it (a list), or why it
        did not take it (a text)."""
        gave = self.parts.call("voiced", hexed(text))
        self.assertEqual(len(gave), 1)
        return gave["said"] if "said" in gave else gave["refused"]

    def key(self, s, tile, key, position, ms=20):
        self.world.pipe("v %d %d %d %d" % (tile, key, position, ms))
        s.listen(ms / 1000 + 0.3, never)

    def sound_pages(self):
        return self.parts.call("sound_pages")[0]

    def test_a_page_begins_with_how_things_are(self):
        self.start()
        s = self.session("--patch", "pipes", "--volume", "0.5")
        # nothing has come from the hub yet
        shown = dict(UNPLANNED, patch=7, volume="0.5")
        self.assertEqual(self.first, {"lines": ["alloff", "patch 7", "volume 0.5", "match 1"],
                                      "voice": shown})
        self.assertRegex(s.begin(), "^piano hub, firmware ")
        self.assertEqual(self.said(), [PLAYS])
        shown = dict(PLANNED, patch=7, volume="0.5")
        self.assertEqual(self.heard(), [{"lines": ["alloff"] + AS_THE_HUB, "voice": shown}])
        # A key is down when another page comes. That one begins with all
        # that is not a key, and silent: the key is not struck for it.
        self.key(s, 0, 7, 40000)
        self.assertEqual(len(self.lines("on 7 66.0000 ")), 1)
        other = self.page()
        self.assertEqual(self.heard(other), [{
            "lines": ["alloff", "patch 7", "volume 0.5", "match 1"] + AS_THE_HUB, "voice": shown}])
        self.assertEqual(self.heard(), [])
        # from then on it is told what the first is, and that is lines alone
        self.key(s, 0, 7, 65535)
        mine = self.heard()
        self.assertEqual(self.heard(other), mine)
        self.assertEqual({name for message in mine for name in message}, {"lines"})
        self.assertEqual(mine[-1]["lines"][-1], "press 7 1")
        self.assertEqual(self.sound_pages(), 2)
        # until it goes
        self.parts.call("leave_sound", other.number)
        self.assertEqual(self.sound_pages(), 1)
        self.key(s, 0, 7, 0)
        self.assertEqual(self.lines("o"), ["off 7"])
        self.assertEqual(self.heard(other), [])
        s.end()
        # and the end of the program is the end of what a page hears
        self.assertEqual(self.heard(), [])
        self.parts.call("close")
        self.assertIsNone(self.sound.get_nowait())
        self.assertEqual(self.sound_pages(), 0)

    def test_how_hard_a_key_is_struck(self):
        """The slower a key goes down, the softer its note: the hub's
        number for it is the instrument's, whatever sound it has."""
        self.start()
        s = self.session()
        s.begin()
        struck = {}
        for patch in ("keys", "swell"):
            self.assertEqual(len(self.voiced("patch " + patch)), 1)
            self.lines()
            for ms in (2, 10, 20, 40, 80, 160, 320, 640):
                self.key(s, 0, 7, 65535, ms)
                hub = [e["vel"] for e in self.model.state()["on"]]
                mine = self.lines()
                self.assertEqual(mine[0], "on 7 66.0000 %d" % hub[0])
                self.assertEqual((len(hub), mine[-1]), (1, "press 7 1"))
                struck[patch, ms] = hub[0]
                self.key(s, 0, 7, 0, ms)
                self.assertEqual(self.lines()[-1], "off 7")
        for patch in ("keys", "swell"):
            self.assertEqual([struck[patch, ms] for ms in (2, 10, 20, 40, 80, 160, 320, 640)],
                             [127, 122, 104, 86, 68, 49, 31, 13])
        s.end()

    def test_lines_for_the_voice(self):
        self.start()
        s = self.session()
        s.begin()
        self.assertEqual(self.heard(), [{"lines": ["alloff"] + AS_THE_HUB, "voice": PLANNED}])
        sound = "the sound: %s, pressure %s"
        shown = dict(PLANNED)
        own = dict(tuning=False, layout=None, base=False)
        for text, said, lines, new in (
                # what was typed, what is said to it, the lines for the instrument,
                # and what a page shows otherwise from then on
                ("patch bell", sound % ("BELL, match 1", "from each tile's `hi`"), ["patch 9"],
                 dict(patch=9)),
                ("volume 0.5", sound % ("BELL, match 1, volume 0.5", "from each tile's `hi`"),
                 ["volume 0.5"], dict(volume="0.5")),
                ("match 0.25", sound % ("BELL, match 0.25, volume 0.5", "from each tile's `hi`"),
                 ["match 0.25"], dict(match="0.25")),
                ("pressure off", sound % ("BELL, match 0.25, volume 0.5", "not told"), None,
                 dict(pressure="off")),
                ("pressure 100", sound % ("BELL, match 0.25, volume 0.5", "from depth 100"), None,
                 dict(pressure=100)),
                ("pressure on", sound % ("BELL, match 0.25, volume 0.5", "from each tile's `hi`"),
                 None, dict(pressure="on")),
                ("equal 19", "plays 19 equal steps to 1200 cents, harmonic 6 11, from note 48 "
                 "(the tuning chosen here)", ["alloff", "tuning equal 19 1200", "base 48"],
                 dict(plan=equal_steps(19, "1200", [6, 11], "48"),
                      own=dict(own, tuning=True))),
                ("layout janko", "plays 19 equal steps to 1200 cents, janko 2 3, from note 48 "
                 "(the tuning, the layout chosen here)",
                 ["alloff", "tuning equal 19 1200", "base 48"],
                 dict(plan=equal_steps(19, "1200", [2, 3], "48"),
                      own=dict(own, tuning=True, layout="janko"))),
                ("steps 2 1", "plays 19 equal steps to 1200 cents, custom 2 1, from note 48 "
                 "(the tuning, the layout chosen here)",
                 ["alloff", "tuning equal 19 1200", "base 48"],
                 dict(plan=equal_steps(19, "1200", [2, 1], "48"),
                      own=dict(own, tuning=True, layout="steps"))),
                ("base 60.5", "plays 19 equal steps to 1200 cents, custom 2 1, from note 60.5 "
                 "(the tuning, the layout, the base chosen here)",
                 ["alloff", "tuning equal 19 1200", "base 60.5"],
                 dict(plan=equal_steps(19, "1200", [2, 1], "60.5"),
                      own=dict(own, tuning=True, layout="steps", base=True))),
                ("hub", PLAYS, ["alloff"] + AS_THE_HUB, dict(plan=PLANNED["plan"], own=own))):
            self.assertEqual(self.voiced(text), [said], text)
            shown.update(new)
            if said.startswith("plays "):
                shown["plays"] = said
            message = {"voice": dict(shown)}
            if lines is not None:
                message["lines"] = lines
            self.assertEqual(self.heard(), [message], text)
        # What changes nothing that is shown tells no page how the voice
        # is; a line that is not taken tells none anything.
        for text, said, lines in (("panic", [], ["alloff"]), ("volume 0.5", None, ["volume 0.5"]),
                                  ("", [], None), ("patches", None, None), ("help", None, None),
                                  ("frob", "frob: not a word here (`help` lists them)", None),
                                  ("pressure 300", "the depth that pressure counts from is 0 to 254",
                                   None),
                                  ("equal", "equal: how many steps, and perhaps the period in cents",
                                   None),
                                  ("patch bell\nvolume 2", "that is more than one line", None)):
            gave = self.voiced(text)
            if said is not None:
                self.assertEqual(gave, said, text)
            self.assertEqual(self.heard(), [] if lines is None else [{"lines": lines}], text)
        self.assertEqual(self.said(), [PLAYS])          # the terminal: what the hub brought
        s.end()

    def test_a_period_that_is_not_an_octave(self):
        self.start()
        s = self.session()
        s.begin()
        self.heard()
        plays = ("plays 13 equal steps to 1901.955 cents, harmonic 3 5, from note 48 (the tuning "
                 "chosen here)")
        self.assertEqual(self.voiced("equal 13 1901.955"), [plays])
        self.assertEqual(self.heard(), [{
            "lines": ["alloff", "tuning equal 13 1901.955", "base 48"],
            "voice": dict(PLANNED, plays=plays, own=dict(PLANNED["own"], tuning=True),
                          plan=equal_steps(13, "1901.955", [3, 5], "48"))}])
        s.end()

    def scaled(self, name, data):
        """A scale file that a page chose: what the voice said to it (a
        list), or why it is not taken (a text)."""
        gave = self.parts.call("scaled", hexed(name), data.hex() or "-")
        self.assertEqual(len(gave), 1)
        return gave["said"] if "said" in gave else gave["refused"]

    def test_a_scale_file_and_a_key(self):
        self.start()
        s = self.session()
        # a file may come before the hub has said anything: it plays when there is a hub
        self.assertEqual(self.scaled("fifths.scl", test_play.FIFTHS), [UNPLANNED["plays"]])
        chosen = dict(PLANNED["own"], tuning=True)
        self.assertEqual(self.heard(), [{"voice": dict(UNPLANNED, own=chosen)}])
        s.begin()
        fifths = "fifths.scl (Fifths and octaves, 2 notes to 1200 cents)"
        plays = "plays %s, harmonic 1 1, from note 48 (the tuning chosen here)" % fifths
        self.assertEqual(self.said(), [plays])
        shown = dict(PLANNED, plays=plays, own=chosen,
                     plan={"equal": None, "period": "1200", "scale": fifths, "steps": [1, 1],
                           "base": "48", "notes": [0, 701955]})
        notes = ["alloff", "tuning notes 701.955 1200", "base 48"]
        self.assertEqual(self.heard(), [{"lines": notes, "voice": shown}])
        # a key: three steps of the scale from the first, an octave and a fifth
        self.key(s, 0, 7, 40000)
        self.assertEqual(len(self.lines("on 7 67.0195 ")), 1)
        # a page that comes now is told the scale's notes too
        self.assertEqual(self.heard(self.page()),
                         [{"lines": ["alloff", "patch 5", "match 1"] + notes[1:], "voice": shown}])
        # what is no scale changes nothing, and neither does the same file again
        self.key(s, 0, 7, 0)
        self.heard()
        self.assertEqual(self.scaled("no.scl", b"x"), "no.scl: line 2 of it: the line that says "
                         "how many notes there are is missing, or is no number")
        self.assertEqual(self.scaled("fifths.scl", test_play.FIFTHS), [plays])
        self.assertEqual(self.heard(), [])
        # another: the key that is held is silent, and struck again it has its new note
        self.key(s, 0, 7, 40000)
        self.heard()
        said = self.scaled("thirds.scl", b"\n2\n5/4\n2/1\n")
        self.assertEqual(said, ["plays thirds.scl (2 notes to 1200 cents), harmonic 1 1, from note "
                                "48 (the tuning chosen here)"])
        self.assertEqual(self.heard()[0]["lines"],
                         ["alloff", "tuning notes 386.314 1200", "base 48"])
        self.key(s, 0, 7, 0)
        self.key(s, 0, 7, 40000)
        self.assertEqual(len(self.lines("on 7 63.8631 ")), 1)
        s.end()

    def test_the_names_of_the_sounds(self):
        """They are shown as they are said: without what is around them."""
        self.start()
        self.session()
        self.parts.call("voice", hexed("\n".join(["--patches", hexed("  A B \n\tC\x0b\n D")])))
        shown = dict(UNPLANNED, patches=["A B", "C", "D"], patch=0)
        self.assertEqual(self.heard(), [{"lines": ["alloff", "patch 0", "match 1"], "voice": shown}])
        self.assertEqual(self.voiced("patch c"),
                         ["the sound: C, match 1, pressure from each tile's `hi`"])
        self.assertEqual(self.heard(), [{"lines": ["patch 1"], "voice": dict(shown, patch=1)}])

    def test_the_option_has_this_programs_name(self):
        self.start()
        s = self.session("--no-pressure")
        s.begin()
        self.assertEqual(self.heard()[0]["voice"], dict(PLANNED, pressure="off", can_press=False))
        for text in ("pressure on", "pressure 100"):
            self.assertEqual(self.voiced(text), "the tiles were left alone (--keep-posmode), so "
                             "they do not say how far down a key is: start again without it")
        self.assertEqual(self.heard(), [])
        s.end()

    def test_the_hub_is_set_otherwise(self):
        self.start()
        s = self.session()
        s.begin()
        self.said(), self.heard()
        self.key(s, 0, 7, 65535)
        self.assertEqual(self.lines("on"), ["on 7 66.0000 104"])
        self.console("set divisions 31")
        heard = []
        for i in range(5):                  # it is seen when the settings are next asked for
            self.assertEqual((self.said(), heard), ([], []))
            s.listen(1.0, never)
            s.round()
            heard = self.heard()
        plays = "plays 31 equal steps to 1200 cents, harmonic 10 18, from note 48 (as the hub has it)"
        self.assertEqual(self.said(), [plays])
        self.assertEqual(heard, [{
            "lines": ["alloff", "tuning equal 31 1200", "base 48"],
            "voice": dict(PLANNED, plays=plays,
                          plan=equal_steps(31, "1200", [10, 18], "48"))}])
        # the key that is down is silent now, and struck again it has its new note
        self.key(s, 0, 7, 0)
        self.assertEqual(self.lines(), [])
        self.key(s, 0, 7, 65535)
        self.assertEqual(self.lines()[0], "on 7 65.8065 104")
        s.end()
        self.assertEqual((self.said(), self.lines()), ([], []))

    def test_keys_that_go_without_a_word(self):
        """A key whose tile is gone, or whose tile says that nothing is
        down, is silent at once: no `off` will come for it."""
        w = self.start()
        s = self.session()
        s.begin()
        self.heard()
        tiles = s.ask("tiles")[:3]
        one, two = self.number(1), self.number(2)
        self.key(s, 1, 7, 65535)
        self.assertEqual(len(self.lines("on %d " % (one * 40 + 7))), 1)
        self.assertEqual(self.model.take_tiles([t for t in tiles if int(t.split()[0]) != one]), [])
        self.assertEqual(self.heard(), [{"lines": ["off %d" % (one * 40 + 7)]}])
        self.assertEqual(self.model.take_tiles(tiles), [one])
        self.assertEqual(self.heard(), [])
        self.key(s, 1, 7, 0)
        self.key(s, 2, 9, 65535)
        self.assertEqual(len(self.lines("on %d " % (two * 40 + 9))), 1)
        self.assertFalse(self.parts.model("info", two, w.now(), "heard 5 ms ago, 1 keys down"))
        self.assertEqual(self.heard(), [])
        self.assertFalse(self.parts.model("info", two, w.now(), "heard 5 ms ago, 0 keys down"))
        self.assertEqual(self.heard(), [{"lines": ["off %d" % (two * 40 + 9)]}])
        self.assertEqual(self.voice.held, {})
        # and so is every key when the hub is gone
        self.key(s, 2, 9, 0)
        self.key(s, 0, 3, 65535)
        zero = self.number(0) * 40 + 3
        self.assertEqual(len(self.lines("on %d " % zero)), 1)
        self.parts.model("offline", "the cable was pulled")
        self.assertEqual(self.heard(), [{"lines": ["off %d" % zero]}])

    def test_a_fresh_note_survives_a_tile_replacement_and_restart(self):
        self.start()
        self.session()
        self.parts.model("settings", "harmonic 4 7", *test_play.get())
        self.model.take_tiles(test_play.TILES)
        self.heard()
        self.model.stream("ev 0 0 on 5039 48 104 at 0,0")
        # The key-up for key 0 was lost, and the replacement's key 1 was
        # already struck before the next `tiles` response.
        self.model.stream("ev 0 1 on 5039 55 104 at 0,0")
        self.assertEqual(self.lines(), ["on 0 48.0000 104", "on 1 55.0000 104"])
        self.model.take_tiles(["0 eeeeeeee at 0,0 fw 0003"] + test_play.TILES[1:])
        self.assertEqual(self.lines(), [])
        self.parts.model("info", 0, 100.0, "up 100 s, 0 bad frames, 0 frames dropped from a full queue",
                         "heard 5 ms ago, 1 keys down", "keys down: 0000000002")
        self.assertEqual(self.lines(), ["off 0"])

        self.model.stream("ev 0 1 off 5039 55")
        self.model.stream("ev 0 0 on 5039 48 104 at 0,0")
        self.assertTrue(self.parts.model("info", 0, 101.0, "heard 5 ms ago, 1 keys down",
                                         "keys down: 0000000001",
                                         "up 1 s, 0 bad frames, 0 frames dropped from a full queue"))
        self.assertEqual(self.lines(), ["off 1", "on 0 48.0000 104"])

    def test_where_the_notes_begin_as_the_tiles_answer(self):
        """As tools/play.py's test of that name, with a hub that answers
        this one question as the test says."""
        self.start()
        s = self.session()
        hi = "tget all hi"
        port = self.parts.port = Answered(self.port, {hi: (
            ["tile 0: hi = 800", "tile 1: hi = 650 or so", "nonsense", "tile 2: hi = 700"], "ok")})
        s.begin()
        self.assertEqual(self.voice.hi, {0: 800, 2: 700})
        asked = [line for line in port.asked if line.startswith("tget all ")]
        self.assertEqual(asked, ["tget all posmode", hi])
        # one that does not answer: the others' are taken, and it is asked again the next time
        port.answers[hi] = (["tile 0: hi = 500", "tile 2: hi = 550"],
                            "error: tile 1 does not answer")
        s.round()
        self.assertEqual((self.voice.hi, port.asked.count(hi)), ({0: 500, 2: 550}, 2))
        port.answers[hi] = (["tile %d: hi = 600" % n for n in range(3)], "ok")
        s.round()
        self.assertEqual((self.voice.hi, port.asked.count(hi)), (dict.fromkeys(range(3), 600), 3))
        # all have said: with the settings again
        port.answers[hi] = (["tile %d: hi = 900" % n for n in range(3)], "ok")
        for rounds in (3, 4):
            s.round()
            self.assertEqual((self.voice.hi[0], port.asked.count(hi)), (600, 3), rounds)
        s.round()
        self.assertEqual((self.voice.hi, port.asked.count(hi)), (dict.fromkeys(range(3), 900), 4))
        s.end()

    def test_a_page_that_does_not_listen(self):
        self.start()
        self.session()
        deaf = self.page()
        told = 0
        while self.sound_pages() == 2:
            self.assertEqual(len(self.voiced("volume %d" % told)), 1)
            told += 1
            self.assertLess(told, 10000, "it was never cut off")
        # so many may wait for a page, and its first is one of them
        self.assertEqual(told, monitor.FEED_QUEUE)
        self.assertTrue(deaf.dead)
        self.assertEqual(len(self.heard()), monitor.FEED_QUEUE)     # the other is read, and stays
        self.assertFalse(self.sound.dead)

    def test_the_two_kinds_of_page(self):
        self.start()
        s = self.session()
        keyboard = RemoteListener(self.parts, self.parts.call("join"))
        self.assertEqual(keyboard.get_nowait()["kind"], "state")
        self.assertEqual((self.parts.call("pages"), self.parts.call("sound_pages")),
                         ([1, 0], [1, 0]))
        s.begin()
        self.key(s, 0, 7, 65535)
        kinds = set()
        while not keyboard.empty():
            kinds |= set(keyboard.get_nowait())
        self.assertEqual(kinds & {"lines", "voice"}, set())
        self.assertIn("kind", kinds)
        self.assertEqual({name for message in self.heard() for name in message}, {"lines", "voice"})
        self.parts.call("publish", packed({"kind": "keys"}).encode().hex())
        self.assertEqual((keyboard.get_nowait(), self.heard()), ({"kind": "keys"}, []))
        s.end()


class PageRun(RealTime):
    """`pianotool` and no command, as a person starts it: what it prints
    and what its page answers."""

    def said(self, seconds=10.0):
        """The next line the program prints."""
        line = b""
        while not line.endswith(b"\n"):
            piece = take(self.printed, 1, seconds)
            if not piece:
                raise AssertionError("pianotool said no more than %r" % line)
            line += piece
        return line.decode().rstrip("\n")

    def finish(self, seconds=20):
        return super().finish(seconds)

    def hello(self):
        """What it says when it has a hub: what the keys play, and then
        the hub's own line, which is given."""
        self.assertEqual(self.said(), PLAYS)
        line = self.said()
        self.assertRegex(line, "^piano hub, firmware ")
        return line

    def begin(self, *argv, terminal=False):
        """Start it; the port of its page."""
        self.launch("--http-port", "0", *argv, terminal=terminal)
        line = self.said()
        self.assertRegex(line, r"^the page: http://127\.0\.0\.1:\d+/   \(Ctrl-C ends\)$")
        return int(line.split(":")[3].split("/")[0])

    def get(self, port, path):
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        try:
            conn.request("GET", path)
            answer = conn.getresponse()
            return answer.status, answer.read()
        finally:
            conn.close()

    def job_ends(self, port, seconds=60.0, until=None):
        """What the page has of the job when it is done (or when `until`
        says so of it)."""
        end = time.monotonic() + seconds
        while True:
            job = job_of(port)
            if until(job) if until else job["state"] == "done":
                return job
            self.assertLess(time.monotonic(), end, job)
            time.sleep(0.05)


@REAL
class RealMonitor(PageRun, test_update.Case):
    """The page as a person starts it: a hub on a port, a browser's
    requests, and Ctrl-C."""

    def test_the_page_a_key_and_ctrl_c(self):
        w = self.start(3, cables=test_monitor.CORNER)
        w.after(2500, lambda: w.pipe("v 2 7 65535 30"))
        port = self.begin()
        self.hello()
        status, body = self.get(port, "/")
        self.assertEqual(status, 200)
        with open(PAGE, "rb") as f:
            self.assertEqual(body, f.read().replace(b"@TOKEN@", token_of(port).encode()))
        status, body = self.get(port, "/monitor")
        self.assertEqual(status, 200)
        with open(monitor.PAGE, "rb") as f:
            self.assertEqual(body, f.read())
        status, body = self.get(port, "/state")
        state = json.loads(body)
        self.assertEqual((status, state["connected"], state["posmode"]), (200, True, "2"))
        self.assertEqual(sorted(t["id"] for t in state["tiles"]), sorted(w.ids))
        n = next(t["n"] for t in state["tiles"] if t["id"] == w.ids[2])
        # the key that goes down a while from now, as a page sees it
        page = test_monitor.Events(port)
        self.addCleanup(page.close)
        first = page.next()
        self.assertEqual((first["kind"], first["connected"]), ("state", True))
        events = []
        while not events:
            message = page.next()
            self.assertIsNotNone(message)
            if message["kind"] == "keys":
                events += message["events"]
        self.assertEqual([(e["tile"], e["key"], e["on"], e["note"]) for e in events],
                         [(n, 7, True, 101)])
        time.sleep(0.2)
        state = json.loads(self.get(port, "/state")[1])
        self.assertEqual((state["depth"], [e["note"] for e in state["on"]]), ([[n, 7, 255]], [101]))
        # Ctrl-C: the hub is left as it was found, and the page is told the end
        self.child.send_signal(signal.SIGINT)
        last = None
        while True:
            message = page.next()
            if message is None:
                break
            if message["kind"] == "state":
                last = message
        self.assertEqual((last["connected"], last["why"]), (False, "the monitor has ended"))
        self.assertEqual(self.finish(), 0, self.out)
        self.assertEqual(self.out, "stopped\n")
        self.assertEqual(self.typed("depth o") + self.typed("events o"),
                         ["depth on", "depth off", "events on", "events off"])
        self.assertEqual(self.typed("tset"), ["tset %d posmode 2" % i for i in range(3)]
                         + ["tset %d posmode 0" % i for i in range(3)])

    def test_asked_to_end_by_the_system(self):
        self.start(1)
        port = self.begin("--keep-posmode")
        self.hello()
        # the tiles are left alone: then how far down a key is, is not told
        page = Sounds(port)
        self.addCleanup(page.close)
        self.assertEqual(page.next()["voice"], dict(PLANNED, pressure="off", can_press=False))
        self.assertEqual(send(port, "/voice", "pressure on"), (
            400, "the tiles were left alone (--keep-posmode), so they do not say how far down a "
            "key is: start again without it\n"))
        self.child.send_signal(signal.SIGTERM)
        self.assertIsNone(page.next())
        self.assertEqual(self.finish(), 0, self.out)
        self.assertEqual(self.out, "stopped\n")
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"])
        self.assertEqual(self.typed("tset") + self.typed("tget"), [])

    def test_the_scales_of_a_directory(self):
        scales = os.path.join(self.dir.name, "scales")
        os.mkdir(scales)
        for name, data in (("fifths.scl", test_play.FIFTHS), ("bad.scl", b"nothing\n")):
            with open(os.path.join(scales, name), "wb") as f:
                f.write(data)
        self.start(1)
        port = self.begin("--scales", scales)
        self.hello()
        status, body = self.get(port, "/scales")
        self.assertEqual((status, json.loads(body)), (200, {
            "from": scales, "credit": "", "refused": 1, "why": ["bad.scl: " + NO_SCALE],
            "scales": [["fifths.scl", "Fifths and octaves", 1, [701955, 1200000]]]}))
        self.assertEqual(send(port, "/scale?library=fifths.scl"), (
            200, "plays fifths.scl (Fifths and octaves, 2 notes to 1200 cents), harmonic 1 1, "
            "from note 48 (the tuning chosen here)\n"))
        self.assertEqual(send(port, "/scale?library=bad.scl"), (400, NONE_HERE % "bad.scl"))
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 0, self.out)
        self.assertEqual(self.out, "stopped\n")

    def test_the_scales_inside(self):
        # with no --scales they are the ones it was built with: what `Scales` holds
        # those to, the pieces say here
        self.start(1)
        port = self.begin()
        self.hello()
        status, body = self.get(port, "/scales")
        parts = Parts()
        self.addCleanup(parts.end)
        count = parts.call("scales")
        self.assertEqual((status, body),
                         (200, fetch(parts.call("serve", "0")["port"], "/scales")[2]))
        self.assertEqual(len(json.loads(body)["scales"]), count)
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 0, self.out)

    def test_ctrl_c_twice(self):
        # the second, while it puts things back: it does not go on with that
        w = self.start(1)
        w.when("depth off", lambda: self.child.send_signal(signal.SIGINT))
        self.begin()
        self.hello()
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 130, self.out)
        self.assertEqual(self.out, "stopped at once: `depth`, `events` and the tiles' `posmode` "
                         "are as they were left\n")
        self.assertEqual(self.typed("depth o") + self.typed("events o") + self.typed("tset"),
                         ["depth on", "depth off", "events on", "tset 0 posmode 2"])

    def test_the_hub_is_unplugged(self):
        w = self.start(1)
        port = self.begin()
        self.hello()
        page = test_monitor.Events(port)
        self.addCleanup(page.close)
        self.assertTrue(page.next()["connected"])
        w.after(300, lambda: w.pipe("p 0 h"))
        self.assertEqual(self.said(), "lost the hub: the hub's serial port has gone (Input/output "
                         "error) (looking for it; Ctrl-C ends)")
        message = page.next()           # an open page is told
        while message["kind"] != "state":
            message = page.next()
        self.assertEqual((message["connected"], message["why"]),
                         (False, "the hub's serial port has gone (Input/output error)"))
        state = json.loads(self.get(port, "/state")[1])
        self.assertEqual((state["connected"], state["why"]),
                         (False, "the hub's serial port has gone (Input/output error)"))
        until = time.monotonic() + 5    # and what the next look for it finds
        while state["why"].startswith("the hub's") and time.monotonic() < until:
            time.sleep(0.05)
            state = json.loads(self.get(port, "/state")[1])
        self.assertRegex(state["why"], "^cannot open .*/hub: No such file or directory$")
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 0, self.out)
        self.assertRegex(self.out, r"^the hub was not there at the end, so it was not left as it "
                         r"was found: .* yours to type, and tiles [0-9a-f]{8} have `posmode 2` "
                         r"until their power goes or `tset` says otherwise\nstopped\n$")

    def test_what_the_keys_play(self):
        w = self.start(3, cables=test_monitor.CORNER)
        port = self.begin()
        self.hello()
        state = json.loads(self.get(port, "/state")[1])
        name = next(t["n"] for t in state["tiles"] if t["id"] == w.ids[2]) * 40 + 7
        self.assertEqual(self.get(port, "/sound.wasm")[1][:4], b"\0asm")
        page = Sounds(port)
        self.addCleanup(page.close)
        self.assertEqual(page.next(), {"lines": ["alloff", "patch 5", "match 1"] + AS_THE_HUB,
                                       "voice": PLANNED})
        # a key, struck hard and then softly: how hard is in the line, and
        # how far down it is then follows
        struck = []
        for ms in (10, 320):
            w.after(50, lambda: w.pipe("v 2 7 65535 %d" % ms))
            lines = page.lines(lambda line: line == "press %d 1" % name)
            on = re.fullmatch(r"on %d 101\.0000 (\d+)" % name, lines[0])
            self.assertIsNotNone(on, lines)
            struck.append(int(on.group(1)))
            state = json.loads(self.get(port, "/state")[1])
            self.assertEqual([e["vel"] for e in state["on"]], struck[-1:])
            pressed = [float(line.split()[2]) for line in lines[1:]]
            self.assertEqual([line.split()[:2] for line in lines[1:]],
                             [["press", str(name)]] * len(pressed))
            self.assertEqual(pressed, sorted(pressed))
            self.assertGreater(len(set(pressed)), 1 if ms == 10 else 10)
            w.after(50, lambda: w.pipe("v 2 7 0 %d" % ms))
            self.assertEqual(page.lines(lambda line: line.startswith("off"))[-1], "off %d" % name)
        self.assertTrue(struck[0] > 110 > 40 > struck[1], struck)
        # the page chooses another sound and another tuning
        self.assertEqual(send(port, "/voice", "patch swell"),
                         (200, "the sound: SWELL, match 1, pressure from each tile's `hi`\n"))
        self.assertEqual(page.next(), {"lines": ["patch 1"], "voice": dict(PLANNED, patch=1)})
        plays = ("plays 19 equal steps to 1200 cents, harmonic 6 11, from note 48 (the tuning "
                 "chosen here)")
        self.assertEqual(send(port, "/voice", "equal 19"), (200, plays + "\n"))
        self.assertEqual(page.next()["lines"], ["alloff", "tuning equal 19 1200", "base 48"])
        self.assertEqual(send(port, "/voice", "tuning"),
                         (400, "tuning: not a word here (`help` lists them)\n"))
        w.after(50, lambda: w.pipe("v 2 7 65535 30"))
        lines = page.lines(lambda line: line == "press %d 1" % name)
        self.assertRegex(lines[0], r"^on %d 100\.4211 \d+$" % name)  # 83 steps of 1200 / 19 cents
        # the hub goes with the key down: its note ends
        w.after(50, lambda: w.pipe("p 0 h"))
        self.assertEqual(page.lines(lambda line: line.startswith("off")), ["off %d" % name])
        self.assertRegex(self.said(), "^lost the hub: ")
        self.child.send_signal(signal.SIGINT)
        self.assertIsNone(page.next())
        self.assertEqual(self.finish(), 0, self.out)
        self.assertRegex(self.out, r"^the hub was not there at the end, [^\n]*\nstopped\n$")
        self.assertEqual(self.typed("tget all hi"), ["tget all hi"])

    def test_the_console_from_the_page(self):
        w = self.start(3, cables=test_monitor.CORNER)
        port = self.begin()
        hello = self.hello()
        state = json.loads(self.get(port, "/state")[1])
        self.assertEqual(state["settings"]["base"], 48)
        sound = Sounds(port)
        self.addCleanup(sound.close)
        self.assertEqual(sound.next()["voice"], PLANNED)
        start = time.monotonic()
        self.assertEqual(send(port, "/console", "version"), (200, hello + "\nok\n"))
        self.assertEqual(send(port, "/console", " set base 61 \r\n"), (200, "ok\n"))
        self.assertEqual(send(port, "/console", "frob"),
                         (200, "error: no such command (try help)\n"))
        status, said = send(port, "/console", "help")
        self.assertEqual(status, 200)
        self.assertGreater(len(said.splitlines()), 20)
        self.assertTrue(said.endswith("\nok\n"), said[-80:])
        # they do not wait for the next look at the keyboard, which then
        # has what they changed
        self.assertLess(time.monotonic() - start, 0.9)
        state = json.loads(self.get(port, "/state")[1])
        self.assertEqual((state["connected"], state["settings"]["base"]), (True, 61))
        # and so has the sound, which is told at once what the keys now play
        plays = PLAYS.replace("from note 48", "from note 61")
        self.assertEqual(sound.next(), {
            "lines": ["alloff", "tuning equal 12 1200", "base 61"],
            "voice": dict(PLANNED, plays=plays, plan=dict(PLANNED["plan"], base="61"))})
        self.assertLess(time.monotonic() - start, 0.9)
        for line in ("the page types `version`", "the page types `set base 61`", plays,
                     "the page types `frob`", "the page types `help`"):
            self.assertEqual(self.said(), line)
        # the keys are listened to as before, whatever was typed
        self.assertEqual(send(port, "/console", "events off"), (200, "ok\n"))
        self.assertEqual(send(port, "/console", "depth off"), (200, "ok\n"))
        n = next(t["n"] for t in state["tiles"] if t["id"] == w.ids[2])
        w.after(100, lambda: w.pipe("v 2 7 65535 30"))
        end = time.monotonic() + 5
        while not state["on"] and time.monotonic() < end:
            time.sleep(0.05)
            state = json.loads(self.get(port, "/state")[1])
        self.assertEqual((state["depth"], [e["note"] for e in state["on"]]), ([[n, 7, 255]], [114]))
        # a hub that has gone is not waited for
        w.after(50, lambda: w.pipe("p 0 h"))
        self.assertEqual(self.said(), "the page types `events off`")
        self.assertEqual(self.said(), "the page types `depth off`")
        gone = "the hub's serial port has gone (Input/output error)"
        self.assertEqual(self.said(), "lost the hub: %s (looking for it; Ctrl-C ends)" % gone)
        start = time.monotonic()
        status, said = send(port, "/console", "tiles")
        self.assertEqual(status, 409)
        self.assertRegex(said, r"^there is no hub: (%s|cannot open .*/hub: No such file or "
                         r"directory)\n$" % re.escape(gone))
        self.assertLess(time.monotonic() - start, 0.5)
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 0, self.out)
        self.assertRegex(self.out, r"^the hub was not there at the end, [^\n]*\nstopped\n$")
        self.assertEqual(self.typed("tiles").count("tiles"), len(self.typed("grid")))

    def test_a_job_from_the_page(self):
        w = self.start(3, cables=test_monitor.CORNER)
        port = self.begin()
        hello = self.hello()
        self.assertEqual(send(port, "/job", "update\n--check"), (200, "ok\n"))
        job = self.job_ends(port)
        self.assertEqual((job["code"], job["job"]), (0, "update --check"))
        self.assertEqual(len(job["lines"]), 8, job)
        self.assertEqual(job["lines"][-1], "--check: nothing was changed")
        for line in ["the page asks for `update --check`"] + job["lines"] + [hello]:
            self.assertEqual(self.said(), line)
        state = json.loads(self.get(port, "/state")[1])     # and the keyboard is there again
        self.assertEqual((state["connected"], len(state["tiles"])), (True, 3))
        page = test_monitor.Events(port)
        self.addCleanup(page.close)
        self.assertEqual(page.next()["kind"], "state")
        w.after(300, lambda: w.pipe("v 2 7 65535 30"))
        message = page.next()
        while message["kind"] != "keys" or not message["depth"]:
            message = page.next()
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 0, self.out)
        self.assertEqual(self.out, "stopped\n")
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"] * 2)

    def sending(self, port):
        """Ask for an update, and wait until it sends a program."""
        self.assertEqual(send(port, "/job", "update"), (200, "ok\n"))
        self.job_ends(port, until=lambda job: any(line.startswith("sending tile ")
                                                  for line in job["lines"]))

    def test_ctrl_c_while_a_job_runs(self):
        w = self.start(1)
        port = self.begin(terminal=True)
        self.hello()
        self.sending(port)
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(60), 0, self.out)
        # the terminal has how far the job is, as the page has
        self.assertGreater(len(re.findall(r"\rthe hub: \d+ of \d+ bytes", self.shown)), 5)
        self.assertNotRegex(self.out, r"\d+ of \d+ bytes")
        said = self.out.splitlines()
        self.assertEqual(said.count(CTRL_C), 1, self.out)
        self.assertGreater(said.index(CTRL_C), said.index("the page asks for `update`"))
        self.assertRegex(said[-2], r"^done: 1 tile now runs version \w+ and the hub now runs "
                         r"version \w+$")
        self.assertEqual(said[-1], "stopped")
        self.assertEqual([w.chip(node).slot for node in (0, "h")], ["b", "b"])
        self.check_console()

    def test_ctrl_c_twice_while_a_job_runs(self):
        w = self.start(1)
        port = self.begin()
        self.hello()
        self.sending(port)
        self.child.send_signal(signal.SIGINT)
        self.job_ends(port, until=lambda job: CTRL_C in job["lines"])
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(30), 0, self.out)
        said = self.out.splitlines()
        self.assertEqual(said.count(CTRL_C), 1, self.out)
        self.assertEqual(said[said.index(CTRL_C) + 1], "stopped")
        self.assertRegex(said[-4], "^No node was restarted: ")
        self.assertEqual(said[-1], "stopped")
        self.assertEqual([w.chip(node).slot for node in (0, "h")], ["a", "a"])
        self.check_console()

    def test_no_hub_and_a_port_that_is_taken(self):
        name = os.path.join(self.dir.name, "ttyACM0")
        child = subprocess.Popen([PIANOTOOL, "--http-port", "0", "--port", name],
                                 stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT)
        self.addCleanup(end, child)
        self.child, self.printed = child, child.stdout.fileno()
        port = int(self.said().split(":")[3].split("/")[0])
        self.assertEqual(self.said(), "no hub yet: cannot open %s: No such file or directory "
                         "(looking for it; Ctrl-C ends)" % name)
        state = json.loads(self.get(port, "/state")[1])
        self.assertEqual((state["connected"], state["tiles"]), (False, []))
        # a second one that wants the same port for its page
        other = subprocess.run([PIANOTOOL, "--http-port", str(port), "--port", name],
                               capture_output=True, stdin=subprocess.DEVNULL, timeout=10)
        self.assertEqual((other.returncode, other.stdout.decode(), other.stderr),
                         (1, "error: cannot serve the page on port %d (Address already in use). "
                          "--http-port names another one.\n" % port, b""))
        child.send_signal(signal.SIGINT)
        out, _ = child.communicate(timeout=10)
        self.assertEqual((child.returncode, out), (0, b"stopped\n"))


if __name__ == "__main__":
    unittest.main()
