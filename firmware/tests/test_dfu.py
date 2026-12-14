#!/usr/bin/env python3
"""Tests for `pianotool hub` (firmware/pianotool/src/dfu.rs): the hub's
first program, over USB, through its chip's ROM.

    python3 tests/test_dfu.py          (or: make test-dfu)

No hub has been here, and no ROM. What stands in for one is `Rom` below:
an imitation made from the two documents the program was written from, the
USB DFU specification 1.1 and ST's AN3156 (the DfuSe additions). It is
strict where they are: a request in a state that has no use for it is
stalled and is an error, the flash is NOR flash that only an erase sets
bits in, an operation takes the time the ROM said it would, and a ROM that
is asked before that time is up counts it. What Artery's ROM does where it
differs from the documents is not here, and nothing here shows it.

The program is started with `--served hub`, as tests/test_pianotool.py
starts it: it asks for its world a line at a time (pianotool/src/served.rs
has the words) and `World` below answers, with a clock that only sleeping
moves.

Three things of the real world's are tried as far as they go without a
device: the numbers its USB calls are made with, against the system's own
header where there is one; the list of devices, in a directory made up
here; and the program as a person starts it, on this computer's USB, which
it is most likely not allowed to open.

Skipped when the program is not built (`make pianotool` builds it).
"""

import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
BUILD = os.path.join(HERE, "..", "build")
sys.path.insert(0, os.path.join(HERE, "..", "tools"))

import mkimage  # noqa: E402

# PIANOTOOL in the environment names another build of it.
PIANOTOOL = os.environ.get("PIANOTOOL") or os.path.join(
    BUILD, "pianotool", "x86_64-unknown-linux-musl", "release", "pianotool")
HUB_FACTORY = os.path.join(BUILD, "hub", "hub_factory.bin")
TILE_FACTORY = os.path.join(BUILD, "tile", "tile_factory.bin")
HUB_SLOT = os.path.join(BUILD, "hub", "hub_a.img")

FLASH_BASE = 0x08000000
FACTORY_LEN = 0x3F000

# The class's requests, its states and its status codes (DFU 1.1).
DNLOAD, UPLOAD, GETSTATUS, CLRSTATUS, GETSTATE, ABORT = 1, 2, 3, 4, 5, 6
(APP_IDLE, APP_DETACH, IDLE, DNLOAD_SYNC, DNBUSY, DNLOAD_IDLE, MANIFEST_SYNC, MANIFEST,
 MANIFEST_WAIT_RESET, UPLOAD_IDLE, ERROR) = range(11)
(OK, ERR_TARGET, ERR_FILE, ERR_WRITE, ERR_ERASE, ERR_CHECK_ERASED, ERR_PROG, ERR_VERIFY,
 ERR_ADDRESS, ERR_NOTDONE, ERR_FIRMWARE, ERR_VENDOR, ERR_USBR, ERR_POR, ERR_UNKNOWN,
 ERR_STALLEDPKT) = range(16)
REQUESTS = {DNLOAD: "DNLOAD", UPLOAD: "UPLOAD", GETSTATUS: "GETSTATUS",
            CLRSTATUS: "CLRSTATUS", GETSTATE: "GETSTATE", ABORT: "ABORT"}

TO_INTERFACE, FROM_INTERFACE, FROM_DEVICE = 0x21, 0xA1, 0x80
GET_DESCRIPTOR = 6


class Stall(Exception):
    """The device refuses the request."""


class Gone(Exception):
    """The device is not on the bus any more."""


class Slow(Exception):
    """The device does not answer in the time it has."""


def string_descriptor(text):
    data = text.encode("utf-16-le")
    return bytes([2 + len(data), 3]) + data


class Device:
    """A USB device: what the system lists of it, and what it answers when
    it is asked what every device is asked."""

    def __init__(self, vendor, product, place, bus=1, address=5, strings=(), inside=b""):
        self.vendor, self.product, self.place = vendor, product, place
        self.bus, self.address = bus, address
        # 1, 2, 3: who made it, what it is, its serial number; then its own
        self.strings = list(strings)
        self.inside = inside            # of its configuration: interfaces and the like
        self.languages = struct.pack("<BBH", 4, 3, 0x0409)
        self.locked = False             # the system does not let this program open it
        self.asked = []                 # every transfer: (kind, request, value, index, bytes)

    def descriptors(self):
        device = struct.pack("<BBHBBBBHHHBBBB", 18, 1, 0x0200, 0, 0, 0, 64,
                             self.vendor, self.product, 0x0200, 1, 2, 3, 1)
        configuration = struct.pack("<BBHBBBBB", 9, 2, 9 + len(self.inside), 1, 1, 0, 0x80, 50)
        return device + configuration + self.inside

    def line(self):
        return "%d %d %04x %04x %s %s" % (self.bus, self.address, self.vendor, self.product,
                                          self.place, self.descriptors().hex())

    def standard(self, request, value, index, length):
        if request != GET_DESCRIPTOR:
            raise Stall
        kind, n = value >> 8, value & 0xFF
        if kind == 1 and n == 0:
            return self.descriptors()[:18][:length]
        if kind == 2 and n == 0:
            return self.descriptors()[18:][:length]
        if kind == 3 and n == 0 and self.languages:
            return self.languages[:length]
        if kind == 3 and 1 <= n <= len(self.strings) and self.strings[n - 1] is not None:
            return string_descriptor(self.strings[n - 1])[:length]
        raise Stall

    def control_in(self, kind, request, value, index, length):
        self.asked.append((kind, request, value, index, length))
        if kind == FROM_DEVICE:
            return self.standard(request, value, index, length)
        raise Stall

    def control_out(self, kind, request, value, index, data):
        self.asked.append((kind, request, value, index, bytes(data)))
        raise Stall

    def claim(self, interface):
        raise AssertionError("an interface of %s was claimed" % self.place)

    def alt(self, interface, alt):
        raise AssertionError("an interface of %s was set" % self.place)

    def closed(self):
        pass


def dfu_interface(alts, attributes, transfer, version, protocol=2, number=0, functional=9,
                  first=0):
    """A DFU interface's descriptors: its alternate settings (the number of
    each one's string), numbered from `first`, and what it says of how it
    takes a program."""
    inside = b""
    for alt, name in enumerate(alts, first):
        inside += struct.pack("<BBBBBBBBB", 9, 4, number, alt, 0, 0xFE, 1, protocol, name)
    if functional == 9:
        inside += struct.pack("<BBBHHH", 9, 0x21, attributes, 255, transfer, version)
    elif functional == 7:               # as the first version of the class had it
        inside += struct.pack("<BBBHH", 7, 0x21, attributes, 255, transfer)
    return inside


FLASH_NAME = "@Internal Flash  /0x08000000/128*002Kg"
OPTION_NAME = "@Option Bytes  /0x1FFFC000/01*512 g"


