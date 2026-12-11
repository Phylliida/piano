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
it sends. `Inside` at the end is for that.

Skipped when the program is not built (`make pianotool` builds it).

What is not tested here is what the scripts' tests do not test either:
none of it has met a board.
"""

import inspect
import io
import os
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))

import flash_tile  # noqa: E402
import update  # noqa: E402
import test_first_flash  # noqa: E402
import test_flash_tile  # noqa: E402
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


if __name__ == "__main__":
    unittest.main()
