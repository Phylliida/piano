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
import os
import re
import select
import signal
import subprocess
import sys
import tempfile
import threading
import time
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