class Rom(Device):
    """The imitation of a chip's ROM that speaks DfuSe.

    `sector` and `sectors` are what its flash is; `names` is what it says
    of its memories, one for each alternate setting, and may say something
    else. The flash is behind setting `flash_alt`."""

    def __init__(self, world, transfer=2048, attributes=0x0B, version=0x011a,
                 names=(FLASH_NAME, OPTION_NAME), sector=2048, sectors=128, flash_alt=0,
                 vendor=0x2E3C, product=0xDF11, place="1-4", erase_ms=40, write_ms=30,
                 functional=9, **more):
        strings = ["Artery-Tech", "DFU in FS Mode", "0123456789AB"] + list(names)
        inside = dfu_interface([4 + n if name is not None else 0 for n, name in enumerate(names)],
                               attributes, transfer, version, functional=functional)
        super().__init__(vendor, product, place, strings=strings, inside=inside, **more)
        self.world = world
        self.transfer, self.attributes = transfer, attributes
        self.number = 0                 # of its DFU interface
        self.sector, self.size, self.flash_alt = sector, sector * sectors, flash_alt
        self.erase_ms, self.write_ms = erase_ms, write_ms
        # what somebody left in it: no byte of it blank, and every sector its own
        self.flash = bytearray((7 * n + n // sector) % 251 for n in range(self.size))
        self.state, self.status = IDLE, OK
        self.pointer = FLASH_BASE
        self.claimed, self.chosen = False, None
        self.pending = None             # what the next GETSTATUS begins
        self.result = OK                # how what is under way ends
        self.busy_until = 0.0
        self.gone = False
        self.got = 0                    # the class requests that reached it
        self.started = None             # when the ROM started the program

        self.erased = []                # where each erased sector begins
        self.written = []               # (address, bytes)
        self.read = []                  # (address, bytes)
        self.early = []                 # requests that came while it was busy
        self.wrong = []                 # requests no host should make
        # --- what a scenario makes of it ---
        self.fail_erase = {}            # {address: status}
        self.fail_write = {}
        self.rot = {}                   # {address: byte}: what the flash holds there in the end
        self.unplug_at = None           # the class request, counted from 0, that finds it gone
        self.unplug_as = Gone           # or how else that request comes to nothing
        self.stuck = None               # busy for ever, and says so with this poll time
        self.leave = "manifest"         # or "silent", "refuses", "stalls"
        self.poll_idle = 0              # the poll time it gives when nothing is under way
        self.reword = None              # what it makes of each status before it is sent

    # ------------------------------------------------------------ the bus ---

    def claim(self, interface):
        if interface != self.number:
            self.wrong.append("claimed interface %d" % interface)
        self.claimed = True

    def alt(self, interface, alt):
        if interface != self.number or not self.claimed:
            self.wrong.append("set interface %d, claimed: %r" % (interface, self.claimed))
        self.chosen = alt

    def closed(self):
        self.claimed = False

    def transferred(self, kind):
        """Before every transfer: is it there, and does it listen?"""
        if kind != FROM_DEVICE and self.got == self.unplug_at:
            if self.unplug_as is not Gone:
                raise self.unplug_as
            self.gone = True
        if self.gone:
            raise Gone
        if self.world.clock < self.busy_until - 1e-9:
            self.early.append("%.1f ms early" % (1000 * (self.busy_until - self.world.clock)))
            raise Slow
        if kind != FROM_DEVICE:
            self.got += 1

    def control_in(self, kind, request, value, index, length):
        self.transferred(kind)
        if kind == FROM_DEVICE:
            return super().control_in(kind, request, value, index, length)
        self.asked.append((kind, request, value, index, length))
        self.class_request(kind, FROM_INTERFACE, index)
        if request == GETSTATUS:
            answer = self.get_status()
            if self.reword is not None:
                answer = self.reword(answer)
            return answer[:length]
        if request == GETSTATE:
            return bytes([self.state])[:length]
        if request == UPLOAD:
            return self.upload(value, length)
        self.stall()

    def control_out(self, kind, request, value, index, data):
        self.transferred(kind)
        self.asked.append((kind, request, value, index, bytes(data)))
        self.class_request(kind, TO_INTERFACE, index)
        if request == DNLOAD:
            self.download(value, bytes(data))
        elif request == CLRSTATUS:
            if self.state != ERROR or data:
                self.stall()
            self.state, self.status = IDLE, OK
        elif request == ABORT:
            if self.state not in (IDLE, DNLOAD_SYNC, DNLOAD_IDLE, MANIFEST_SYNC, UPLOAD_IDLE) \
                    or data:
                self.stall()
            self.state, self.pending = IDLE, None
        else:
            self.stall()

    def class_request(self, kind, way, index):
        if kind != way or index != self.number:
            self.wrong.append("a request of kind 0x%02x for interface %d" % (kind, index))
        if not self.claimed or self.chosen is None:
            self.wrong.append("a request before the interface was claimed and set")

    def stall(self):
        """A request this state has no use for (DFU 1.1, table A.2.x: the
        device stalls and is in dfuERROR)."""
        if self.state not in (APP_IDLE, APP_DETACH):
            self.state, self.status, self.pending = ERROR, ERR_STALLEDPKT, None
        raise Stall

    # ----------------------------------------------------------- the class ---

    def answer(self, poll_ms):
        return bytes([self.status]) + struct.pack("<I", poll_ms)[:3] + bytes([self.state, 0])

    def get_status(self):
        if self.state == DNLOAD_SYNC:
            # this is when it does what it was sent: it says for how long,
            # and is not to be asked before then
            ms, self.result = self.pending()
            self.pending = None
            self.state = DNBUSY
            if self.stuck is not None:
                return self.answer(self.stuck)
            self.busy_until = self.world.clock + ms / 1000
            return self.answer(ms)
        if self.state == DNBUSY:
            if self.stuck is not None:
                return self.answer(self.stuck)
            if self.result == OK:
                self.state = DNLOAD_IDLE
            else:
                self.state, self.status = ERROR, self.result
            return self.answer(self.poll_idle)
        if self.state == MANIFEST_SYNC:
            if self.leave == "refuses":
                self.state, self.status = ERROR, ERR_FIRMWARE
                return self.answer(0)
            self.started = self.world.clock
            self.gone = True
            if self.leave == "silent":      # it has gone before it answers
                raise Gone
            self.state = MANIFEST
            return self.answer(0)
        return self.answer(self.poll_idle)

    def inside_flash(self, address, length):
        return (self.chosen == self.flash_alt and FLASH_BASE <= address
                and address + length <= FLASH_BASE + self.size)

    def download(self, block, data):
        if self.state not in (IDLE, DNLOAD_IDLE) or len(data) > self.transfer \
                or not self.attributes & 1:
            self.stall()
        if not data:
            # the end of a download: only of one that is under way, and then
            # the ROM leaves for what is in the flash
            if self.state != DNLOAD_IDLE or self.leave == "stalls":
                self.stall()
            self.state = MANIFEST_SYNC
            return
        if block == 0:
            if data[0] == 0x21 and len(data) == 5:
                address = struct.unpack("<I", data[1:])[0]
                self.pending = lambda: self.set_address(address)
            elif data[0] == 0x41 and len(data) == 5:
                address = struct.unpack("<I", data[1:])[0]
                self.pending = lambda: self.erase(address)
            else:
                self.wrong.append("the command %s" % data.hex())
                self.stall()
        elif block == 1:
            self.wrong.append("a download with block number 1")
            self.stall()
        else:
            address = self.pointer + (block - 2) * self.transfer
            self.pending = lambda: self.write(address, data)
        self.state = DNLOAD_SYNC

    def set_address(self, address):
        self.pointer = address
        return 0, OK

    def erase(self, address):
        if not self.inside_flash(address, 1):
            return 0, ERR_ADDRESS
        begins = address - (address - FLASH_BASE) % self.sector
        if begins in self.fail_erase:
            return self.erase_ms, self.fail_erase[begins]
        at = begins - FLASH_BASE
        self.flash[at:at + self.sector] = b"\xff" * self.sector
        self.erased.append(begins)
        return self.erase_ms, OK

    def write(self, address, data):
        if not self.inside_flash(address, len(data)):
            return 0, ERR_ADDRESS
        if address in self.fail_write:
            return self.write_ms, self.fail_write[address]
        at = address - FLASH_BASE
        for n, byte in enumerate(data):
            self.flash[at + n] &= byte      # a write clears bits, and sets none
        self.written.append((address, data))
        for where, byte in self.rot.items():
            if address <= where < address + len(data):
                self.flash[where - FLASH_BASE] = byte
        return self.write_ms, OK

    def upload(self, block, length):
        if self.state not in (IDLE, UPLOAD_IDLE) or length > self.transfer \
                or not self.attributes & 2:
            self.stall()
        if block == 0:
            self.state = IDLE
            return bytes([0x00, 0x21, 0x41])[:length]   # the commands it knows
        if block == 1:
            self.stall()
        address = self.pointer + (block - 2) * self.transfer
        if not self.inside_flash(address, 1):
            self.state, self.status = ERROR, ERR_ADDRESS
            raise Stall
        at = address - FLASH_BASE
        data = bytes(self.flash[at:at + length])
        self.read.append((address, len(data)))
        self.state = UPLOAD_IDLE if len(data) == length else IDLE
        return data

    # ------------------------------------------------------ for the tests ---

    def image(self):
        """What was sent to be written, as one piece: where it begins, and it."""
        pieces = sorted(self.written)
        whole = b""
        for address, data in pieces:
            assert address == pieces[0][0] + len(whole), "a hole or an overlap at 0x%08x" % address
            whole += data
        return (pieces[0][0] if pieces else None), whole

    def requests(self):
        """The class requests it got, in words."""
        said = []
        for kind, request, value, index, rest in self.asked:
            if kind == FROM_DEVICE:
                continue
            name = REQUESTS.get(request, str(request))
            if isinstance(rest, bytes):
                rest = rest.hex() if len(rest) <= 8 else "%d bytes" % len(rest)
            said.append("%s %d %s" % (name, value, rest))
        return said


NO_HUB = "no hub found: no serial port with USB ID 1209:0001"
NOT_ROOT = ("cannot open %s: Permission denied. USB devices are root's to open: run this "
            "with sudo")


class World:
    """What the program asks for, answered: USB devices, a clock that only
    sleeping moves, and somebody who reads what it says."""

    def __init__(self):
        self.clock = 1000.0
        self.devices = []
        self.open = None
        self.said = []
        self.slept = []
        self.helped = None
        self.errors = ""
        self.stop_at = None             # the clock at which somebody presses Stop
        self.stop_when = None           # or what is the case when they do
        self.back_after = 1.5           # the hub's program: so long until its port is there
        self.port = "/dev/ttyACM0"
        self.finds = 0

    def rom(self, **how):
        rom = Rom(self, **how)
        self.devices.append(rom)
        return rom

    def started(self):
        for d in self.devices:
            if getattr(d, "started", None) is not None:
                return d.started
        return None

    def usb(self, words):
        what = words[0]
        if what == "list":
            return "data " + "".join(d.line() + "\n" for d in self.devices).encode().hex()
        if what == "open":
            assert self.open is None, "a second device is opened"
            bus, address = int(words[1]), int(words[2])
            device, = [d for d in self.devices if (d.bus, d.address) == (bus, address)]
            if device.locked:
                node = "/dev/bus/usb/%03d/%03d" % (bus, address)
                return "fail " + (NOT_ROOT % node).encode().hex()
            self.open = device
            return "ok"
        if what == "close":
            if self.open is not None:
                self.open.closed()
            self.open = None
            return "ok"
        device = self.open
        assert device is not None, "usb %s with no device open" % " ".join(words)
        if what == "claim":
            device.claim(int(words[1]))
            return "ok"
        if what == "alt":
            device.alt(int(words[1]), int(words[2]))
            return "ok"
        kind, request, value, index = (int(word) for word in words[1:5])
        try:
            if what == "out":
                data = b"" if words[5] == "-" else bytes.fromhex(words[5])
                assert not kind & 0x80, "a transfer to the device that says from"
                device.control_out(kind, request, value, index, data)
                return "ok"
            assert what == "in" and kind & 0x80, words
            return "data " + device.control_in(kind, request, value, index, int(words[5])).hex()
        except Stall:
            return "fail " + b"stall".hex()
        except Gone:
            return "fail " + b"gone".hex()
        except Slow:
            return "fail " + b"slow".hex()

    def answer(self, word, rest):
        if word == "now":
            return "ok"
        if word == "out":
            self.said.append(bytes.fromhex(rest).decode())
            return "ok"
        if word == "help":
            self.helped = bytes.fromhex(rest).decode()
            return "ok"
        if word == "sleep":
            seconds = float(rest)
            assert seconds >= 0, seconds
            self.slept.append(seconds)
            if self.stop_when is not None and self.stop_when():
                return "int"
            if self.stop_at is not None and self.clock + seconds >= self.stop_at:
                self.clock = max(self.clock, self.stop_at)
                return "int"
            self.clock += seconds
            return "ok"
        if word == "find":
            self.finds += 1
            started = self.started()
            if started is not None and self.clock >= started + self.back_after - 1e-9:
                return "data " + self.port.encode().hex()
            return "fail " + NO_HUB.encode().hex()
        if word == "usb":
            return self.usb(rest.split(" "))
        raise AssertionError("pianotool asked for %r" % ((word, rest),))

    def run(self, *argv):
        """`pianotool hub` with these arguments, to its end: its exit code."""
        if not os.path.exists(PIANOTOOL):
            raise unittest.SkipTest("pianotool is not built (`make pianotool` builds it)")
        with tempfile.TemporaryFile() as errors:
            child = subprocess.Popen([PIANOTOOL, "--served", "hub"] + list(argv),
                                     stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                     stderr=errors)
            try:
                for line in child.stdout:
                    word, _, rest = line.decode().rstrip("\n").partition(" ")
                    if word in ("exit", "sysexit"):
                        return int(rest)
                    answer = self.answer(word, rest)
                    child.stdin.write(("%s %r\n" % (answer, self.clock)).encode())
                    child.stdin.flush()
                raise AssertionError("pianotool ended without a word (exit code %s)"
                                     % child.wait())
            finally:
                child.kill()
                child.wait()
                child.stdin.close()
                child.stdout.close()
                errors.seek(0)
                self.errors = errors.read().decode("utf-8", "replace")


# ------------------------------------------------------------------ the tests ---

INSIDE = "the hub's factory file inside this program"
CHIP = "the hub's chip in its ROM: USB 2e3c:df11 at 1-4, \"DFU in FS Mode\""
WORDS = "its flash, in its own words: " + FLASH_NAME
PART = ("the file's part of it: 126 sectors, 0x08000000 to 0x0803efff, in pieces of 2048 "
        "bytes, and read back")
ANSWERS = "the ROM answers: it is in dfuIDLE, OK: no error"
# 126 sectors of 40 ms; 126 pieces of 30 ms, and 1 ms for each of their addresses
ERASED = "erased 126 sectors, 0x08000000 to 0x0803efff (5.0 s)"
WROTE = "wrote 258048 bytes (3.9 s)"
READ_BACK = "read back 258048 bytes: the same (0.0 s)"
STARTS = "the ROM starts the program"
RUNS = "the hub runs its program: its serial port is /dev/ttyACM0"
CHECKED = "--check: nothing was changed"
REPLUG = "unplug the hub and plug it in again, without the button"
TORN = ("The hub's flash was being written anew and is not whole now: it holds neither\n"
        "the program it had nor all of this one. The ROM is not in the flash and is as\n"
        "it was: unplug the hub, hold BOOT, plug it in, and run this once more.")
HOW_THERE = ("To get it there: unplug the hub, hold its BOOT button down, and plug its socket\n"
             "marked USB into the computer. The button can be let go then.")
NO_ROM = ("error: no hub in its ROM is on USB: no device of Artery's (2e3c:...) that takes "
          "programs.\n" + HOW_THERE)
USAGE = ("usage: pianotool hub [-h] [--check] [--device VVVV:PPPP] [--go {jump,stay}]\n"
         "       [--no-verify] [--assume-layout] [-v] [image]\n")
UNSAID = "it does not say how its flash is laid out"
UNREADABLE = "what it says of its flash is not written as this program can read it: "
NO_GUESS = (".\nNothing is erased on a guess. If this is the hub's chip, --assume-layout takes\n"
            "its flash to be the AT32F405RC's, 128 sectors of 2048 bytes from 0x08000000.")
TAKEN = ("taken to be the AT32F405RC's, 128 sectors of 2048 bytes from 0x08000000 "
         "(--assume-layout)")


def le(address):
    return struct.pack("<I", address).hex()


def requests(sector=2048, transfer=2048, length=FACTORY_LEN, read_back=True, leave=True):
    """What a ROM that is at rest and does all it is asked is sent, in the
    words of Rom.requests()."""
    status = "GETSTATUS 0 6"
    said = [status, status]                 # how is it? and: is it at rest?
    for at in range(FLASH_BASE, FLASH_BASE + length, sector):
        said += ["DNLOAD 0 41" + le(at), status, status]
    for at in range(FLASH_BASE, FLASH_BASE + length, transfer):
        piece = min(transfer, FLASH_BASE + length - at)
        said += ["DNLOAD 0 21" + le(at), status, status,
                 "DNLOAD 2 %d bytes" % piece, status, status]
    home = ["DNLOAD 0 21" + le(FLASH_BASE), status, status]
    if read_back:
        said += home + ["ABORT 0 "]
        for n, at in enumerate(range(0, length, transfer)):
            said.append("UPLOAD %d %d" % (2 + n, min(transfer, length - at)))
        said.append("ABORT 0 ")
    if leave:
        said += home + ["DNLOAD 2 ", status]
    return said


class Case(unittest.TestCase):
    maxDiff = None

    def setUp(self):
        for path in (PIANOTOOL, HUB_FACTORY):
            if not os.path.exists(path):
                self.skipTest("%s is not built (`make pianotool` builds it)"
                              % os.path.relpath(path, os.path.join(HERE, "..")))
        with open(HUB_FACTORY, "rb") as f:
            self.file = f.read()
        image = mkimage.parse_factory(self.file)
        self.words = ("258048 bytes: the bootloader, and in slot A the hub's program, "
                      "version %04x, crc %08x" % (image.version, image.crc))
        self.program = "program: %s, %s" % (INSIDE, self.words)
        self.w = World()
        self.dir = None

    def tearDown(self):
        if self.dir is not None:
            shutil.rmtree(self.dir)

    def put(self, name, data):
        """A file of the test's own."""
        if self.dir is None:
            self.dir = tempfile.mkdtemp(prefix="test_dfu.")
        path = os.path.join(self.dir, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def run_hub(self, *argv, code=0):
        """`pianotool hub`: what it said, after the line on its file."""
        got = self.w.run(*argv)
        self.assertEqual((got, self.w.errors), (code, ""), self.w.said)
        return self.w.said

    def said(self, *argv, code=0, program=None):
        said = self.run_hub(*argv, code=code)
        self.assertEqual(said[:1], [program or self.program])
        return said[1:]

    def behaved(self, rom):
        """The ROM was asked nothing it should not be, and never too early."""
        self.assertEqual((rom.wrong, rom.early), ([], []))

    def untouched(self, rom):
        fresh = Rom(World(), sector=rom.sector, sectors=rom.size // rom.sector)
        self.assertEqual(bytes(rom.flash), bytes(fresh.flash))
        self.assertEqual((rom.erased, rom.written), ([], []))

    def whole(self, rom):
        """The flash holds the file, and behind it what it held."""
        fresh = Rom(World(), sector=rom.sector, sectors=rom.size // rom.sector)
        self.assertEqual(bytes(rom.flash[:FACTORY_LEN]), self.file)
        self.assertEqual(bytes(rom.flash[FACTORY_LEN:]), bytes(fresh.flash[FACTORY_LEN:]))
        self.assertEqual(rom.image(), (FLASH_BASE, self.file))


class Flashing(Case):
    """A hub in its ROM, and all goes well."""

    def test_a_new_hub_gets_its_program(self):
        rom = self.w.rom()
        self.assertEqual(self.said(), [CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK,
                                       STARTS, RUNS])
        self.behaved(rom)
        self.whole(rom)
        self.assertIsNotNone(rom.started)
        self.assertIsNone(self.w.open)          # and the device is given back

    def test_what_the_rom_is_sent(self):
        rom = self.w.rom()
        self.said()
        self.assertEqual(rom.requests(), requests())
        self.assertEqual((rom.claimed, rom.chosen), (False, 0))

    def test_the_settings_are_not_erased(self):
        """The chip's last sector is the hub's settings, and the one before
        it is the file's last: 126 of 128 are erased, in their order."""
        rom = self.w.rom()
        self.said()
        self.assertEqual(rom.erased, [FLASH_BASE + 2048 * n for n in range(126)])
        self.assertEqual(bytes(rom.flash[FACTORY_LEN:]), bytes(Rom(World()).flash[FACTORY_LEN:]))
        self.assertNotIn(0xFF, rom.flash[FACTORY_LEN:])

    def test_the_rom_is_given_the_time_it_asks_for(self):
        """It says how long an erase and a write take, and is asked again
        when that is over: the clock has moved by all of it."""
        rom = self.w.rom(erase_ms=250, write_ms=70)
        said = self.said()
        self.assertEqual(said[4:6], ["erased 126 sectors, 0x08000000 to 0x0803efff (31.5 s)",
                                     "wrote 258048 bytes (8.9 s)"])
        self.behaved(rom)
        self.whole(rom)
        self.assertGreaterEqual(rom.started - 1000.0, 126 * 0.25 + 126 * 0.07)

    def test_a_rom_that_wants_time_when_it_is_idle(self):
        rom = self.w.rom()
        rom.poll_idle = 5
        said = self.said()
        self.assertEqual(said[4:6], ["erased 126 sectors, 0x08000000 to 0x0803efff (5.7 s)",
                                     "wrote 258048 bytes (5.2 s)"])
        self.behaved(rom)
        self.whole(rom)

    def test_check_changes_nothing(self):
        rom = self.w.rom()
        self.assertEqual(self.said("--check"), [CHIP, WORDS, PART, ANSWERS, CHECKED])
        self.behaved(rom)
        self.untouched(rom)
        self.assertEqual(rom.requests(), ["GETSTATUS 0 6"])
        self.assertEqual(self.w.clock, 1000.0)
        self.assertIsNone(rom.started)

    def test_not_read_back_when_told_so(self):
        rom = self.w.rom()
        self.assertEqual(self.said("--no-verify"), [
            CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, "not read back (--no-verify)", STARTS,
            RUNS])
        self.assertEqual(rom.requests(), requests(read_back=False))
        self.assertEqual(rom.read, [])
        self.whole(rom)

    def test_the_hub_left_in_its_rom(self):
        rom = self.w.rom()
        self.assertEqual(self.said("--go", "stay"), [
            CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK,
            "the hub stays in its ROM (--go stay). To start its program: " + REPLUG])
        self.assertEqual(rom.requests(), requests(leave=False))
        self.assertEqual((rom.started, rom.state, self.w.finds), (None, IDLE, 0))
        self.whole(rom)

    def test_the_file_inside_is_the_one_that_was_built(self):
        """Named, the file of the build gives what the one inside gives."""
        rom = self.w.rom()
        program = "program: %s, %s" % (HUB_FACTORY, self.words)
        self.assertEqual(self.said(HUB_FACTORY, program=program), [
            CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK, STARTS, RUNS])
        self.whole(rom)

    def test_another_file_is_what_is_written(self):
        """Not the one inside: a factory file that differs from it in a byte
        the checksum does not cover (behind the image, in the bootloader's
        own part)."""
        other = bytearray(self.file)
        at = len(self.file[:mkimage.BOOT_LEN].rstrip(b"\xff")) + 16
        self.assertEqual(other[at], 0xFF)
        other[at] = 0x7F
        path = self.put("other.bin", bytes(other))
        try:
            mkimage.parse_factory(bytes(other))
        except mkimage.Bad as e:
            self.skipTest("no byte to change: %s" % e)
        rom = self.w.rom()
        self.said(path, program="program: %s, %s" % (path, self.words))
        self.assertEqual(rom.image(), (FLASH_BASE, bytes(other)))
        self.assertEqual(bytes(rom.flash[:FACTORY_LEN]), bytes(other))


class Pieces(Case):
    """How much the ROM takes at once is what it says; what Linux lets a
    program send at once is 4096 bytes."""

    def pieces(self, transfer, **how):
        rom = self.w.rom(transfer=transfer, **how)
        said = self.said()
        self.behaved(rom)
        self.whole(rom)
        return rom, said

    def test_of_1024_bytes(self):
        rom, said = self.pieces(1024)
        self.assertEqual(said[2], PART.replace("2048", "1024"))
        self.assertEqual(said[5:7], ["wrote 258048 bytes (7.8 s)", READ_BACK])
        self.assertEqual(rom.requests(), requests(transfer=1024))
        self.assertEqual((len(rom.written), len(rom.read)), (252, 252))

    def test_of_4096_bytes(self):
        rom, said = self.pieces(4096)
        self.assertEqual(said[2], PART.replace("2048", "4096"))
        self.assertEqual(rom.requests(), requests(transfer=4096))

    def test_that_do_not_divide_the_file(self):
        """The last piece is what is left, written and read."""
        rom, said = self.pieces(1000)
        self.assertEqual(said[2], PART.replace("2048", "1000"))
        self.assertEqual(rom.requests(), requests(transfer=1000))
        last = FLASH_BASE + 258000
        self.assertEqual((rom.written[-1][0], len(rom.written[-1][1])), (last, 48))
        self.assertEqual(rom.read[-1], (last, 48))

    def test_of_more_than_can_be_sent(self):
        """Written in pieces of 4096, which a ROM that takes 8192 takes. Not
        read back: a ROM counts what it reads in its own pieces, and those
        cannot be asked for."""
        rom, said = self.pieces(8192)
        self.assertEqual(said[2:], [
            PART.replace("2048", "4096").replace(", and read back", ""), ANSWERS, ERASED,
            "wrote 258048 bytes (2.0 s)",
            "not read back: the ROM reads in pieces of 8192 bytes, and Linux lets this "
            "program ask for 4096 at once", STARTS, RUNS])
        self.assertEqual(rom.requests(), requests(transfer=4096, read_back=False))

    def test_of_a_rom_that_does_not_give_its_flash_to_read(self):
        rom, said = self.pieces(2048, attributes=0x09)
        self.assertEqual(said[2:], [
            PART.replace(", and read back", ""), ANSWERS, ERASED, WROTE,
            "not read back: this ROM does not give its flash to read; it says so of itself",
            STARTS, RUNS])
        self.assertEqual(rom.requests(), requests(read_back=False))

    def test_too_small_to_be_true(self):
        rom = self.w.rom(transfer=32)
        self.assertEqual(self.said(code=1), [
            CHIP, "error: it says that it takes 32 bytes at once, which cannot be right"])
        self.untouched(rom)
        self.assertEqual(rom.requests(), [])


class Verbose(Case):
    def test_what_is_shown(self):
        rom = self.w.rom()
        said = self.said("-v")
        status = lambda state, ms=0: "  < GETSTATUS 0: 00 %02x 00 00 %02x 00" % (ms, state)
        self.assertEqual(said[:12], [
            CHIP,
            "  its descriptors: " + " ".join("%02x" % b for b in rom.descriptors()),
            "  its memory 0: " + FLASH_NAME,
            "  its memory 1: " + OPTION_NAME,
            WORDS, PART, status(IDLE), ANSWERS, status(IDLE),
            "  > DNLOAD 0: 41 00 00 00 08", status(DNBUSY, 40), status(DNLOAD_IDLE)])
        at = said.index(ERASED)
        self.assertEqual(said[at + 1:at + 7], [
            "  > DNLOAD 0: 21 00 00 00 08", status(DNBUSY), status(DNLOAD_IDLE),
            "  > DNLOAD 2: 2048 bytes", status(DNBUSY, 30), status(DNLOAD_IDLE)])
        at = said.index(WROTE)
        self.assertEqual(said[at + 1:at + 7], [
            "  > DNLOAD 0: 21 00 00 00 08", status(DNBUSY), status(DNLOAD_IDLE),
            "  > ABORT 0: no bytes", "  < UPLOAD 2: 2048 bytes", "  < UPLOAD 3: 2048 bytes"])
        self.assertEqual(said[-9:], [
            "  < UPLOAD 127: 2048 bytes", "  > ABORT 0: no bytes", READ_BACK,
            "  > DNLOAD 0: 21 00 00 00 08", status(DNBUSY), status(DNLOAD_IDLE),
            "  > DNLOAD 2: no bytes", status(MANIFEST), STARTS, RUNS][1:])
        # every request to the ROM is a line, and the rest is what is said without -v
        self.assertEqual(len([line for line in said if line.startswith("  ")]),
                         3 + len(rom.requests()))
        self.assertEqual([line for line in said if not line.startswith("  ")],
                         [CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK, STARTS, RUNS])

    def test_what_went_wrong_is_shown_where_it_did(self):
        rom = self.w.rom()
        rom.unplug_at = 3
        said = self.said("-v", code=1)
        self.assertEqual(said[-4:], [
            "  > DNLOAD 0: 41 00 00 00 08",
            "  < GETSTATUS 0: -> the device has gone",
            "error: erasing the sector at 0x08000000: the hub is not on USB any more (its "
            "plug? its power?)", TORN])

    def test_a_request_that_is_refused(self):
        rom = self.w.rom()
        rom.leave = "stalls"
        said = self.said("-v")
        self.assertEqual(said[-2:], [
            "  > DNLOAD 2: no bytes -> refused (a stall)",
            "The program is in the flash. The ROM did not start it (starting the program: "
            "the ROM refused the request): " + REPLUG + "."])


class Finding(Case):
    """Which device is the hub in its ROM, and what is said when none is."""

    # a keyboard's interface: its own descriptor, and where its keys come from
    HID = bytes([9, 4, 0, 0, 1, 3, 1, 1, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 65, 0,
                 7, 5, 0x81, 3, 8, 0, 10])

    def nothing_asked(self, *devices):
        for device in devices:
            self.assertEqual(device.asked, [])

    def test_nothing_on_usb(self):
        self.assertEqual(self.said(code=1), [NO_ROM])

    def test_a_hub_that_runs_its_program(self):
        """It is on USB as itself, and says how it gets into its ROM."""
        hub = Device(0x1209, 0x0001, "1-2", address=9)
        self.w.devices.append(hub)
        self.assertEqual(self.said(code=1), [
            NO_ROM + "\nThe hub that is plugged in runs its program. `bootloader hub` on "
            "its console\nputs it into its ROM without the button; and a newer program for "
            "a hub that\nruns goes through itself: pianotool update."])
        self.nothing_asked(hub)

    def test_a_rom_of_somebody_elses(self):
        """Another maker's chip in its ROM is not taken for the hub, and is
        named: under --device it is."""
        rom = self.w.rom(vendor=0x0483, place="3-1")
        self.assertEqual(self.said(code=1), [
            NO_ROM + "\nWhat else here takes programs over USB: 0483:df11 at 3-1.\n"
            "If that is the hub's chip under another name, --device says so."])
        self.untouched(rom)
        self.nothing_asked(rom)

    def test_the_device_that_was_named(self):
        self.w.rom(place="1-9", address=7)
        rom = self.w.rom(vendor=0x0483, place="3-1")
        self.assertEqual(self.said("--device", "0483:DF11"), [
            CHIP.replace("2e3c:df11 at 1-4", "0483:df11 at 3-1"), WORDS, PART, ANSWERS,
            ERASED, WROTE, READ_BACK, STARTS, RUNS])
        self.whole(rom)
        self.untouched(self.w.devices[0])

    def test_two_that_could_be_it(self):
        one, two = self.w.rom(), self.w.rom(place="1-5", address=6)
        self.assertEqual(self.said(code=1), [
            "error: more than one device could be the hub in its ROM: 2e3c:df11 at 1-4, "
            "2e3c:df11 at 1-5. Unplug all but one"])
        self.nothing_asked(one, two)

    def test_a_device_of_arterys_that_takes_no_programs(self):
        """Such as a hub's chip running somebody's program."""
        self.w.devices.append(Device(0x2E3C, 0x5740, "1-7"))
        self.assertEqual(self.said(code=1), [NO_ROM])

    def test_the_named_device_takes_no_programs(self):
        self.w.devices.append(Device(0x2E3C, 0x5740, "1-7"))
        self.assertEqual(self.said("--device", "2e3c:5740", code=1), [
            "error: the device 2e3c:5740 at 1-7 does not take programs over USB: it has no "
            "DFU interface"])

    def test_the_named_device_is_not_there(self):
        self.w.rom()
        self.assertEqual(self.said("--device", "2e3c:5740", code=1), [
            "error: no device 2e3c:5740 is on USB.\n" + HOW_THERE])

    def test_a_keyboard_is_not_a_rom(self):
        """A keyboard's own descriptor has the number of the one that says
        how a device takes programs; it is behind another interface."""
        self.w.devices.append(Device(0x046D, 0xC31C, "1-1", address=3, inside=self.HID))
        self.w.devices.append(Device(0x2E3C, 0xC31C, "1-2", address=4, inside=self.HID))
        self.assertEqual(self.said(code=1), [NO_ROM])
        self.nothing_asked(*self.w.devices)

    def test_a_rom_behind_another_interface(self):
        """Its DFU interface is not the first, and has that keyboard's
        descriptor before it: the requests go to the interface it is."""
        rom = self.w.rom()
        rom.inside = self.HID + dfu_interface([4, 5], 0x0B, 2048, 0x011a, number=1)
        rom.number = 1
        self.assertEqual(self.said(), [CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK,
                                       STARTS, RUNS])
        self.behaved(rom)
        self.whole(rom)
        self.assertEqual({a[3] for a in rom.asked if a[0] != FROM_DEVICE}, {1})

    def test_a_keyboard_behind_a_rom_that_does_not_say_how(self):
        """The keyboard's descriptor is not taken for the ROM's word on how
        it takes a program."""
        rom = self.w.rom(functional=0)
        rom.inside += self.HID[:2] + b"\x01" + self.HID[3:]
        self.assertEqual(self.said(code=1), [
            CHIP, "error: it does not say how it takes a program (no DFU functional "
            "descriptor), and this program does not guess"])
        self.untouched(rom)

    def test_a_rom_with_a_second_interface_that_takes_programs(self):
        """What that one has is not the first one's: here, the flash."""
        rom = self.w.rom(names=(OPTION_NAME, FLASH_NAME))
        rom.inside = (dfu_interface([4], 0x0B, 2048, 0x011a)
                      + dfu_interface([5], 0x0B, 2048, 0x011a, number=1))
        self.assertEqual(self.said(code=1), [
            CHIP, "error: none of its memories is at 0x08000000: " + OPTION_NAME])
        self.untouched(rom)

    def test_an_interface_of_its_class_that_takes_no_programs(self):
        """DFU is one of the things class 0xFE is for: its subclass 1."""
        inside = bytearray(dfu_interface([0], 0x0B, 2048, 0x011a))
        inside[6] = 3
        device = Device(0x2E3C, 0xDF11, "1-4", inside=bytes(inside))
        self.w.devices.append(device)
        self.assertEqual(self.said(code=1), [NO_ROM])
        self.nothing_asked(device)

    def test_what_its_second_configuration_has(self):
        """A device is in its first: what only the second has is not there."""
        device = Device(0x2E3C, 0xDF11, "1-4", inside=self.HID)
        dfu = dfu_interface([0], 0x0B, 2048, 0x011a)
        first = device.descriptors()
        second = struct.pack("<BBHBBBBB", 9, 2, 9 + len(dfu), 1, 2, 0, 0x80, 50) + dfu
        device.descriptors = lambda: first + second
        self.w.devices.append(device)
        self.assertEqual(self.said(code=1), [NO_ROM])
        self.nothing_asked(device)

    def test_somebody_elses_device_that_runs_its_program(self):
        """It takes programs once it is sent to its bootloader (DFU's other
        half): not in a ROM now, and not named as one."""
        device = Device(0x0483, 0x5740, "3-2",
                        inside=dfu_interface([0], 0x0B, 2048, 0x0110, protocol=1))
        self.w.devices.append(device)
        self.assertEqual(self.said(code=1), [NO_ROM])
        self.nothing_asked(device)

    def test_another_device_with_the_hubs_vendor(self):
        """1209 is the vendor of every project with an ID from pid.codes."""
        self.w.devices.append(Device(0x1209, 0x0002, "1-2", address=9))
        self.assertEqual(self.said(code=1), [NO_ROM])

    def test_a_rom_that_is_roots_to_open(self):
        rom = self.w.rom()
        rom.locked = True
        for argv in ((), ("--check",)):
            self.w.said = []
            self.assertEqual(self.said(*argv, code=1), [
                "error: cannot open /dev/bus/usb/001/005: Permission denied. USB devices "
                "are root's to open: run this with sudo"])
        self.nothing_asked(rom)


class NoRomAndCheck(Case):
    """--check with no ROM to look at: is this computer's USB this program's
    to use? A device is asked what it is, a root hub if there is one."""

    def check(self, *devices):
        self.w.devices += devices
        said = self.said("--check", code=1)
        self.assertEqual(said[1:], [NO_ROM])
        self.assertIsNone(self.w.open)
        return said[0]

    def test_no_devices_at_all(self):
        self.assertEqual(self.check(), "this computer lists no USB devices at all")

    def test_a_root_hub_answers(self):
        mouse = Device(0x046D, 0xC077, "1-1", bus=1, address=2)
        root = Device(0x1D6B, 0x0002, "usb1", bus=1, address=1)
        self.assertEqual(self.check(mouse, root), (
            "this computer's USB answers this program: its device 1d6b:0002 at usb1 says "
            "what it is, and that is what the system has of it"))
        self.assertEqual((mouse.asked, root.asked), ([], [(0x80, 6, 0x0100, 0, 18)]))

    def test_any_device_where_there_is_no_root_hub(self):
        mouse = Device(0x046D, 0xC077, "5-1", bus=5, address=2)
        self.assertEqual(self.check(mouse), (
            "this computer's USB answers this program: its device 046d:c077 at 5-1 says "
            "what it is, and that is what the system has of it"))

    def test_not_roots(self):
        root = Device(0x1D6B, 0x0003, "usb2", bus=2, address=1)
        root.locked = True
        self.assertEqual(self.check(root), (
            "this computer's USB is not this program's to use: cannot open "
            "/dev/bus/usb/002/001: Permission denied. USB devices are root's to open: run "
            "this with sudo"))
        self.assertEqual(root.asked, [])

    def test_the_device_says_something_else(self):
        """Then the call is not what this program takes it for."""
        root = Device(0x1D6B, 0x0002, "usb1", bus=1, address=1)
        root.standard = lambda *asked: b"\x12\x01\x00\x03" + bytes(14)
        self.assertEqual(self.check(root), (
            "this computer's device 1d6b:0002 at usb1 was asked what it is, and said "
            "something else than the system has of it: 12 01 00 03" + " 00" * 14))

    def test_the_device_says_half_of_it(self):
        root = Device(0x1D6B, 0x0002, "usb1", bus=1, address=1)
        root.standard = lambda *asked: root.descriptors()[:8]
        self.assertEqual(self.check(root), (
            "this computer's device 1d6b:0002 at usb1 was asked what it is, and said "
            "something else than the system has of it: 12 01 00 02 00 00 00 40"))

    def test_the_device_does_not_answer(self):
        for fail, word in ((Stall, "refused (a stall)"), (Gone, "the device has gone"),
                           (Slow, "no answer in time")):
            with self.subTest(word):
                self.w = World()
                root = Device(0x1D6B, 0x0002, "usb1", bus=1, address=1)

                def standard(*asked, fail=fail):
                    raise fail
                root.standard = standard
                self.assertEqual(self.check(root), (
                    "this computer's device 1d6b:0002 at usb1 was asked what it is: "
                    + word))

    def test_nothing_is_asked_without_check(self):
        root = Device(0x1D6B, 0x0002, "usb1", bus=1, address=1)
        self.w.devices.append(root)
        self.assertEqual(self.said(code=1), [NO_ROM])
        self.assertEqual(root.asked, [])


class Shapes(Case):
    """What the ROM says of itself: how it takes a program, and how its
    flash is laid out. Nothing is erased before all of it fits."""

    def refused(self, *said, argv=(), **how):
        rom = self.w.rom(**how)
        self.assertEqual(self.said(*argv, code=1), list(said))
        self.untouched(rom)
        self.assertEqual(rom.requests(), [])
        self.assertIsNone(self.w.open)

    def test_no_word_on_how_it_takes_a_program(self):
        self.refused(CHIP, "error: it does not say how it takes a program (no DFU functional "
                     "descriptor), and this program does not guess", functional=0)

    def test_plain_dfu(self):
        """Without ST's additions there is no address to write at."""
        self.refused(CHIP, "error: it speaks DFU 1.10, which has no addresses and no "
                     "erasing. This program speaks ST's kind, 1.1a, as the ROMs of such "
                     "chips do", version=0x0110)

    def test_the_first_dfu(self):
        """Its descriptor has seven bytes and no version: 1.0."""
        self.refused(CHIP, "error: it speaks DFU 1.00, which has no addresses and no "
                     "erasing. This program speaks ST's kind, 1.1a, as the ROMs of such "
                     "chips do", functional=7)

    def test_it_takes_no_programs(self):
        self.refused(CHIP, "error: it says of itself that it takes no programs",
                     attributes=0x0A)

    def test_sectors_of_4096_bytes(self):
        """As bigger chips of Artery's have: half as many are erased."""
        name = "@Internal Flash  /0x08000000/64*004Kg"
        rom = self.w.rom(names=(name,), sector=4096, sectors=64)
        self.assertEqual(self.said(), [
            CHIP, "its flash, in its own words: " + name,
            PART.replace("126 sectors", "63 sectors"), ANSWERS,
            "erased 63 sectors, 0x08000000 to 0x0803efff (2.5 s)", WROTE, READ_BACK, STARTS,
            RUNS])
        self.assertEqual(rom.requests(), requests(sector=4096))
        self.behaved(rom)
        self.whole(rom)

    def test_sectors_the_file_does_not_fill(self):
        """Its end is in the middle of one: erasing that would take the
        settings, which are behind the file."""
        name = "@Internal Flash  /0x08000000/16*016Kg"
        self.refused(CHIP, "its flash, in its own words: " + name,
                     "error: the file does not go into this chip: its sector at 0x0803c000 "
                     "has 16384 bytes, and the file does not fill it: erasing it would take "
                     "what the file does not give back",
                     names=(name,), sector=16384, sectors=16)

    def test_a_flash_that_is_too_small(self):
        name = "@Internal Flash  /0x08000000/64*002Kg"
        self.refused(CHIP, "its flash, in its own words: " + name,
                     "error: the file does not go into this chip: it has no flash at "
                     "0x08020000", names=(name,), sectors=64)

    def test_a_flash_that_is_not_both_erased_and_written(self):
        """The letter's three low bits say read, erased, written: a is
        only read, c is not written, e is not erased."""
        for letter in "abcde":
            with self.subTest(letter):
                self.w = World()
                name = "@Internal Flash  /0x08000000/128*002K" + letter
                self.refused(CHIP, "its flash, in its own words: " + name,
                             "error: the file does not go into this chip: its flash at "
                             "0x08000000 cannot be erased and written", names=(name,))

    def test_a_sector_of_a_megabyte(self):
        name = "@Internal Flash  /0x08000000/01*001Mg"
        self.refused(CHIP, "its flash, in its own words: " + name,
                     "error: the file does not go into this chip: its sector at 0x08000000 "
                     "has 1048576 bytes, and the file does not fill it: erasing it would take "
                     "what the file does not give back", names=(name,))

    def test_a_flash_in_two_stretches(self):
        """The second begins where the first ends."""
        name = "@Internal Flash  /0x08000000/64*002Kg,64*002Kg"
        rom = self.w.rom(names=(name,))
        self.assertEqual(self.said(), [
            CHIP, "its flash, in its own words: " + name, PART, ANSWERS, ERASED, WROTE,
            READ_BACK, STARTS, RUNS])
        self.behaved(rom)
        self.whole(rom)

    def test_two_memories_where_the_flash_is(self):
        """The first of them is the one."""
        rom = self.w.rom(names=(FLASH_NAME, "@Flash Again  /0x08000000/128*002Kg"))
        self.assertEqual(self.said(), [CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK,
                                       STARTS, RUNS])
        self.assertEqual(rom.chosen, 0)
        self.behaved(rom)
        self.whole(rom)

    def test_a_memory_that_ends_before_the_flash(self):
        """It begins below 0x08000000 and does not reach it."""
        rom = self.w.rom(names=("@Low  /0x00000000/08*001Kg", FLASH_NAME), flash_alt=1)
        self.assertEqual(self.said(), [CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK,
                                       STARTS, RUNS])
        self.assertEqual(rom.chosen, 1)
        self.behaved(rom)
        self.whole(rom)

    def test_no_memory_where_the_flash_is(self):
        other = "@OTP  /0x1FFF7800/01*512 e"
        self.refused(CHIP, "error: none of its memories is at 0x08000000: %s; %s"
                     % (OPTION_NAME, other), names=(OPTION_NAME, other))

    def test_the_flash_is_its_second_memory(self):
        rom = self.w.rom(names=(OPTION_NAME, FLASH_NAME), flash_alt=1)
        self.assertEqual(self.said(), [CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK,
                                       STARTS, RUNS])
        self.assertEqual(rom.chosen, 1)
        self.behaved(rom)
        self.whole(rom)

    # -- a ROM that does not say how its flash is laid out, or not so that it
    # -- can be read: left alone, unless somebody says which chip it is

    def unknown(self, what, alt=0, **how):
        """Refused as it is, looked at or not; and with --assume-layout the
        flash is the hub's chip's, behind setting `alt`."""
        for argv in ((), ("--check",), ("--no-verify", "--go", "stay")):
            with self.subTest(argv):
                self.w = World()
                self.refused(CHIP, "error: " + what + NO_GUESS, argv=argv, **how)
        self.w = World()
        rom = self.w.rom(**how)
        self.assertEqual(self.said("--check", "--assume-layout"),
                         [CHIP, what, TAKEN, PART, ANSWERS, CHECKED])
        self.untouched(rom)
        self.w = World()
        rom = self.w.rom(flash_alt=alt, **how)
        self.assertEqual(self.said("--assume-layout"), [
            CHIP, what, TAKEN, PART, ANSWERS, ERASED, WROTE, READ_BACK, STARTS, RUNS])
        self.assertEqual(rom.chosen, alt)
        self.behaved(rom)
        self.whole(rom)

    def test_a_memory_without_a_name(self):
        self.unknown(UNSAID, names=(None,))

    def test_a_memory_without_a_name_that_is_not_numbered_0(self):
        """The setting that is chosen is the one the device has."""
        rom = self.w.rom(names=(None,), flash_alt=3)
        rom.inside = dfu_interface([0], 0x0B, 2048, 0x011a, first=3)
        said = self.said("--assume-layout")
        self.assertEqual(said[1:], [UNSAID, TAKEN, PART, ANSWERS, ERASED, WROTE, READ_BACK,
                                    STARTS, RUNS])
        self.assertEqual(rom.chosen, 3)
        self.behaved(rom)
        self.whole(rom)

    def test_a_name_that_says_nothing_of_the_layout(self):
        self.unknown(UNSAID, names=("Internal Flash", "Option Bytes"))

    def test_a_layout_that_cannot_be_read(self):
        """It begins as such a name does. What it means is not guessed at:
        it may well say that this is another chip."""
        for name in ("@Internal Flash  /0x08000000/128*002Xg",    # no such unit
                     "@Internal Flash  /0x08000000/128*002K",     # nothing on what it takes
                     "@Internal Flash  /0x08000000/128*002KG",
                     "@Internal Flash  /0x08000000/128*002Kg!",
                     "@Internal Flash  /0x08000000/128 * 002Kg",
                     "@Internal Flash  /0x08000000/000*002Kg",
                     "@Internal Flash  /0x08000000/128*000Kg",
                     "@Internal Flash  /0x08000000/128x002Kg",
                     "@Internal Flash  /0x08000000/",
                     "@Internal Flash  /0x08000000",
                     "@Internal Flash  /08000000/128*002Kg",
                     "@Internal Flash  /0x0800000g/128*002Kg",
                     "@Internal Flash  /128*002Kg",
                     "@Internal Flash  /0xFFFFF800/02*002Kg",     # past the last address
                     "@Internal Flash"):
            with self.subTest(name):
                self.unknown(UNREADABLE + name, names=(name,))

    def test_a_layout_that_cannot_be_read_beside_one_that_can(self):
        """The one that cannot is the flash, as far as anybody knows: its
        setting is the one that is taken."""
        name = "@Internal Flash  /0x08000000/128*002Xg"
        self.unknown(UNREADABLE + name, names=(OPTION_NAME, name), alt=1)
        self.unknown(UNREADABLE + name, names=(name, OPTION_NAME))

    def test_two_layouts_that_cannot_be_read(self):
        first, second = "@Internal Flash  /0x08000000/128*002Xg", "@Option Bytes"
        self.unknown(UNREADABLE + first + "; " + second, names=(first, second))

    def test_blanks_around_a_layout(self):
        """They are nothing: it is read as it is without them."""
        for name in (FLASH_NAME + " ", " " + FLASH_NAME, FLASH_NAME + "   ",
                     "@Internal Flash  / 0x08000000 / 128*002Kg ",
                     "@Internal Flash  /0x08000000/ 64*002Kg , 64*002Kg "):
            with self.subTest(name):
                self.w = World()
                rom = self.w.rom(names=(name,))
                self.assertEqual(self.said("--check"), [
                    CHIP, "its flash, in its own words: " + name.strip(), PART, ANSWERS,
                    CHECKED])
                self.untouched(rom)

    def test_a_name_that_counts_its_end_in(self):
        """As C code makes a string: the zero behind it is none of it."""
        rom = self.w.rom(names=(FLASH_NAME + "\0", OPTION_NAME + "\0\0"))
        self.assertEqual(self.said("--check"), [CHIP, WORDS, PART, ANSWERS, CHECKED])
        self.untouched(rom)

    def test_a_smaller_chip_with_a_blank_behind_what_it_says(self):
        """It says that it has half the flash, and is believed: nothing of
        it is erased for a file that does not go into it."""
        name = "@Internal Flash  /0x08000000/064*002Kg "
        for argv in ((), ("--check",), ("--assume-layout",), ("--check", "--assume-layout")):
            with self.subTest(argv):
                self.w = World()
                self.refused(CHIP, "its flash, in its own words: " + name.strip(),
                             "error: the file does not go into this chip: it has no flash at "
                             "0x08020000", argv=argv, names=(name,), sectors=64)

    def test_what_it_says_is_what_counts(self):
        """--assume-layout is for a ROM that does not say. One that does is
        taken at its word, with it or without."""
        rom = self.w.rom()
        self.assertEqual(self.said("--assume-layout"), [
            CHIP, WORDS, PART, ANSWERS, ERASED, WROTE, READ_BACK, STARTS, RUNS])
        self.behaved(rom)
        self.whole(rom)
        self.w = World()
        other = "@OTP  /0x1FFF7800/01*512 e"
        self.refused(CHIP, "error: none of its memories is at 0x08000000: %s; %s"
                     % (OPTION_NAME, other), argv=("--assume-layout",),
                     names=(OPTION_NAME, other))

    def test_no_languages(self):
        """A device need not say which languages its strings are in:
        American English is asked for."""
        rom = self.w.rom()
        rom.languages = b""
        self.assertEqual(self.said("--check"), [CHIP, WORDS, PART, ANSWERS, CHECKED])
        self.assertEqual([a[3] for a in rom.asked if a[0] == FROM_DEVICE],
                         [0, 0x0409, 0x0409, 0x0409])

    def test_its_language_is_the_one_asked_for(self):
        rom = self.w.rom()
        rom.languages = struct.pack("<BBHH", 6, 3, 0x0407, 0x0409)
        self.assertEqual(self.said("--check"), [CHIP, WORDS, PART, ANSWERS, CHECKED])
        self.assertEqual([a[2:4] for a in rom.asked if a[0] == FROM_DEVICE],
                         [(0x0300, 0), (0x0302, 0x0407), (0x0304, 0x0407), (0x0305, 0x0407)])

    def test_no_name_of_its_own(self):
        rom = self.w.rom()
        rom.strings[1] = None
        self.assertEqual(self.said("--check"), [
            "the hub's chip in its ROM: USB 2e3c:df11 at 1-4", WORDS, PART, ANSWERS, CHECKED])

    def test_a_name_with_what_a_terminal_would_obey(self):
        rom = self.w.rom()
        rom.strings[1] = "DFU\x1b[2J in ä"
        self.assertEqual(self.said("--check")[0],
                         "the hub's chip in its ROM: USB 2e3c:df11 at 1-4, \"DFU?[2J in ä\"")

    def named(self, answer):
        """A ROM whose answer on what it is called is made into this."""
        rom = self.w.rom()
        plain = rom.standard

        def standard(request, value, index, length):
            got = plain(request, value, index, length)
            return answer(got) if value == 0x0302 else got
        rom.standard = standard
        return self.said("--check")

    def test_a_name_with_more_behind_it(self):
        """What a device sends behind a string's own length is not of it."""
        self.assertEqual(self.named(lambda got: got + b"!\x00?\x00"),
                         [CHIP, WORDS, PART, ANSWERS, CHECKED])

    def test_a_name_that_is_no_string(self):
        """Another descriptor is what it answers with: it has no name, then."""
        self.assertEqual(self.named(lambda got: bytes([len(got), 1]) + got[2:]), [
            "the hub's chip in its ROM: USB 2e3c:df11 at 1-4", WORDS, PART, ANSWERS, CHECKED])

    def test_unplugged_while_it_says_what_it_is(self):
        """Not taken for a ROM that has nothing to say."""
        rom = self.w.rom()
        rom.gone = True
        self.assertEqual(self.said(code=1), [
            "error: asking it what it is: the hub is not on USB any more (its plug? its "
            "power?)"])
        self.assertIsNone(self.w.open)


# Which request is which, counted from 0, when the ROM is at rest and takes
# pieces of 2048 bytes (see requests()).
FIRST_ERASE = 2                         # then its two statuses, 126 times
FIRST_WRITE = FIRST_ERASE + 126 * 3     # an address and its statuses, a piece and its
FIRST_READ = FIRST_WRITE + 126 * 6      # an address and its statuses, ABORT, 126 pieces, ABORT
LEAVING = FIRST_READ + 4 + 126 + 1      # an address and its statuses, the end, a status
GONE = "the hub is not on USB any more (its plug? its power?)"
UNREAD = ("All of the program was written, and it was not read back to its end: whether\n"
          "the flash holds it as it was sent is not known. To know: unplug the hub, hold\n"
          "BOOT, plug it in, and run this once more.")
BEFORE = [CHIP, WORDS, PART, ANSWERS]


class States(Case):
    """What somebody left the ROM in."""

    def left_in(self, state, status=OK):
        rom = self.w.rom()
        rom.state, rom.status = state, status
        return rom

    def brought_to_rest(self, rom, answers, by):
        self.assertEqual(self.said(), [CHIP, WORDS, PART, answers, ERASED, WROTE, READ_BACK,
                                       STARTS, RUNS])
        status = "GETSTATUS 0 6"
        self.assertEqual(rom.requests(), [status, status, by, status] + requests()[2:])
        self.behaved(rom)
        self.whole(rom)

    def test_an_error(self):
        rom = self.left_in(ERROR, ERR_VERIFY)
        self.brought_to_rest(rom, "the ROM answers: it is in dfuERROR, errVERIFY: what was "
                             "written does not read back the same", "CLRSTATUS 0 ")

    def test_a_download_under_way(self):
        rom = self.left_in(DNLOAD_IDLE)
        self.brought_to_rest(rom, "the ROM answers: it is in dfuDNLOAD-IDLE, OK: no error",
                             "ABORT 0 ")

    def test_a_read_under_way(self):
        rom = self.left_in(UPLOAD_IDLE)
        self.brought_to_rest(rom, "the ROM answers: it is in dfuUPLOAD-IDLE, OK: no error",
                             "ABORT 0 ")

    def test_an_error_it_does_not_let_go_of(self):
        rom = self.left_in(ERROR, ERR_UNKNOWN)
        plain = rom.control_out

        def control_out(kind, request, value, index, data):
            if request == CLRSTATUS:
                rom.asked.append((kind, request, value, index, bytes(data)))
            else:
                plain(kind, request, value, index, data)
        rom.control_out = control_out
        self.assertEqual(self.said(code=1), [
            CHIP, WORDS, PART,
            "the ROM answers: it is in dfuERROR, errUNKNOWN: something went wrong, and the "
            "device does not know what",
            "error: bringing the ROM to rest: it stays in dfuERROR"])
        self.untouched(rom)
        self.assertEqual(rom.requests().count("CLRSTATUS 0 "), 8)

    def test_a_program_of_its_own(self):
        """A device that takes programs while it runs one (DFU's other
        half) is not in its ROM, and is not sent there."""
        rom = self.left_in(APP_IDLE)
        self.assertEqual(self.said(code=1), [
            CHIP, WORDS, PART,
            "error: the device runs a program of its own (it is in appIDLE) and is not in "
            "its ROM: this program does not send it there"])
        self.untouched(rom)
        self.assertEqual(rom.requests(), ["GETSTATUS 0 6"])

    def test_about_to_start_a_program(self):
        rom = self.left_in(MANIFEST_WAIT_RESET)
        answers = "the ROM answers: it is in dfuMANIFEST-WAIT-RESET, OK: no error"
        self.assertEqual(self.said(code=1), [
            CHIP, WORDS, PART, answers,
            "error: the ROM is about to start a program (it is in dfuMANIFEST-WAIT-RESET): "
            "unplug the hub, hold BOOT, and plug it in again"])
        self.untouched(rom)
        self.w.said = []
        self.assertEqual(self.said("--check"), [CHIP, WORDS, PART, answers, CHECKED])

    def test_a_state_there_is_no_name_for(self):
        rom = self.left_in(11)
        self.assertEqual(self.said(code=1), [
            CHIP, WORDS, PART, "the ROM answers: it is in state 11, OK: no error",
            "error: the ROM is in a state this program does not know (state 11)"])
        self.untouched(rom)


class RomErrors(Case):
    """The ROM says that something went wrong."""

    def test_an_erase_fails(self):
        rom = self.w.rom()
        rom.fail_erase[0x08001800] = ERR_ERASE
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08001800: the ROM says errERASE: erasing failed "
            "(it is in dfuERROR)", TORN])
        self.assertEqual(rom.erased, [0x08000000, 0x08000800, 0x08001000])
        self.assertEqual(rom.written, [])
        self.behaved(rom)
        self.assertIsNone(self.w.open)

    def test_the_first_erase_fails(self):
        """How far it came is not known: the flash is not what it was."""
        rom = self.w.rom()
        rom.fail_erase[0x08000000] = ERR_ERASE
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000000: the ROM says errERASE: erasing failed "
            "(it is in dfuERROR)", TORN])

    PROTECTED = ("the ROM says errVENDOR: an error of the vendor's own (it is in dfuERROR)\n"
                 "ST's ROMs say that of a flash that is protected against reading and "
                 "writing.\nIf this one means the same: this program takes no protection "
                 "off. Artery's\nICP/ISP programmer does, and the chip is erased by it.")

    def test_a_protected_flash(self):
        """The ROM will not begin, and the flash is as it was: nothing is
        said of a flash that is not whole."""
        rom = self.w.rom()
        rom.fail_erase[0x08000000] = ERR_VENDOR
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000000: " + self.PROTECTED])
        self.untouched(rom)

    def test_the_vendors_error_later(self):
        rom = self.w.rom()
        rom.fail_erase[0x08000800] = ERR_VENDOR
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000800: " + self.PROTECTED, TORN])

    def test_the_first_erase_is_refused(self):
        rom = self.w.rom()
        rom.attributes = 0x0A           # what it said was that it takes programs
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000000: the ROM refused the request"])
        self.untouched(rom)

    def test_an_address_it_does_not_have(self):
        """A ROM whose flash is smaller than it says."""
        rom = self.w.rom(sectors=64)
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08020000: the ROM says errADDRESS: the address "
            "is out of range (it is in dfuERROR)", TORN])
        self.assertEqual(len(rom.erased), 64)

    def test_the_first_erase_is_not_for_this_chip(self):
        """What the ROM says is about what it was asked, and not about how
        it went: it has not begun, and the flash is as it was."""
        for status, words in ((ERR_TARGET, "errTARGET: the file is not for this device"),
                              (ERR_ADDRESS, "errADDRESS: the address is out of range")):
            with self.subTest(words):
                self.w = World()
                rom = self.w.rom()
                rom.fail_erase[0x08000000] = status
                self.assertEqual(self.said(code=1), BEFORE + [
                    "error: erasing the sector at 0x08000000: the ROM says %s (it is in "
                    "dfuERROR)" % words])
                self.untouched(rom)

    def test_a_write_fails(self):
        rom = self.w.rom()
        rom.fail_write[0x08002000] = ERR_PROG
        self.assertEqual(self.said(code=1), BEFORE + [
            ERASED, "error: writing at 0x08002000: the ROM says errPROG: writing failed (it "
            "is in dfuERROR)", TORN])
        self.assertEqual([at for at, _ in rom.written],
                         [0x08000000, 0x08000800, 0x08001000, 0x08001800])
        self.behaved(rom)

    def test_the_flash_holds_something_else(self):
        rom = self.w.rom()
        rom.rot[0x08012345] = self.file[0x12345] ^ 0x24
        self.assertEqual(self.said(code=1), BEFORE + [
            ERASED, WROTE,
            "error: what the flash holds is not what was written: at 0x08012345 it reads "
            "0x%02x, the program has 0x%02x" % (self.file[0x12345] ^ 0x24, self.file[0x12345]),
            TORN])
        self.assertIsNone(rom.started)
        self.assertEqual(rom.read[-1], (0x08012000, 2048))

    def test_the_first_byte_of_a_piece_is_looked_at(self):
        rom = self.w.rom()
        rom.rot[0x08012000] = self.file[0x12000] ^ 0x01
        self.assertEqual(self.said(code=1)[-2:], [
            "error: what the flash holds is not what was written: at 0x08012000 it reads "
            "0x%02x, the program has 0x%02x" % (self.file[0x12000] ^ 0x01, self.file[0x12000]),
            TORN])

    def test_the_last_byte_is_looked_at(self):
        rom = self.w.rom()
        last = FLASH_BASE + FACTORY_LEN - 1
        rom.rot[last] = 0x00
        self.assertEqual(self.said(code=1)[-2:], [
            "error: what the flash holds is not what was written: at 0x%08x it reads 0x00, "
            "the program has 0xff" % last, TORN])

    def test_a_read_that_is_cut_short(self):
        rom = self.w.rom()
        plain = rom.upload
        rom.upload = lambda block, length: plain(block, length)[:2048 if block < 9 else 512]
        self.assertEqual(self.said(code=1), BEFORE + [
            ERASED, WROTE,
            "error: reading back at 0x08003800: the ROM gave 512 bytes of the 2048 it was "
            "asked for", UNREAD])

    def test_busy_for_ever(self):
        """Half a second at a time, it says; after 30 s that is enough."""
        rom = self.w.rom()
        rom.stuck = 500
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000000: the ROM is still busy after 30 s", TORN])
        self.assertEqual(self.w.slept[2:], [0.5] * 61)
        self.assertEqual(self.w.clock, 1030.5)

    def test_busy_and_no_time_at_all(self):
        """A poll time of 0 from a ROM that is busy: it is not asked without
        a pause, which would be all this computer does."""
        rom = self.w.rom()
        rom.stuck = 0
        self.assertEqual(self.said(code=1)[-2:], [
            "error: erasing the sector at 0x08000000: the ROM is still busy after 30 s", TORN])
        self.assertEqual(set(self.w.slept[2:]), {0.001})
        self.assertLess(self.w.clock, 1030.01)

    def test_busy_for_hours_it_says(self):
        """The longest it can ask for is over four hours: ten seconds at a
        time is what it gets."""
        rom = self.w.rom()
        rom.stuck = 0xFFFFFF
        self.assertEqual(self.said(code=1)[-2:], [
            "error: erasing the sector at 0x08000000: the ROM is still busy after 30 s", TORN])
        self.assertEqual(self.w.slept[2:], [10.0] * 4)


class Sloppy(Case):
    """A ROM whose status and state do not say the same: an error in either
    one is an error."""

    def reworded(self, state, status=None, to=None):
        """A ROM that says this status with every `state` it says, or this
        state in its place."""
        rom = self.w.rom()

        def reword(answer):
            if answer[4] != state:
                return answer
            answer = bytearray(answer)
            if status is not None:
                answer[0] = status
            if to is not None:
                answer[4] = to
            return bytes(answer)
        rom.reword = reword
        return rom

    def test_busy_and_an_error(self):
        rom = self.reworded(DNBUSY, status=ERR_WRITE)
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000000: the ROM says errWRITE: the memory "
            "cannot be written (it is in dfuDNBUSY)", TORN])
        self.assertEqual(rom.requests(), requests()[:4])

    def test_done_and_an_error(self):
        rom = self.reworded(DNLOAD_IDLE, status=ERR_ERASE)
        self.assertEqual(self.said(code=1), BEFORE + [
            "error: erasing the sector at 0x08000000: the ROM says errERASE: erasing failed "
            "(it is in dfuDNLOAD-IDLE)", TORN])
        self.assertEqual(rom.requests(), requests()[:5])

    def test_at_rest_and_an_error(self):
        """Before anything is begun: nothing is."""
        rom = self.w.rom()
        rom.status = ERR_VERIFY
        self.assertEqual(self.said(code=1), BEFORE[:3] + [
            "the ROM answers: it is in dfuIDLE, errVERIFY: what was written does not read "
            "back the same",
            "error: bringing the ROM to rest: the ROM says errVERIFY: what was written does "
            "not read back the same (it is in dfuIDLE)"])
        self.untouched(rom)
        self.assertEqual(rom.requests(), ["GETSTATUS 0 6"] * 2)

    def test_a_status_of_five_bytes(self):
        rom = self.w.rom()
        rom.reword = lambda answer: answer[:5]
        self.assertEqual(self.said(code=1), BEFORE[:3] + [
            "error: asking the ROM how it is: its status has 5 bytes, not 6"])
        self.untouched(rom)
        self.assertEqual(rom.requests(), ["GETSTATUS 0 6"])

    def not_started(self, rom):
        rom.leave = "refuses"
        said = self.said()
        self.assertEqual(said[:7], BEFORE + [ERASED, WROTE, READ_BACK])
        self.whole(rom)
        self.assertEqual(self.w.finds, 0)
        return said[7:]

    def test_no_to_the_start_in_its_state_alone(self):
        rom = self.reworded(ERROR, status=OK)
        self.assertEqual(self.not_started(rom), [
            Unplugged.NOT_STARTED % "the ROM says OK: no error (it is in dfuERROR)"])

    def test_no_to_the_start_in_its_status_alone(self):
        rom = self.reworded(ERROR, to=DNLOAD_IDLE)
        self.assertEqual(self.not_started(rom), [
            Unplugged.NOT_STARTED % ("the ROM says errFIRMWARE: the program in the device is "
                                     "broken (it is in dfuDNLOAD-IDLE)")])


class Unplugged(Case):
    """The hub goes while it is worked on: what is said of its flash is
    what is known of it."""

    def unplugged(self, at, how=Gone, code=1):
        rom = self.w.rom()
        rom.unplug_at, rom.unplug_as = at, how
        said = self.said(code=code)
        self.assertEqual(said[:4], BEFORE[:3] + said[3:4])
        self.assertIsNone(self.w.open)
        self.assertEqual(len(rom.requests()), at)
        return rom, said[3:]

    def test_before_it_is_asked_how_it_is(self):
        rom, said = self.unplugged(0)
        self.assertEqual(said, ["error: asking the ROM how it is: " + GONE])
        self.untouched(rom)

    def test_before_the_first_erase(self):
        """The ROM never got it: the flash is as it was."""
        rom, said = self.unplugged(FIRST_ERASE)
        self.assertEqual(said, [ANSWERS, "error: erasing the sector at 0x08000000: " + GONE])
        self.untouched(rom)

    def test_in_the_first_erase(self):
        rom, said = self.unplugged(FIRST_ERASE + 1)
        self.assertEqual(said, [ANSWERS, "error: erasing the sector at 0x08000000: " + GONE,
                                TORN])

    def test_in_the_erase(self):
        rom, said = self.unplugged(FIRST_ERASE + 3 * 31)
        self.assertEqual(said, [ANSWERS, "error: erasing the sector at 0x0800f800: " + GONE,
                                TORN])
        self.assertEqual(len(rom.erased), 31)

    def test_in_the_write(self):
        for at in (FIRST_WRITE + 6 * 52, FIRST_WRITE + 6 * 52 + 3, FIRST_WRITE + 6 * 52 + 5):
            with self.subTest(at):
                self.w = World()
                rom, said = self.unplugged(at)
                self.assertEqual(said, [ANSWERS, ERASED, "error: writing at 0x0801a000: " + GONE,
                                        TORN])
                self.assertEqual(len(rom.erased), 126)

    def test_before_the_read(self):
        rom, said = self.unplugged(FIRST_READ + 3)
        self.assertEqual(said, [ANSWERS, ERASED, WROTE,
                                "error: reading the flash back: " + GONE, UNREAD])
        self.whole(rom)

    def test_in_the_read(self):
        rom, said = self.unplugged(FIRST_READ + 4 + 6)
        self.assertEqual(said, [ANSWERS, ERASED, WROTE,
                                "error: reading back at 0x08003000: " + GONE, UNREAD])
        self.whole(rom)

    NOT_STARTED = ("The program is in the flash. The ROM did not start it (starting the "
                   "program: %s): " + REPLUG + ".")

    def test_after_the_read(self):
        """All of it was read and was the same: that stands."""
        for at in (LEAVING - 1, LEAVING, LEAVING + 1, LEAVING + 3):
            with self.subTest(at):
                self.w = World()
                rom, said = self.unplugged(at, code=0)
                self.assertEqual(said, [ANSWERS, ERASED, WROTE, READ_BACK,
                                        self.NOT_STARTED % GONE])
                self.whole(rom)
                self.assertEqual(self.w.finds, 0)

    def test_a_rom_that_does_not_answer(self):
        rom, said = self.unplugged(FIRST_WRITE + 6 * 52 + 3, how=Slow)
        self.assertEqual(said, [ANSWERS, ERASED, "error: writing at 0x0801a000: the ROM did "
                                "not answer in time", TORN])

    def test_a_rom_that_refuses_a_piece(self):
        rom, said = self.unplugged(FIRST_WRITE + 6 * 52 + 3, how=Stall)
        self.assertEqual(said, [ANSWERS, ERASED, "error: writing at 0x0801a000: the ROM "
                                "refused the request", TORN])

    def test_a_rom_that_refuses_to_be_read(self):
        """It said that it gives its flash to read."""
        rom, said = self.unplugged(FIRST_READ + 4, how=Stall)
        self.assertEqual(said, [ANSWERS, ERASED, WROTE, "error: reading back at 0x08000000: "
                                "the ROM refused the request", UNREAD])


class Stopping(Case):
    """Stop, in the page; Ctrl-C at a terminal."""

    def stopped(self, rom):
        said = self.said(code=130)
        self.assertEqual(said[:4], BEFORE)
        self.assertIsNone(self.w.open)
        self.assertIsNone(rom.started)
        return said[4:]

    def test_at_once(self):
        rom = self.w.rom()
        self.w.stop_at = self.w.clock
        self.assertEqual(self.stopped(rom), ["stopped"])
        self.untouched(rom)
        self.assertEqual(rom.requests(), ["GETSTATUS 0 6"])

    def test_in_the_erase(self):
        rom = self.w.rom()
        self.w.stop_at = self.w.clock + 2.0
        self.assertEqual(self.stopped(rom), ["stopped", TORN])
        self.assertEqual((len(rom.erased), self.w.clock), (51, 1002.0))

    def test_in_the_write(self):
        rom = self.w.rom()
        self.w.stop_at = self.w.clock + 7.0
        self.assertEqual(self.stopped(rom), [ERASED, "stopped", TORN])
        self.assertEqual((len(rom.written), self.w.clock), (64, 1007.0))

    def test_in_the_read(self):
        rom = self.w.rom()
        self.w.stop_when = lambda: len(rom.read) == 5
        self.assertEqual(self.stopped(rom), [ERASED, WROTE, "stopped", UNREAD])
        self.whole(rom)

    def test_while_the_hub_is_waited_for(self):
        """The program is in the flash and was started: nothing is left to
        say of the flash."""
        rom = self.w.rom()
        self.w.back_after = 100
        self.w.stop_when = lambda: self.w.finds == 3
        said = self.said(code=130)
        self.assertEqual(said, BEFORE + [ERASED, WROTE, READ_BACK, STARTS, "stopped"])
        self.whole(rom)


class Leaving(Case):
    """The ROM is told to start what was written, and the hub is waited for."""

    def left(self, how="manifest", **world):
        rom = self.w.rom()
        rom.leave = how
        for name, value in world.items():
            setattr(self.w, name, value)
        said = self.said()
        self.assertEqual(said[:7], BEFORE + [ERASED, WROTE, READ_BACK])
        self.whole(rom)
        self.behaved(rom)
        return rom, said[7:]

    def test_the_hub_shows_up(self):
        rom, said = self.left(port="/dev/ttyACM3")
        self.assertEqual(said, [STARTS, "the hub runs its program: its serial port is "
                                "/dev/ttyACM3"])
        self.assertEqual(self.w.slept[-6:], [0.25] * 6)
        self.assertEqual(self.w.clock, rom.started + 1.5)

    def test_a_rom_that_goes_without_a_word(self):
        """It starts the program before it has answered: the same."""
        rom, said = self.left("silent")
        self.assertEqual(said, [STARTS, RUNS])
        self.assertEqual(rom.requests(), requests())

    def test_the_hub_shows_up_at_the_last(self):
        rom, said = self.left(back_after=8.0)
        self.assertEqual(said, [STARTS, RUNS])
        self.assertEqual((self.w.finds, self.w.clock), (33, rom.started + 8.0))

    def test_the_hub_does_not_show_up(self):
        rom, said = self.left(back_after=8.1)
        self.assertEqual(said, [STARTS, "The program is in the flash, and no hub has shown up "
                                "within 8 s: " + REPLUG + "."])
        self.assertEqual((self.w.finds, self.w.clock), (33, rom.started + 8.0))

    def test_the_rom_says_no(self):
        rom, said = self.left("refuses")
        self.assertEqual(said, [Unplugged.NOT_STARTED % (
            "the ROM says errFIRMWARE: the program in the device is broken (it is in "
            "dfuERROR)")])
        self.assertEqual(self.w.finds, 0)

    def test_the_rom_refuses_the_request(self):
        rom, said = self.left("stalls")
        self.assertEqual(said, [Unplugged.NOT_STARTED % "the ROM refused the request"])
        self.assertEqual(self.w.finds, 0)


BUILD = os.path.dirname(os.path.dirname(HUB_FACTORY))
FACTORY_NAME = "the hub's factory file, build/hub/hub_factory.bin"


class Files(Case):
    """What is not the hub's factory file does not get near the chip."""

    def setUp(self):
        super().setUp()
        self.rom = self.w.rom()

        def usb(words):
            raise AssertionError("USB was asked for %r" % (words,))
        self.w.usb = usb

    def refused(self, path, why):
        self.assertEqual(self.run_hub(path, code=1), ["error: " + why.replace("PATH", path)])
        self.untouched(self.rom)
        self.w.said = []
        self.assertEqual(self.run_hub("--check", path, code=1),
                         ["error: " + why.replace("PATH", path)])

    def built(self, *names):
        path = os.path.join(BUILD, *names)
        if not os.path.exists(path):
            self.skipTest("%s is not built" % os.path.join(*names))
        return path

    def test_an_elf_file(self):
        self.refused(self.built("hub", "hub_a.elf"),
                     "PATH is an ELF file; the ROM takes the plain binary (.bin)")

    def test_an_intel_hex_file(self):
        lines = b":020000040800F2\r\n:10000000" + b"00" * 16 + b"F0\r\n:00000001FF\r\n"
        self.refused(self.put("hub.hex", lines), "PATH looks like an Intel HEX file; the ROM "
                     "takes the plain binary (.bin)")

    SLOT = ("PATH is a program for one of the two slots behind the bootloader.\n"
            "A hub that runs gets those through itself: pianotool update. What this\n"
            "writes is " + FACTORY_NAME)

    def test_a_program_for_a_slot(self):
        for name in ("hub_a.bin", "hub_a.img", "hub_b.bin", "hub_b.img"):
            with self.subTest(name):
                self.w.said = []
                self.refused(self.built("hub", name), self.SLOT)

    def test_a_tiles_program_for_a_slot(self):
        self.refused(self.built("tile", "tile_a.img"), self.SLOT)

    def test_the_tiles_factory_file(self):
        """The same size, the same bootloader's place, the wrong board."""
        self.refused(self.built("tile", "tile_factory.bin"),
                     "PATH is the tile's factory file, not the hub's")

    def test_a_file_of_another_size(self):
        self.refused(self.put("short.bin", self.file[:1000]),
                     "PATH is 1000 bytes; " + FACTORY_NAME + ", has 258048")
        self.w.said = []
        self.refused(self.put("long.bin", self.file + b"\xff"),
                     "PATH is 258049 bytes; " + FACTORY_NAME + ", has 258048")
        self.w.said = []
        self.refused(self.put("none.bin", b""),
                     "PATH is 0 bytes; " + FACTORY_NAME + ", has 258048")

    def test_a_program_with_a_wrong_bit(self):
        broken = bytearray(self.file)
        broken[0x9000] ^= 0x10
        self.refused(self.put("bit.bin", broken), self.NOT_WHOLE + "behind the bootloader: "
                     "the checksum at its end is not that of its bytes")

    def test_a_blank_flash(self):
        self.refused(self.put("blank.bin", b"\xff" * FACTORY_LEN),
                     self.NOT_WHOLE + "too short to be a program")

    def test_a_file_that_is_not_there(self):
        self.refused(os.path.join(os.path.dirname(self.put("is.bin", b"")), "not.bin"),
                     "cannot read PATH: No such file or directory")

    def test_a_directory(self):
        self.refused(os.path.dirname(self.put("is.bin", b"")),
                     "cannot read PATH: Is a directory")

    NOT_WHOLE = "PATH has the size of a factory file and is not a whole one: "

    def test_a_file_without_its_bootloader(self):
        boot = mkimage.BOOT_LEN
        self.refused(self.put("noboot.bin", b"\xff" * boot + self.file[boot:]),
                     self.NOT_WHOLE + "too short to be a program")

    def test_a_bootloader_that_cannot_start(self):
        """The bootloader has no checksum; where it starts is looked at."""
        self.refused(self.put("sp.bin", bytes(4) + self.file[4:]), self.NOT_WHOLE
                     + "its first word, the stack pointer, is 0x00000000, which is not in RAM")

    def test_something_behind_the_program(self):
        self.refused(self.put("more.bin", self.file[:-1] + b"\x00"),
                     self.NOT_WHOLE + "something follows the image in slot A")

    def test_the_other_slots_program_behind_the_bootloader(self):
        boot = mkimage.BOOT_LEN
        with open(self.built("hub", "hub_b.img"), "rb") as f:
            other = f.read()
        self.refused(self.put("b.bin", self.file[:boot] + other.ljust(FACTORY_LEN - boot, b"\xff")),
                     self.NOT_WHOLE + "the image behind the bootloader is linked for slot B")

    def test_the_tiles_program_behind_the_hubs_bootloader(self):
        boot = mkimage.BOOT_LEN
        with open(self.built("tile", "tile_factory.bin"), "rb") as f:
            tile = f.read()
        self.refused(self.put("mix.bin", self.file[:boot] + tile[boot:]),
                     "PATH is the tile's factory file, not the hub's")


class Arguments(Case):
    def setUp(self):
        super().setUp()
        self.rom = self.w.rom()

    def test_help(self):
        for flag in ("-h", "--help"):
            with self.subTest(flag):
                self.w.helped = None
                self.assertEqual((self.w.run(flag), self.w.errors, self.w.said), (0, "", []))
                text = self.w.helped
                self.assertTrue(text.startswith(USAGE + "\nThe hub's first program, over USB"))
                for option in ("  image  ", "  -h, --help  ", "  --check  ",
                               "  --device VVVV:PPPP  ", "  --go {jump,stay}  ",
                               "  --no-verify  ", "  --assume-layout  ", "  -v, --verbose  "):
                    self.assertEqual(text.count("\n" + option), 1, option)
                self.assertTrue(text.endswith(
                    "\n  dfu-util -a 0 -d 2e3c:df11 -s 0x08000000:leave -D hub_factory.bin\n"
                    "does, which is the other way if this one fails.\n"))
                self.assertLessEqual(max(len(line) for line in text.split("\n")), 80)
                self.assertEqual(self.rom.asked, [])

    def test_help_before_what_is_wrong(self):
        """As the tool's other commands have it: what comes first."""
        self.assertEqual((self.w.run("--check", "-h", "--nothing"), self.w.errors), (0, ""))
        self.assertTrue(self.w.helped.startswith(USAGE))
        self.wrong(["--nothing", "-h"], "unrecognized arguments: --nothing", helped=True)

    def wrong(self, argv, why, helped=False):
        self.assertEqual((self.w.run(*argv), self.w.said), (2, []))
        self.assertEqual(self.w.helped is not None, helped)
        self.assertEqual(self.w.errors, USAGE + "pianotool hub: error: " + why + "\n")
        self.assertEqual(self.rom.asked, [])

    def test_what_is_not_an_argument(self):
        self.wrong(["a", "b"], "unrecognized arguments: b")
        self.wrong(["--nothing"], "unrecognized arguments: --nothing")
        self.wrong(["-x", "a"], "unrecognized arguments: -x")
        self.wrong(["--check=yes"], "ignored explicit argument 'yes'")

    def test_an_argument_without_its_word(self):
        self.wrong(["--go"], "argument --go: expected one argument")
        self.wrong(["--check", "--device"], "argument --device: expected one argument")

    def test_a_choice_there_is_not(self):
        self.wrong(["--go", "fly"],
                   "argument --go: invalid choice: 'fly' (choose from 'jump', 'stay')")

    def test_what_is_not_a_usb_id(self):
        for word in ("2e3c", "xyz:1", "0x2e3c:0xdf11", "12345:1", ":", "2e3c:", "2e3c:df11:1",
                     "+2e3c:df11", "2e3c: df11", "", "00002e3c:df11", "2e3c:0df11",
                     "+2e3:df11", "2e3c:+df1"):
            with self.subTest(word):
                self.wrong(["--device", word], "argument --device: a USB ID is two numbers in "
                           "hex, the vendor's and the product's, as in 2e3c:df11; not '%s'"
                           % word)

    def test_the_arguments_as_they_may_be_written(self):
        for argv in (["--device=2E3C:DF11"], ["--device", "2e3c:DF11"], ["--go=jump"],
                     ["--go", "stay", "-v"], ["--verbose", "--no-verify"], ["--assume-layout"],
                     ["--device", "2e3c:df11", "--go", "stay", "--no-verify", "-v"]):
            with self.subTest(argv):
                self.w = World()
                rom = self.w.rom()
                said = self.said("--check", *argv)
                self.assertEqual(said[-1], CHECKED)
                self.untouched(rom)

    def test_a_file_whose_name_begins_with_a_dash(self):
        self.assertEqual(self.run_hub("--check", "--", "-x", code=1),
                         ["error: cannot read -x: No such file or directory"])

    def test_a_file_of_ones_own(self):
        """The same bytes as the file inside: said by its name."""
        path = self.put("mine.bin", self.file)
        rom = self.rom
        said = self.said(path, program="program: %s, %s" % (path, self.words))
        self.assertEqual(said, BEFORE + [ERASED, WROTE, READ_BACK, STARTS, RUNS])
        self.whole(rom)


NUMBERS_C = r"""
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <linux/usbdevice_fs.h>

#define AT(type, field) (unsigned long)offsetof(struct type, field)

int main(void)
{
    printf("USBDEVFS_CONTROL %lu\n", (unsigned long)(unsigned int)USBDEVFS_CONTROL);
    printf("USBDEVFS_SETINTERFACE %lu\n", (unsigned long)(unsigned int)USBDEVFS_SETINTERFACE);
    printf("USBDEVFS_CLAIMINTERFACE %lu\n",
           (unsigned long)(unsigned int)USBDEVFS_CLAIMINTERFACE);
    printf("sizeof ctrltransfer %lu\n", (unsigned long)sizeof(struct usbdevfs_ctrltransfer));
    printf("bRequestType %lu\n", AT(usbdevfs_ctrltransfer, bRequestType));
    printf("bRequest %lu\n", AT(usbdevfs_ctrltransfer, bRequest));
    printf("wValue %lu\n", AT(usbdevfs_ctrltransfer, wValue));
    printf("wIndex %lu\n", AT(usbdevfs_ctrltransfer, wIndex));
    printf("wLength %lu\n", AT(usbdevfs_ctrltransfer, wLength));
    printf("timeout %lu\n", AT(usbdevfs_ctrltransfer, timeout));
    printf("data %lu\n", AT(usbdevfs_ctrltransfer, data));
    printf("sizeof setinterface %lu\n", (unsigned long)sizeof(struct usbdevfs_setinterface));
    printf("interface %lu\n", AT(usbdevfs_setinterface, interface));
    printf("altsetting %lu\n", AT(usbdevfs_setinterface, altsetting));
    printf("EPIPE %d\nENODEV %d\nESHUTDOWN %d\nETIMEDOUT %d\n",
           EPIPE, ENODEV, ESHUTDOWN, ETIMEDOUT);
    return 0;
}
"""


def tool(*argv):
    """pianotool itself, with nothing between it and this computer."""
    done = subprocess.run([PIANOTOOL] + list(argv), stdin=subprocess.DEVNULL,
                          stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
    return done.returncode, done.stdout.decode(), done.stderr.decode()


class RealWorld(Case):
    """Where the imitation ends: what the program asks of Linux itself.
    No test here has a device to ask; these look at what can be looked at."""

    def test_the_numbers_of_the_calls(self):
        """The requests to Linux's USB and what they carry, written out in
        the program by hand: the same as the system's own header has them."""
        cc = shutil.which("gcc") or shutil.which("cc")
        if cc is None:
            self.skipTest("no C compiler")
        source = self.put("numbers.c", NUMBERS_C.encode())
        program = os.path.join(self.dir, "numbers")
        built = subprocess.run([cc, "-o", program, source], stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
        if built.returncode != 0:
            self.skipTest("this computer's compiler does not build with <linux/usbdevice_fs.h>: "
                          + built.stdout.decode("utf-8", "replace")[:300])
        theirs = subprocess.run([program], stdout=subprocess.PIPE, check=True).stdout.decode()
        self.assertEqual(theirs.count("\n"), 18)
        self.assertEqual(tool("--served", "usbnumbers"), (0, theirs, ""))

    def device(self, where, name, rom, vendor=None, product=None, bus=None, address=None,
               descriptors=None):
        """A device as Linux shows it under /sys/bus/usb/devices."""
        at = os.path.join(where, name)
        os.mkdir(at)
        files = {"idVendor": "%04x\n" % rom.vendor if vendor is None else vendor,
                 "idProduct": "%04x\n" % rom.product if product is None else product,
                 "busnum": "%d\n" % rom.bus if bus is None else bus,
                 "devnum": "%d\n" % rom.address if address is None else address}
        for file, text in files.items():
            if text != "":
                with open(os.path.join(at, file), "w") as f:
                    f.write(text)
        if descriptors is not False:
            with open(os.path.join(at, "descriptors"), "wb") as f:
                f.write(rom.descriptors())

    def test_the_devices_as_linux_shows_them(self):
        """The imitation's devices are handed to the program in the words
        it makes of what Linux shows: of the same devices, the same words."""
        self.put("nothing", b"")
        where = os.path.join(self.dir, "devices")
        os.mkdir(where)
        rom = Rom(World(), place="1-4", bus=1, address=12)
        root = Device(0x1D6B, 0x0002, "usb1", bus=1, address=1, inside=bytes(range(7)))
        far = Rom(World(), place="3-2.1.4", bus=3, address=104, vendor=0x0483)
        for d in (rom, root, far):
            self.device(where, d.place, d)
        # and what is not a device, or not one that can be read
        self.device(where, "1-4:1.0", rom)                          # an interface of one
        self.device(where, "1-5", rom, descriptors=False)
        self.device(where, "1-6", rom, vendor="")
        self.device(where, "1-7", rom, product="what\n")
        self.device(where, "1-8", rom, bus="one\n")
        self.device(where, "1-9", rom, address="-1\n")
        with open(os.path.join(where, "1-90"), "w") as f:
            f.write("a file\n")
        lines = "".join(d.line() + "\n" for d in (rom, far, root))
        nodes = "/dev/bus/usb/001/012\n/dev/bus/usb/003/104\n/dev/bus/usb/001/001\n"
        self.assertEqual(tool("--served", "usbfind", where), (0, lines + nodes, ""))

    def test_no_devices(self):
        where = os.path.join(os.path.dirname(self.put("nothing", b"")), "devices")
        self.assertEqual(tool("--served", "usbfind", where), (0, "", ""))
        os.mkdir(where)
        self.assertEqual(tool("--served", "usbfind", where), (0, "", ""))

    ANY = (r"this computer's USB is not this program's to use: cannot open "
           r"/dev/bus/usb/\d{3}/\d{3}: .+\. USB devices are root's to open: run this with sudo",
           r"this computer's USB answers this program: its device [0-9a-f]{4}:[0-9a-f]{4} at "
           r"\S+ says what it is, and that is what the system has of it",
           r"this computer's device [0-9a-f]{4}:[0-9a-f]{4} at \S+ was asked what it is.*",
           r"this computer lists no USB devices at all")

    def test_this_computer(self):
        """`pianotool hub --check` as somebody runs it before there is a
        hub: the file, then this computer's own USB, then that there is no
        hub. It changes nothing and needs nothing plugged in."""
        code, out, errors = tool("hub", "--check")
        if code == 0 and CHECKED in out:
            self.skipTest("a hub in its ROM is plugged into this computer")
        wanted = "^%s\n(%s)\n%s\n$" % (re.escape(self.program), "|".join(self.ANY),
                                        re.escape(NO_ROM))
        self.assertRegex(out, wanted)
        self.assertEqual((code, errors), (1, ""))

    def test_this_computers_devices(self):
        """What the program lists of this computer is what Linux shows."""
        where = "/sys/bus/usb/devices"
        if not os.path.isdir(where):
            self.skipTest("no " + where)
        code, out, errors = tool("--served", "usbfind", where)
        self.assertEqual((code, errors), (0, ""))
        lines = out.splitlines()
        devices, nodes = lines[:len(lines) // 2], lines[len(lines) // 2:]
        self.assertEqual(len(devices), len(nodes))
        for line, node in zip(devices, nodes):
            bus, address, vendor, product, place, descriptors = line.split(" ")
            self.assertEqual(node, "/dev/bus/usb/%03d/%03d" % (int(bus), int(address)))
            with open(os.path.join(where, place, "idVendor")) as f:
                self.assertEqual(f.read().strip(), vendor)
            raw = bytes.fromhex(descriptors)
            self.assertEqual((raw[0], raw[1]), (18, 1), place)
            self.assertEqual("%02x%02x:%02x%02x" % (raw[9], raw[8], raw[11], raw[10]),
                             vendor + ":" + product)


if __name__ == "__main__":
    unittest.main()
