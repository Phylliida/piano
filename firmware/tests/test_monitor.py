#!/usr/bin/env python3
"""Tests for tools/monitor.py and the page it serves, tools/monitor.html.

    python3 tests/test_monitor.py       (or: make test-tools)

`ModelTest` gives the monitor's model the console's lines as core/console.c
and core/hub.c print them and looks at what the page would be sent.
`FeedTest` and `PageTest` are the way to the pages: who is sent what, and
what the server answers a browser.

`ScriptTest` runs the page's own script in node, against the little of a
browser's document that tests/monitor_page.js is, and reads what the page
would show: the names on the keys, the table, the log. Skipped where there
is no node.

`KeyboardTest` runs the monitor against tests/hubsim.c, the hub's and the
tiles' own programs behind a pipe, with test_update.py's `World` as the
clock. Keys go down there (the simulator's `v`), tiles and the hub come and
go, and what the monitor makes of it is compared with what happened. One
of its tests plays every key in five tunings and holds the note the page
writes on the key against the one the hub played. Skipped when
build/host/hubsim is not built (`make test-tools` builds it).

Not tested: what a browser makes of the page. One has drawn it from a
simulated keyboard's state and somebody has looked at the picture; nothing
here looks again. And no real hub: the console's lines are the simulator's,
which are the hub's own program's, over a pipe and not over USB.
"""

import http.client
import io
import json
import os
import re
import shutil
import subprocess
import sys
import time
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
sys.path.insert(0, HERE)

import flash_tile  # noqa: E402
import monitor  # noqa: E402
import test_update as rig  # noqa: E402

HUBSIM = rig.HUBSIM
NODE = shutil.which("node")
PAGE_JS = os.path.join(HERE, "monitor_page.js")

# Three tiles: tile 0 has the hub's cable in W, one tile east of it and one
# north. The numbers are the simulator's; the hub has its own.
CORNER = [(0, "E", 1, "W"), (0, "N", 2, "S")]

TILES = """\
0 f804fd21 at 0,0 parent W hops 0 fw 0003
1 9e8d454f at 0,1 parent S hops 1 fw 0003 S at 1 Mbaud
2 08090757 unplaced (no info yet)
3 tiles""".split("\n")

GRID = """\
hub on tile 0
1 x 2
  1
  0
unplaced: 2
problem: tile 1 port E and tile 5 port W do not agree
slow: tile 1 port S to tile 0 port N, 1 Mbaud: 3 tries at more failed""".split("\n")

INFO_0 = """\
tile 0 id f804fd21 at 0,0
heard 63 ms ago, 0 keys down
firmware 0003, 8 x 5 keys, not calibrated
to the hub: port W, 0 tiles between
W: the hub, 4 Mbaud
N: tile 1 port S, 1 Mbaud: 3 tries at more failed
E: nobody
S: nobody
up 40 s, 2 bad frames, 0 frames dropped from a full queue""".split("\n")

STATS = """\
notes: 0 late, 0 lost, 0 started and 0 stopped by STATE
tiles: 0 times silent, 0 frames from more tiles than fit
commands: 0 unanswered
usb: 0 midi messages and 12 characters dropped
cable: 3 bad frames, 0 dropped from a full queue, 4 Mbaud""".split("\n")


GET = """\
base = 48
stepa = 4
stepb = 7
divisions = 12
period = 1200
tune = 0
channel = 1
mpe = 0
pitchbend = 48
vel1 = 100
vel127 = 12000
bend = 0
aftertouch = 0
atfrom = 0
pd = 15""".split("\n")

VERSION = "piano hub, firmware 0003, protocol 1, id 90fb7345"


def info(up, bad, dropped=0, down=0):
    return ["heard 5 ms ago, %d keys down" % down,
            "up %d s, %d bad frames, %d frames dropped from a full queue" % (up, bad, dropped)]


class ModelTest(unittest.TestCase):
    def setUp(self):
        self.m = monitor.Model()

    def tile(self, n):
        return next(t for t in self.m.state()["tiles"] if t["n"] == n)

    def test_who_is_there(self):
        m = self.m
        self.assertEqual(m.take_tiles(TILES), [0, 1, 2])
        m.take_grid(GRID)
        s = m.state()
        self.assertEqual([(t["n"], t["id"], t["placed"], t["u"], t["v"], t["fw"])
                          for t in s["tiles"]],
                         [(0, "f804fd21", True, 0, 0, "0003"), (1, "9e8d454f", True, 0, 1, "0003"),
                          (2, "08090757", False, 0, 0, "")])
        self.assertEqual(s["tiles"][1]["said"], "parent S hops 1 fw 0003 S at 1 Mbaud")
        self.assertEqual((s["hub_tile"], s["width"], s["height"]), (0, 1, 2))
        self.assertEqual(s["problems"], ["tile 1 port E and tile 5 port W do not agree"])
        self.assertEqual(s["slow"],
                         ["tile 1 port S to tile 0 port N, 1 Mbaud: 3 tries at more failed"])
        # the same again is nobody new
        self.assertEqual(m.take_tiles(TILES), [])

    def test_a_tile_and_its_cables(self):
        m = self.m
        m.take_tiles(TILES)
        self.assertFalse(m.take_info(0, INFO_0))
        t = self.tile(0)
        self.assertEqual({p: (v["rate"], v["nobody"], v["hub"]) for p, v in t["ports"].items()},
                         {"W": (4, False, True), "N": (1, False, False),
                          "E": (0, True, False), "S": (0, True, False)})
        self.assertEqual(t["ports"]["N"]["text"], "tile 1 port S, 1 Mbaud: 3 tries at more failed")
        self.assertEqual((t["up"], t["heard"], t["down"], t["calibrated"]), (40, 63, 0, False))
        self.assertEqual(t["way"], "to the hub: port W, 0 tiles between")
        self.assertEqual(t["bad"], {"n": 2, "new": 0})
        # what `info` said outlasts the next `tiles`
        m.take_tiles(TILES)
        self.assertEqual(self.tile(0)["ports"]["W"]["rate"], 4)
        # a tile that is not there
        self.assertFalse(m.take_info(7, INFO_0))

    def test_a_tile_with_no_info_yet(self):
        m = self.m
        m.take_tiles(TILES)
        m.take_info(2, ["tile 2 id 08090757 unplaced", "heard 3 ms ago, 0 keys down", "no info yet"])
        t = self.tile(2)
        self.assertNotIn("ports", t)
        self.assertNotIn("bad", t)
        self.assertEqual(t["heard"], 3)

    def test_counters(self):
        m = self.m
        m.take_tiles(TILES)
        m.take_info(0, info(10, 2))
        m.take_info(0, info(11, 2))
        self.assertEqual(self.tile(0)["bad"], {"n": 2, "new": 0})
        m.take_info(0, info(12, 7, 1))
        self.assertEqual(self.tile(0)["bad"], {"n": 7, "new": 5})
        self.assertEqual(self.tile(0)["dropped"], {"n": 1, "new": 1})
        # the tile starts again: it counts from nothing, and all of that is new
        self.assertTrue(m.take_info(0, info(1, 3)))
        self.assertEqual(self.tile(0)["bad"], {"n": 3, "new": 3})
        self.assertFalse(m.take_info(0, info(2, 4)))
        self.assertEqual(self.tile(0)["bad"], {"n": 4, "new": 4})
        # another tile's are its own
        m.take_info(1, info(50, 9))
        self.assertEqual(self.tile(1)["bad"], {"n": 9, "new": 0})

    def test_a_tile_that_started_again_has_no_keys_down(self):
        m = self.m
        m.take_tiles(TILES)
        m.take_info(0, info(10, 0, down=1))
        m.stream("depth 0 7 200")
        m.stream("ev 0 7 on 5039 70 104")
        m.stream("depth 1 7 200")
        self.assertTrue(m.take_info(0, info(1, 0)))
        self.assertEqual((m.state()["depth"], m.state()["on"]), ([[1, 7, 200]], []))

    def test_eighteen_hours(self):
        """A tile's seconds are 16 bits and begin again: that is no new start."""
        m = self.m
        m.take_tiles(TILES)
        with mock.patch.object(flash_tile, "now", lambda: 500.0):
            m.take_info(0, info(65530, 7))
            m.take_info(0, info(65530, 9))
        with mock.patch.object(flash_tile, "now", lambda: 508.0):
            self.assertFalse(m.take_info(0, info(2, 9)))
            self.assertEqual(self.tile(0)["bad"], {"n": 9, "new": 2})
        with mock.patch.object(flash_tile, "now", lambda: 509.0):
            self.assertTrue(m.take_info(0, info(0, 1)))
            self.assertEqual(self.tile(0)["bad"], {"n": 1, "new": 1})

    def test_the_hubs_counters(self):
        m = self.m
        m.take_stats(STATS)
        s = m.state()["stats"]
        self.assertEqual(s["lines"], STATS)
        self.assertEqual((s["bad"], s["dropped"], s["rate"]),
                         ({"n": 3, "new": 0}, {"n": 0, "new": 0}, 4))
        self.assertEqual(s["text_lost"], {"n": 12, "new": 0})
        m.take_stats(STATS[:3] + ["usb: 1 midi messages and 40 characters dropped",
                                  "cable: 5 bad frames, 2 dropped from a full queue, 1 Mbaud"])
        s = m.state()["stats"]
        self.assertEqual((s["bad"]["new"], s["dropped"]["new"], s["rate"]), (2, 2, 1))
        self.assertEqual((s["midi_lost"]["new"], s["text_lost"]["new"]), (1, 28))
        # a hub that began again
        m.online("piano hub, firmware 0003, protocol 1, id 90fb7345")
        m.take_stats(STATS)
        self.assertEqual(m.state()["stats"]["bad"], {"n": 3, "new": 0})

    def test_settings(self):
        m = self.m
        before = m.state()["serial"]
        m.take_settings(["base = 48", "stepa = 4", "tune = -40", "what is this"], "harmonic 4 7")
        s = m.state()
        self.assertEqual(s["settings"], {"base": 48, "stepa": 4, "tune": -40})
        self.assertEqual(s["layout"], "harmonic 4 7")
        self.assertGreater(s["serial"], before)
        m.take_settings(["base = 48", "stepa = 4", "tune = -40"], "harmonic 4 7")
        self.assertEqual(m.state()["serial"], s["serial"])

    def test_keys_move(self):
        m = self.m
        self.assertIsNone(m.changes())
        m.stream("depth 2 7 29")
        m.stream("depth 2 7 93 8 4")
        m.stream("depth 0 39 255")
        self.assertEqual(m.state()["depth"], [[0, 39, 255], [2, 7, 93], [2, 8, 4]])
        # what moved, once, and each key as it is now
        self.assertEqual(m.changes(), {"kind": "keys", "events": [],
                                       "depth": [[0, 39, 255], [2, 7, 93], [2, 8, 4]]})
        self.assertIsNone(m.changes())
        m.stream("depth 2 7 0 8 9")
        self.assertEqual(m.state()["depth"], [[0, 39, 255], [2, 8, 9]])
        self.assertEqual(m.changes()["depth"], [[2, 7, 0], [2, 8, 9]])

    def test_notes(self):
        m = self.m
        m.stream("ev 2 7 on 5039 70 104 at 0,1")
        m.stream("ev 0 3 on 5043 69 104 2 8192 at 12,0")
        s = m.state()
        self.assertEqual(s["on"], [
            {"tile": 0, "key": 3, "on": True, "speed": 5043, "note": 69, "vel": 104,
             "at": [12, 0], "chan": 2, "bend": 8192, "seq": 2},
            {"tile": 2, "key": 7, "on": True, "speed": 5039, "note": 70, "vel": 104, "at": [0, 1],
             "seq": 1}])
        self.assertEqual([e["seq"] for e in s["log"]], [1, 2])
        self.assertEqual([e["seq"] for e in m.changes()["events"]], [1, 2])
        m.stream("ev 2 7 off 5027 70")
        m.stream("ev 0 3 off 900 -1")               # its channel went to another key
        s = m.state()
        self.assertEqual(s["on"], [])
        self.assertEqual(s["log"][-1], {"tile": 0, "key": 3, "on": False, "speed": 900, "note": -1,
                                        "seq": 4})
        self.assertEqual(len(m.changes()["events"]), 2)
        # a key of a tile that has no place: no note, and no place in its line
        m.stream("ev 1 0 on 77 -1 30")
        m.stream("ev 1 1 on 77 60 30 3 8000")
        self.assertEqual(m.state()["on"], [
            {"tile": 1, "key": 0, "on": True, "speed": 77, "note": -1, "vel": 30, "seq": 5},
            {"tile": 1, "key": 1, "on": True, "speed": 77, "note": 60, "vel": 30, "chan": 3,
             "bend": 8000, "seq": 6}])
        # and one whose note MIDI has no number for, on a tile that has one
        m.stream("ev 1 0 on 77 -1 30 at -3,+4")
        self.assertEqual(m.state()["on"][0]["at"], [-3, 4])

    def test_other_lines(self):
        m = self.m
        m.stream("log 1 calibration: 40 of 40 keys")
        m.stream("power: the tiles' power went off")
        self.assertEqual(m.state()["log"], [
            {"tile": 1, "log": "calibration: 40 of 40 keys", "seq": 1},
            {"log": "power: the tiles' power went off", "seq": 2}])
        m.changes()
        # what is no line of a stream, or half of one, changes nothing
        for text in ("", "depth", "depth x 1 2", "depth 1 40 9", "depth 1 7", "ev 1", "ev 1 2 up 3 4",
                     "ev 1 44 on 5 60 100", "ev 1 2 on 5 60", "adc 1 0 8 100 200", "log", "ok",
                     "tile 0: posmode = 2", "ev 1 2 on 5 60 100 at 3", "ev 1 2 on 5 60 100 at 3,",
                     "ev 1 2 on 5 60 100 at 3,4,5", "ev 1 2 on 5 60 100 at x,4",
                     "ev 1 2 on 5 60 100 at 3,4 2 8192", "ev 1 2 on 5 60 100 2 at",
                     "ev 1 2 on 5 60 at 3,4"):
            m.stream(text)
        self.assertIsNone(m.changes())
        self.assertEqual(m.state()["depth"], [])
        self.assertEqual(len(m.state()["log"]), 2)

    def test_the_log_is_short(self):
        m = self.m
        for i in range(monitor.LOG_KEPT + 5):
            m.stream("ev 0 1 on 100 60 100")
        log = m.state()["log"]
        self.assertEqual(len(log), monitor.LOG_KEPT)
        self.assertEqual(log[-1]["seq"], monitor.LOG_KEPT + 5)

    def test_a_note_whose_end_was_lost(self):
        m = self.m
        m.take_tiles(TILES)
        m.stream("ev 0 3 on 5043 69 104")
        m.stream("ev 1 4 on 5043 70 104")
        m.take_info(0, info(10, 0, down=1))
        self.assertEqual(len(m.state()["on"]), 2)
        m.take_info(0, info(11, 0, down=0))             # the hub knows of none
        self.assertEqual([e["tile"] for e in m.state()["on"]], [1])

    def test_tiles_come_and_go(self):
        m = self.m
        m.take_tiles(TILES)
        m.take_info(1, INFO_0)
        m.stream("depth 1 7 93")
        m.stream("ev 1 7 on 5039 70 104")
        m.stream("depth 0 2 50")
        # tile 1 is another tile now, and tile 2 has gone
        self.assertEqual(m.take_tiles([TILES[0], "1 0badf00d at 3,0 parent W hops 1 fw 0003"]), [1])
        m.take_info(1, info(1, 0))  # its first snapshot says it has no keys down
        s = m.state()
        self.assertEqual([t["n"] for t in s["tiles"]], [0, 1])
        self.assertNotIn("ports", s["tiles"][1])
        self.assertEqual((s["depth"], s["on"]), ([[0, 2, 50]], []))
        self.assertEqual(m.ident(1), "0badf00d")
        self.assertIsNone(m.ident(2))
        self.assertEqual(m.numbers(), [0, 1])

    def test_the_hub_goes_and_comes(self):
        m = self.m
        self.assertFalse(m.state()["connected"])
        m.online("piano hub, firmware 0003, protocol 1, id 90fb7345")
        m.take_tiles(TILES)
        m.stream("depth 0 2 50")
        m.stream("ev 0 2 on 5039 70 104")
        m.offline("the hub's serial port has gone")
        s = m.state()
        self.assertEqual((s["connected"], s["why"]), (False, "the hub's serial port has gone"))
        self.assertEqual((s["depth"], s["on"]), ([], []))
        self.assertEqual(len(s["tiles"]), 3)            # as they were last seen
        m.online("piano hub, firmware 0003, protocol 1, id 90fb7345")
        self.assertEqual((m.state()["connected"], m.state()["why"]), (True, ""))


class FeedTest(unittest.TestCase):
    def test_first_the_state_then_what_comes(self):
        m = monitor.Model()
        feed = monitor.Feed(m)
        feed.publish({"kind": "keys", "n": 0})          # nobody listens yet
        one = feed.join()
        feed.publish({"kind": "keys", "n": 1})
        two = feed.join()
        feed.publish({"kind": "keys", "n": 2})
        self.assertEqual(one.queue.get_nowait()["kind"], "state")
        self.assertEqual([one.queue.get_nowait()["n"] for _ in range(2)], [1, 2])
        self.assertEqual(two.queue.get_nowait()["kind"], "state")
        self.assertEqual(two.queue.get_nowait()["n"], 2)
        feed.leave(one)
        feed.publish({"kind": "keys", "n": 3})
        self.assertTrue(one.queue.empty())
        self.assertEqual(two.queue.get_nowait()["n"], 3)

    def test_a_page_that_does_not_read(self):
        feed = monitor.Feed(monitor.Model())
        slow, quick = feed.join(), feed.join()
        for i in range(monitor.FEED_QUEUE + 3):
            feed.publish({"kind": "keys", "n": i})
            quick.queue.get_nowait()
            if not i:
                quick.queue.get_nowait()                # the state it began with
        self.assertTrue(slow.dead)
        self.assertFalse(quick.dead)
        self.assertEqual(feed.listeners, [quick])

    def test_the_end(self):
        feed = monitor.Feed(monitor.Model())
        one = feed.join()
        one.queue.get_nowait()
        feed.close()
        self.assertTrue(one.dead)
        self.assertIsNone(one.queue.get_nowait())
        self.assertTrue(feed.join().dead)               # too late


class Events:
    """A page's connection to /events."""

    def __init__(self, port):
        self.conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        self.conn.request("GET", "/events")
        self.answer = self.conn.getresponse()

    def next(self, seconds=20.0):
        """The next message; None at the end. It is waited for so long: the
        blank lines that say "still here" come for ever."""
        end = time.monotonic() + seconds
        while True:
            if time.monotonic() > end:
                raise AssertionError("the page was sent no message in %g s" % seconds)
            line = self.answer.fp.readline()
            if not line:
                return None
            if line.startswith(b"data: "):
                return json.loads(line[6:])

    def close(self):
        self.answer.close()             # the connection is the answer's by now
        self.conn.close()


class PageTest(unittest.TestCase):
    def setUp(self):
        self.model = monitor.Model()
        self.feed = monitor.Feed(self.model)
        self.server = monitor.serve(self.feed, 0)
        self.port = self.server.server_address[1]
        self.addCleanup(self.server.server_close)
        self.addCleanup(self.server.shutdown)
        self.addCleanup(self.feed.close)

    def get(self, path, host=None):
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        self.addCleanup(conn.close)
        conn.request("GET", path, headers={"Host": host} if host else {})
        answer = conn.getresponse()
        return answer.status, answer.getheader("Content-Type"), answer.read()

    def test_the_page(self):
        status, kind, body = self.get("/")
        self.assertEqual((status, kind), (200, "text/html; charset=utf-8"))
        with open(monitor.PAGE, "rb") as f:
            self.assertEqual(body, f.read())
        self.assertIn(b'new EventSource("events")', body)
        # the page is whole by itself: it asks nobody else for anything
        for elsewhere in (b"http://", b"https://", b"//cdn", b"@import"):
            self.assertNotIn(elsewhere, body.replace(b"http://www.w3.org/2000/svg", b""))

    def test_the_state(self):
        self.model.take_tiles(TILES)
        status, kind, body = self.get("/state?now")
        self.assertEqual((status, kind), (200, "application/json"))
        state = json.loads(body)
        self.assertEqual(state["kind"], "state")
        self.assertEqual(len(state["tiles"]), 3)

    def test_nothing_else(self):
        self.assertEqual(self.get("/monitor.py")[0], 404)
        self.assertEqual(self.get("/../flash_tile.py")[0], 404)
        conn = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        self.addCleanup(conn.close)
        conn.request("POST", "/", body=b"tset all posmode 0")
        self.assertEqual(conn.getresponse().status, 501)

    def test_only_for_this_computer(self):
        self.assertEqual(self.server.server_address[0], "127.0.0.1")
        # a page from elsewhere that has pointed its own name here
        self.assertEqual(self.get("/state", host="evil.example:%d" % self.port)[0], 403)
        self.assertEqual(self.get("/events", host="evil.example")[0], 403)
        self.assertEqual(self.get("/state", host="localhost:%d" % self.port)[0], 200)

    def test_events(self):
        self.model.take_tiles(TILES)
        page = Events(self.port)
        self.addCleanup(page.close)
        self.assertEqual(page.answer.status, 200)
        self.assertEqual(page.answer.getheader("Content-Type"), "text/event-stream")
        first = page.next()
        self.assertEqual(first["kind"], "state")
        self.assertEqual(len(first["tiles"]), 3)
        self.model.stream("depth 0 7 200")
        self.feed.publish(self.model.changes())
        self.assertEqual(page.next(), {"kind": "keys", "depth": [[0, 7, 200]], "events": []})
        self.feed.close()
        self.assertIsNone(page.next())

    def test_the_port_is_taken(self):
        with self.assertRaises(flash_tile.Failure) as e:
            monitor.serve(self.feed, self.port)
        self.assertIn("--http-port", str(e.exception))


def page(steps):
    """What happens to the page, step by step (tests/monitor_page.js says
    which steps there are); the answer to each."""
    done = subprocess.run([NODE, PAGE_JS, monitor.PAGE], input=json.dumps(steps),
                          capture_output=True, universal_newlines=True, timeout=120)
    if done.returncode:
        raise AssertionError("the page's script failed:\n" + done.stderr)
    return json.loads(done.stdout)


def said(state):
    return {"message": state}


LOOK = {"look": True}


@unittest.skipUnless(NODE, "node is not installed")
class ScriptTest(unittest.TestCase):
    """The page's own script, given what its server would give it."""

    def model(self, **settings):
        m = monitor.Model()
        m.online(VERSION)
        m.posmode = "2"
        lines = dict(line.split(" = ") for line in GET)
        lines.update({name: str(value) for name, value in settings.items()})
        m.take_settings(["%s = %s" % pair for pair in lines.items()],
                        "harmonic %s %s" % (lines["stepa"], lines["stepb"]))
        m.take_tiles(TILES)
        m.take_grid(GRID)
        m.take_info(0, INFO_0)
        m.take_stats(STATS)
        m.take_power(["state: on", "tiles: 5.02 V, 0.31 A"])
        return m

    def test_a_keyboard(self):
        m = self.model()
        m.stream("depth 0 7 128")
        m.stream("ev 0 7 on 5039 66 104")
        m.stream("depth 1 0 255")
        (look,) = page([said(m.state()), LOOK])[1:]
        self.assertEqual(look["asks"], "events")
        self.assertEqual(look["link"], ["up", VERSION])
        self.assertEqual(look["tuning"], "layout harmonic 4 7 · 12 steps to 1200 cents · "
                         "MIDI channel 1 · posmode 2")
        self.assertIn("sharps", look["legend"])
        self.assertEqual((look["empty"], look["drawn"]), (False, True))
        # the keys: 40 a tile, each with its note's name; a tile without a place has none
        keys = look["keys"]
        self.assertEqual(len(keys), 120)
        self.assertEqual([keys["0,%d" % k]["label"] for k in (0, 1, 2, 5, 6, 10, 39)],
                         ["C3", "G3", "D4", "E3", "B3", "C♯3", "B5"])
        self.assertEqual(keys["0,10"]["is"], "key sharp")
        self.assertEqual(keys["0,0"]["is"], "key")
        self.assertEqual(keys["1,0"]["label"], "B5")            # one tile up: five rows of 7
        self.assertEqual({keys["2,%d" % k]["label"] for k in range(40)}, {""})
        # how far down they are, and whose note sounds
        self.assertEqual(keys["0,7"], {"is": "key sharp on", "label": "F♯4", "down": 128 / 255})
        self.assertEqual(keys["1,0"]["down"], 1)
        self.assertEqual([k for k in keys if keys[k]["down"]], ["0,7", "1,0"])
        self.assertEqual([k for k in keys if " on" in keys[k]["is"]], ["0,7"])
        # the tiles, their numbers, their ports and where the hub is
        self.assertEqual(look["tiles"], [[0, "tile"], [1, "tile"], [2, "tile loose"]])
        self.assertEqual(look["names"], ["0", "1", "2"])
        self.assertEqual(look["ports"][:4], ["port good", "port", "port slow", "port"])    # W E N S
        self.assertEqual(set(look["ports"][4:]), {"port"})
        self.assertEqual(look["hubs"], 1)
        left, top, width, height = look["box"]
        self.assertLess(left, -20 - 24)                         # room for the hub's mark, west
        self.assertGreater(width, 7 * 30 + 40)
        self.assertGreater(height, 3 * 5 * 34)                  # two tiles high, and the loose one
        # the table
        table = look["table"]
        self.assertEqual([c[0] for c in table[0]["cells"]],
                         ["", "id", "at", "W", "N", "E", "S", "bad frames", "dropped"])
        self.assertEqual(table[1]["cells"], [["hub", ""], ["90fb7345", ""], ["tile 0", ""],
                                             ["4 Mbaud", "good"], ["3", "count"], ["0", "count"]])
        self.assertEqual(table[2]["cells"], [
            ["0", ""], ["f804fd21", ""], ["0,0", ""], ["hub 4", "good"], ["1", "slow"],
            ["–", "none"], ["–", "none"], ["2", "count"], ["0", "count"]])
        self.assertEqual(table[2]["title"], "parent W hops 0 fw 0003 · to the hub: port W, 0 tiles "
                         "between · not calibrated · heard 63 ms ago")
        self.assertEqual(table[4]["cells"], [
            ["2", ""], ["08090757", ""], ["no place", ""]] + [["?", "none"]] * 4
            + [["?", "count none"]] * 2)
        self.assertEqual(look["troubles"], [
            ["tile 1 port E and tile 5 port W do not agree", "trouble bad"],
            ["slow: tile 1 port S to tile 0 port N, 1 Mbaud: 3 tries at more failed", "trouble"]])
        self.assertEqual(look["log"], [["tile 0 key 7 on · note 66 F♯4 · velocity 104 · speed 5039",
                                        ""]])
        self.assertEqual(look["stats"], "\n".join(STATS))
        self.assertEqual(look["power"], "state: on\ntiles: 5.02 V, 0.31 A")

    def test_keys_as_they_move(self):
        m = self.model()
        first = m.state()
        m.stream("depth 0 7 60")
        down = m.changes()
        m.stream("depth 0 7 255")
        m.stream("ev 0 7 on 5039 66 104")
        m.stream("log 1 calibration: 40 of 40 keys")
        on = m.changes()
        m.stream("depth 0 7 0")
        m.stream("ev 0 7 off 801 66")
        off = m.changes()
        looks = page([said(first), LOOK, said(down), LOOK, said(on), LOOK, said(on), said(off), LOOK,
                      said(m.state()), LOOK])
        before, a, b, c, d = [x for x in looks if x]
        self.assertEqual(before["log_text"], "no key yet")
        self.assertEqual(a["keys"]["0,7"], {"is": "key sharp", "label": "F♯4", "down": 60 / 255})
        self.assertEqual(a["log"], [])
        self.assertEqual(b["keys"]["0,7"], {"is": "key sharp on", "label": "F♯4", "down": 1})
        # the newest first, with the time it came; the same again is not said twice
        self.assertEqual(len(b["log"]), 2)
        self.assertRegex(b["log"][0][0], r"^\d\d:\d\d:\d\d\.\d{3}tile 1: calibration: 40 of 40 keys$")
        self.assertRegex(b["log"][1][0], r"^[\d:.]{12}tile 0 key 7 on · note 66 F♯4 · velocity 104 · "
                         r"speed 5039$")
        self.assertEqual(c["keys"]["0,7"], {"is": "key sharp", "label": "F♯4", "down": 0})
        self.assertEqual(len(c["log"]), 3)
        self.assertRegex(c["log"][0][0], r"tile 0 key 7 off · note 66 F♯4 · speed 801$")
        self.assertEqual(c["log"][0][1], "off")
        # the whole state after it: nothing new in it
        self.assertEqual(d["log"], c["log"])
        self.assertEqual(d["keys"], c["keys"])

    def test_a_page_opened_late(self):
        """It has the log from the state, and what moves after it once."""
        m = self.model()
        m.stream("ev 0 7 on 5039 66 104")
        m.stream("ev 0 7 off 801 66")
        m.changes()
        state = m.state()
        m.stream("ev 0 8 on 4000 73 90")
        look = page([said(state), said(m.changes()), LOOK])[-1]
        self.assertEqual([text.split(" · ")[0][-15:] for text, kind in look["log"]],
                         ["tile 0 key 8 on", "ile 0 key 7 off", "tile 0 key 7 on"])
        self.assertEqual([k for k in look["keys"] if " on" in look["keys"][k]["is"]], ["0,8"])

    def test_counts_that_rise(self):
        m = self.model()
        one = m.state()
        m.take_info(0, [INFO_0[-1].replace("2 bad", "7 bad")])
        m.take_stats(STATS[:4] + ["cable: 3 bad frames, 1 dropped from a full queue, 4 Mbaud"])
        two = m.state()
        a, b, c = [x for x in page([said(one), LOOK, said(two), LOOK, said(two), LOOK]) if x]
        self.assertEqual(a["table"][2]["cells"][7:], [["2", "count"], ["0", "count"]])
        self.assertEqual(b["table"][2]["cells"][7:], [["7 (+5)", "count new up"], ["0", "count"]])
        self.assertEqual(b["table"][1]["cells"][4:], [["3", "count"], ["1 (+1)", "count new up"]])
        # it went up once: the next look marks what is new, and no longer that it rose
        self.assertEqual(c["table"][2]["cells"][7:], [["7 (+5)", "count new"], ["0", "count"]])
        # the monitor begins again: what it finds is where it counts from
        again = monitor.Model()
        again.online(VERSION)
        again.take_tiles(TILES)
        again.take_info(0, [INFO_0[-1].replace("2 bad", "9 bad")])
        look = page([said(two), said(again.state()), LOOK])[-1]
        self.assertEqual(look["table"][2]["cells"][7:], [["9", "count"], ["0", "count"]])

    def test_lines_that_did_not_fit(self):
        m = self.model()
        m.take_stats(STATS[:3] + ["usb: 0 midi messages and 40 characters dropped", STATS[4]])
        look = page([said(m.state()), LOOK])[-1]
        self.assertEqual(look["troubles"][-1], [
            "28 characters of the console's lines did not fit: keys may show a depth that is out "
            "of date", "trouble"])

    def test_another_tuning(self):
        m = self.model(divisions=31, stepa=10, stepb=18, mpe=15, tune=-20)
        m.stream("ev 0 6 on 5039 59 104 2 8300")
        m.stream("ev 0 7 off 801 -1")
        m.stream("ev 0 8 on 801 -1 90")
        look = page([said(m.state()), {"over": [0, 6]}, LOOK])[-1]
        self.assertEqual(look["tuning"], "layout harmonic 10 18 · 31 steps to 1200 cents · MPE, 15 "
                         "channels, bend range 48 · posmode 2")
        self.assertIn("step 0 of the 31", look["legend"])
        keys = look["keys"]
        # the steps of the 31: a column is 10, a row 18. Tile 1's key 36, in column 7 and
        # eight rows up less the three that the columns climb, is 70 + 54: four times 31
        self.assertEqual([keys[k]["label"] for k in ("0,0", "0,5", "0,6", "0,1", "0,31", "1,36")],
                         ["0", "10", "28", "18", "24", "0"])
        self.assertEqual([keys[k]["is"] for k in ("0,0", "0,5", "1,36")],
                         ["key tonic", "key", "key tonic"])
        # 28 steps of 1200 / 31 cents above note 48 less 20 cents: 5863.9, note 59 less 36
        self.assertEqual(look["under"], "tile 0 key 6 (column 1, row 1) · note 59 −36 cents, step 28 "
                         "· depth 0 of 255 · sounds, velocity 104, channel 2")
        self.assertEqual([text for text, kind in look["log"]], [
            "tile 0 key 8 on · no note · velocity 90 · speed 801",
            "tile 0 key 7 off · its channel went to another key · speed 801",
            "tile 0 key 6 on · note 59 · velocity 104 · channel 2, bend +63 cents · speed 5039"])

    def test_keys_past_the_ends_of_midi(self):
        m = self.model(base=120)
        look = page([said(m.state()), {"over": [0, 2]}, LOOK])[-1]
        self.assertEqual([look["keys"]["0,%d" % k] for k in (0, 1, 2)], [
            {"is": "key", "label": "C9", "down": 0}, {"is": "key", "label": "G9", "down": 0},
            {"is": "key silent", "label": "·", "down": 0}])
        self.assertEqual(look["under"], "tile 0 key 2 (column 0, row 2) · no note (outside MIDI's "
                         "0 to 127) · depth 0 of 255")

    def test_under_the_pointer(self):
        m = self.model()
        m.stream("depth 0 7 128")
        looks = page([said(m.state()), {"over": [1, 0]}, LOOK, {"row": 0}, LOOK, {"leave": "tiles"},
                      {"leave": "board"}, LOOK, {"over": [2, 3]}, LOOK])
        a, b, c, d = [x for x in looks if x]
        self.assertEqual(a["under"], "tile 1 key 0 (column 0, row 0) · note 83 B5 · depth 0 of 255")
        # the tile of the drawing and its row of the table show which is which
        self.assertEqual(a["tiles"], [[0, "tile"], [1, "tile lit"], [2, "tile loose"]])
        self.assertEqual([row["is"] for row in a["table"]], ["", "", "", "lit", ""])
        self.assertEqual(b["tiles"], [[0, "tile lit"], [1, "tile"], [2, "tile loose"]])
        self.assertEqual([row["is"] for row in b["table"]], ["", "", "lit", "", ""])
        self.assertEqual(c["under"], "")
        self.assertEqual(c["tiles"], [[0, "tile"], [1, "tile"], [2, "tile loose"]])
        self.assertEqual(d["under"], "tile 2 key 3 (column 0, row 3) · depth 0 of 255")

    def test_no_hub(self):
        m = monitor.Model()
        a, b, c = [x for x in page([said(m.state()), LOOK, said(self.model().state()),
                                    {"error": True}, LOOK, said(m.state()), LOOK]) if x]
        for look in (a, c):
            self.assertEqual(look["link"], ["", "looking for the hub"])
            self.assertEqual((look["tuning"], look["empty"], look["drawn"]), ("", True, False))
            self.assertEqual(look["keys"], {})
            self.assertEqual(len(look["table"]), 2)
        self.assertEqual(b["link"], ["", "the monitor program does not answer (is tools/monitor.py "
                                     "running?)"])
        self.assertEqual(len(b["keys"]), 120)                   # what it last knew stays


def never():
    return False


@unittest.skipUnless(os.path.exists(HUBSIM), "build/host/hubsim is not built")
class KeyboardTest(unittest.TestCase):
    """The monitor and a simulated keyboard. Time is the world's: it passes
    while the monitor waits for the port, and not otherwise."""

    def start(self, tiles=3, cables=CORNER, warm_up=3000, dark=(), fed=True):
        w = self.world = rig.World(tiles, cables, fed)
        self.addCleanup(w.close)
        for name, what in (("now", w.now), ("sleep", w.sleep)):
            patch = mock.patch.object(flash_tile, name, what)
            patch.start()
            self.addCleanup(patch.stop)
        for tile in dark:
            w.pipe("p 0 %d" % tile)
        w.run(warm_up)
        return w

    def session(self, **more):
        self.model = monitor.Model()
        self.feed = monitor.Feed(self.model)
        self.page = self.feed.join()
        self.port = rig.FakePort(self.world)
        self.addCleanup(self.port.close)
        return monitor.Session(self.port, self.model, self.feed,
                               flash_tile.Out(io.StringIO(), False), **more)

    def number(self, tile):
        """The hub's number for the tile that is the simulator's so-manieth."""
        ident = self.world.ids[tile]
        return next(t["n"] for t in self.model.state()["tiles"] if t["id"] == ident)

    def sent(self):
        """What the page has been sent since the last look."""
        got = []
        while not self.page.queue.empty():
            got.append(self.page.queue.get_nowait())
        return got

    def typed(self, start):
        return [t for t in self.world.typed_lines if t.startswith(start)]

    def posmodes(self):
        """Every tile's posmode by its ID, asked at a console nobody else is at."""
        w = self.world
        order = w.tiles()
        said = re.findall(r"^tile (\d+): posmode = (\d+)", w.console("tget all posmode", 600), re.M)
        return {order[int(n)]: int(value) for n, value in said}

    def test_what_is_there(self):
        w = self.start()
        s = self.session()
        version = s.begin()
        self.assertRegex(version, "^piano hub, firmware [0-9a-f]{4}, protocol 1, id [0-9a-f]{8}$")
        state = self.model.state()
        self.assertEqual((state["connected"], state["version"]), (True, version))
        self.assertEqual(state["settings"]["base"], 48)
        self.assertEqual((state["settings"]["stepa"], state["settings"]["stepb"]), (4, 7))
        self.assertEqual(state["layout"], "harmonic 4 7")
        self.assertEqual(sorted(t["id"] for t in state["tiles"]), sorted(w.ids))
        where = {t["id"]: (t["placed"], t["u"], t["v"]) for t in state["tiles"]}
        self.assertEqual(where, {w.ids[0]: (True, 0, 0), w.ids[1]: (True, 1, 0),
                                 w.ids[2]: (True, 0, 1)})
        self.assertEqual((state["hub_tile"], state["width"], state["height"]),
                         (self.number(0), 2, 2))
        self.assertEqual((state["problems"], state["slow"]), ([], []))
        ports = {t["id"]: t["ports"] for t in state["tiles"]}
        first = ports[w.ids[0]]
        self.assertEqual((first["W"]["hub"], first["W"]["rate"]), (True, 4))
        self.assertEqual(first["E"]["text"], "tile %d port W, 4 Mbaud" % self.number(1))
        self.assertEqual(first["N"]["text"], "tile %d port S, 4 Mbaud" % self.number(2))
        self.assertTrue(first["S"]["nobody"])
        self.assertEqual([p for p in "WNES" if not ports[w.ids[2]][p]["nobody"]], ["S"])
        for t in state["tiles"]:
            self.assertEqual((t["bad"], t["dropped"]), ({"n": 0, "new": 0}, {"n": 0, "new": 0}))
            self.assertGreaterEqual(t["up"], 2)
        self.assertEqual(state["stats"]["rate"], 4)
        self.assertEqual(len(state["stats"]["lines"]), 5)
        self.assertEqual(len(state["power"]), 7)
        # the page that was open has all of it, once
        sent = self.sent()
        self.assertEqual([m["kind"] for m in sent], ["state", "state"])
        self.assertEqual(sent[-1], state)
        # and what a second later is asked again: the tiles are a second older
        s.listen(1.0, never)
        s.round()
        (sent,) = self.sent()
        self.assertEqual(sent, self.model.state())
        self.assertEqual([t["up"] - was["up"] for t, was in zip(sent["tiles"], state["tiles"])],
                         [1, 1, 1])
        s.end()

    def test_a_key_goes_down_and_up(self):
        w = self.start()
        s = self.session()
        s.begin()
        n = self.number(2)                      # the tile north of the hub's: at 0,1
        self.sent()
        w.pipe("i")
        w.pipe("v 2 7 65535 200")               # column 1, row 2
        s.listen(0.4, never)
        state = self.model.state()
        self.assertEqual(state["depth"], [[n, 7, 255]])
        (on,) = state["on"]
        self.assertEqual((on["tile"], on["key"], on["on"]), (n, 7, True))
        self.assertEqual(on["note"], 48 + 1 * 4 + (5 + 2) * 7)
        # the computer's MIDI is what it would be with nobody looking
        self.assertEqual(bytes.fromhex(w.pipe("i")), bytes([0x90, on["note"], on["vel"]]))
        # and the page saw the key go down as it went
        moved = self.sent()
        self.assertEqual({m["kind"] for m in moved}, {"keys"})
        depths = [d for m in moved for t, k, d in m["depth"] if (t, k) == (n, 7)]
        self.assertGreater(len(depths), 3)
        self.assertEqual(depths, sorted(depths))
        self.assertEqual(depths[-1], 255)
        self.assertEqual([e["seq"] for m in moved for e in m["events"]], [on["seq"]])
        self.assertEqual([[t, k] for m in moved for t, k, d in m["depth"] if (t, k) != (n, 7)], [])

        w.pipe("v 2 7 0 40")
        s.listen(0.2, never)
        state = self.model.state()
        self.assertEqual((state["depth"], state["on"]), ([], []))
        self.assertEqual(bytes.fromhex(w.pipe("i"))[:2], bytes([0x80, on["note"]]))
        moved = self.sent()
        self.assertEqual([d for m in moved for t, k, d in m["depth"]][-1], 0)
        self.assertEqual([(e["on"], e["note"]) for m in moved for e in m["events"]],
                         [(False, on["note"])])
        self.assertEqual([e["on"] for e in state["log"]], [True, False])
        s.end()

    def test_posmode_is_put_back(self):
        w = self.start()
        order = w.tiles()
        self.assertIn("ok", w.console("tset %d posmode 1" % order.index(w.ids[1]), 100))
        before = {w.ids[0]: 0, w.ids[1]: 1, w.ids[2]: 0}
        self.assertEqual(self.posmodes(), before)
        s = self.session()
        s.begin()
        self.assertEqual(s.was, before)
        self.assertEqual(self.model.state()["posmode"], "2")
        self.assertEqual(s.ask("tget all posmode"),
                         ["tile %d: posmode = 2" % n for n in range(3)])
        self.assertEqual(self.typed("depth o") + self.typed("events o"), ["depth on", "events on"])
        for i in range(3):
            s.listen(1.0, never)
            s.round()
        self.assertEqual(len(self.typed("tset")), 3, "asked for once")
        s.end()
        self.assertEqual(self.typed("depth o") + self.typed("events o"),
                         ["depth on", "depth off", "events on", "events off"])
        self.assertEqual(self.posmodes(), before)
        self.assertEqual(s.was, {})             # they have their own: nothing to remember
        self.assertNotIn("save", " ".join(w.typed_lines))
        # and the streams are off
        w.pipe("v 0 3 65535 30")
        w.run(100)
        self.assertEqual(bytes(w.to_pc), b"")

    def test_posmode_left_alone(self):
        w = self.start()
        s = self.session(keep_posmode=True)
        s.begin()
        self.assertIn("--keep-posmode", self.model.state()["posmode"])
        s.listen(1.0, never)
        s.round()
        w.pipe("v 0 3 65535 30")
        s.listen(0.2, never)
        # the tiles send no depths by themselves, and the note is there all the same
        self.assertEqual(self.model.state()["depth"], [])
        self.assertEqual([(e["key"], e["on"]) for e in self.model.state()["on"]], [(3, True)])
        s.end()
        self.assertEqual(self.typed("tset") + self.typed("tget"), [])
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"])

    def rounds(self, s, count):
        for i in range(count):
            s.listen(1.0, never)
            s.round()

    def press(self, s, tile, key):
        """The key goes down; what the model has of it then: its depth, its note."""
        self.world.pipe("v %d %d 65535 30" % (tile, key))
        s.listen(0.2, never)
        state = self.model.state()
        at = [self.number(tile), key]
        return ([d for t, k, d in state["depth"] if [t, k] == at],
                [e["note"] for e in state["on"] if [e["tile"], e["key"]] == at])

    def test_a_tile_comes_later(self):
        w = self.start(dark=(2,))
        s = self.session()
        s.begin()
        self.assertEqual(sorted(t["id"] for t in self.model.state()["tiles"]),
                         sorted(w.ids[:2]))
        self.assertEqual(len(self.typed("tset")), 2)
        w.pipe("p 1 2")
        self.rounds(s, 3)
        state = self.model.state()
        self.assertEqual(len(state["tiles"]), 3)
        t = state["tiles"][self.number(2)]
        self.assertEqual((t["placed"], t["u"], t["v"], t["ports"]["S"]["rate"]), (True, 0, 1, 4))
        self.assertEqual(self.typed("tset")[2:], ["tset %d posmode 2" % t["n"]])
        self.assertEqual(s.was, dict.fromkeys(w.ids, 0))
        self.assertEqual(self.press(s, 2, 7), ([255], [48 + 4 + 49]))
        s.end()
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))

    def test_a_tile_starts_again(self):
        w = self.start()
        s = self.session()
        s.begin()
        self.assertEqual(self.press(s, 1, 7), ([255], [48 + 9 * 4 + (2 - 4) * 7]))
        w.pipe("p 0 1")                         # with its key down
        w.run(30)
        w.pipe("p 1 1")
        w.pipe("v 1 7 0")
        self.rounds(s, 3)
        state = self.model.state()
        self.assertEqual((state["depth"], state["on"]), ([], []))
        n = self.number(1)
        self.assertEqual(self.typed("tset")[3:], ["tset %d posmode 2" % n])
        self.assertLess(state["tiles"][n]["up"], 5)
        self.assertEqual(self.press(s, 1, 8)[0], [255])
        s.end()

    def test_a_tile_goes(self):
        w = self.start()
        s = self.session()
        s.begin()
        self.assertEqual(self.press(s, 1, 7)[0], [255])
        w.pipe("p 0 1")
        self.rounds(s, 4)                       # one that does not answer is no trouble
        state = self.model.state()
        self.assertEqual(sorted(t["id"] for t in state["tiles"]), sorted([w.ids[0], w.ids[2]]))
        self.assertEqual((state["depth"], state["on"]), ([], []))
        self.assertTrue(state["tiles"][self.number(0)]["ports"]["E"]["nobody"])
        s.end()
        self.assertEqual(self.typed("tset")[-2:], ["tset 0 posmode 0", "tset 1 posmode 0"])

    @unittest.skipUnless(NODE, "node is not installed")
    def test_the_pages_notes_are_the_hubs(self):
        """Every key of three tiles in five tunings: what the page writes on
        a key is what the hub plays for it."""
        w = self.start()
        tunings = [
            [],
            ["set divisions 31", "layout harmonic", "set mpe 15", "set tune -20"],
            ["set divisions 24", "layout wicki", "set stepa 3", "set tune 0"],
            ["set divisions 13", "set period 1902", "layout janko"],
            ["set mpe 0", "set divisions 12", "set period 1200", "layout harmonic", "set base 100"],
        ]
        for typed in tunings:
            for line in typed:
                self.assertRegex(w.console(line, 50), r"(?m)^ok\r?$", line)
            s = self.session(keep_posmode=True)
            s.begin()
            state = self.model.state()
            played = {}
            for tile in range(3):
                n = self.number(tile)
                for key in range(monitor.KEYS):
                    w.pipe("v %d %d 65535 10" % (tile, key))
                    s.listen(0.04, never)
                    played[n, key] = self.model.state()["on"]
                    w.pipe("v %d %d 0 10" % (tile, key))
                    s.listen(0.04, never)
            s.end()
            self.port.close()
            keys = sorted(played)
            notes = page([said(state), {"notes": [list(at) for at in keys]}])[1]
            set_ = state["settings"]
            wrong = []
            for at, note in zip(keys, notes):
                on = played[at]
                if len(on) != 1 or (on[0]["tile"], on[0]["key"]) != at:
                    wrong.append((at, "the hub said", on))
                    continue
                on = on[0]
                if note["silent"]:
                    if on["note"] != -1:
                        wrong.append((at, "no note on the page", on))
                    continue
                if on["note"] != note["note"]:
                    wrong.append((at, note, on))
                if set_["mpe"]:
                    cents = on["note"] * 100 + (on["bend"] - 8192) / 8192 * set_["pitchbend"] * 100
                    if abs(cents - note["cents"]) > 0.5:
                        wrong.append((at, note, on, cents))
                elif "bend" in on or note["cents"] != note["note"] * 100 + set_["tune"]:
                    wrong.append((at, note, on))
            self.assertEqual(wrong[:5], [], "%s: %d keys of %d" % (set_, len(wrong), len(keys)))
            if typed[:1] == ["set divisions 24"]:
                # quarter tones: half of the keys are exactly between two notes, which is
                # where a page that rounds in another way than the hub does would show it
                self.assertGreater(len([n for n in notes if n["cents"] % 100 == 50]), 30)
        self.assertGreater(len([n for n in notes if n["silent"]]), 10)

    # -- the program as it is started: main()

    def page_state(self, out):
        """What the page's server says at this moment."""
        port = int(re.search(r"http://127\.0\.0\.1:(\d+)/", out.getvalue()).group(1))
        conn = http.client.HTTPConnection("127.0.0.1", port, timeout=10)
        try:
            conn.request("GET", "/state")
            return json.loads(conn.getresponse().read())
        finally:
            conn.close()

    def run_main(self, ms, *args, find_hub=None, looks=(), stop=None, port=rig.FakePort):
        """main() for so long; its exit code, what it printed, and the
        page's state so many milliseconds in, for each of `looks`."""
        w = self.world
        out = io.StringIO()
        end = w.ms + ms
        seen = {}
        for at in looks:
            w.after(at, lambda at=at: seen.__setitem__(at, self.page_state(out)))
        argv = ["--http-port", "0"] + list(args) + ([] if find_hub else ["--port", "fake"])
        code = monitor.main(argv, open_port=lambda name: port(w), find_hub=find_hub,
                            stream=out, stop=stop or (lambda: w.ms >= end))
        for port in w.ports:
            self.assertFalse(port.is_open, "the monitor left a port open")
        return code, out.getvalue().splitlines(), seen

    def one_at_posmode_1(self):
        w = self.world
        self.assertIn("ok", w.console("tset %d posmode 1" % w.tiles().index(w.ids[1]), 100))
        before = {w.ids[0]: 0, w.ids[1]: 1, w.ids[2]: 0}
        self.assertEqual(self.posmodes(), before)
        return before

    def test_the_program(self):
        w = self.start()
        before = self.one_at_posmode_1()
        w.after(1500, lambda: w.pipe("v 2 7 65535 30"))
        code, said, seen = self.run_main(4000, looks=(2000,))
        self.assertEqual(code, 0, said)
        self.assertRegex(said[0], r"^the page: http://127\.0\.0\.1:\d+/   \(Ctrl-C ends\)$")
        self.assertRegex(said[1], "^piano hub, firmware ")
        self.assertEqual(said[2:], ["stopped"])
        state = seen[2000]
        self.assertTrue(state["connected"])
        self.assertEqual(len(state["tiles"]), 3)
        self.assertEqual([d for t, k, d in state["depth"]], [255])
        self.assertEqual([e["note"] for e in state["on"]], [101])
        self.assertEqual(self.posmodes(), before)
        self.assertEqual(self.typed("depth o"), ["depth on", "depth off"])

    def test_the_hub_goes_and_comes(self):
        w = self.start(fed=False)               # the tiles have their own power, and stay
        before = self.one_at_posmode_1()
        w.after(2500, lambda: w.pipe("p 0 h"))
        w.after(5000, lambda: w.pipe("p 1 h"))
        code, said, seen = self.run_main(10000, looks=(2000, 4000, 9000))
        self.assertEqual(code, 0, said)
        self.assertEqual(len(said), 5, said)
        self.assertRegex(said[1], "^piano hub, firmware ")
        self.assertEqual(said[2], "lost the hub: the hub's serial port has gone (Input/output "
                         "error) (looking for it; Ctrl-C ends)")
        self.assertEqual(said[3:], [said[1], "stopped"])
        self.assertEqual([seen[at]["connected"] for at in (2000, 4000, 9000)], [True, False, True])
        self.assertEqual(seen[4000]["why"], "cannot open fake: No such file or directory")
        self.assertEqual(len(seen[4000]["tiles"]), 3)           # as they were last seen
        self.assertEqual(len(seen[9000]["tiles"]), 3)
        # the tiles were at 2 when the hub came back: what they had before is not forgotten
        self.assertEqual(self.posmodes(), before)

    def test_no_hub_at_first(self):
        w = self.start()
        there = w.ms + 2500

        def find_hub():
            if w.ms < there:
                raise flash_tile.Failure("no hub found: is it plugged in?")
            return "fake"

        code, said, seen = self.run_main(6000, find_hub=find_hub, looks=(1000, 5000))
        self.assertEqual(code, 0, said)
        self.assertEqual(said[1], "no hub yet: no hub found: is it plugged in? (looking for it; "
                         "Ctrl-C ends)")
        self.assertRegex(said[2], "^piano hub, firmware ")
        self.assertEqual(said[3:], ["stopped"])
        self.assertEqual((seen[1000]["connected"], seen[1000]["why"]),
                         (False, "no hub found: is it plugged in?"))
        self.assertTrue(seen[5000]["connected"])
        self.assertEqual(self.posmodes(), dict.fromkeys(w.ids, 0))

    def test_stopped_while_the_hub_is_away(self):
        w = self.start(fed=False)
        self.one_at_posmode_1()
        w.after(2500, lambda: w.pipe("p 0 h"))
        code, said, seen = self.run_main(5000)
        self.assertEqual(code, 0, said)
        self.assertEqual(len(said), 5, said)
        self.assertIn("lost the hub", said[2])
        self.assertEqual(said[3], "the hub was not there at the end, so it was not left as it was "
                         "found: `depth off` and `events off` are yours to type, and tiles %s "
                         "have `posmode 2` until their power goes or `tset` says otherwise"
                         % ", ".join(sorted(w.ids)))
        self.assertEqual(said[4], "stopped")

    def test_a_port_that_is_not_the_hub(self):
        w = self.start()

        class Other(rig.FakePort):          # it opens, and nothing there answers
            def write(self, data):
                self.check()

        start = len(w.typed_lines)
        code, said, seen = self.run_main(9000, port=Other, looks=(8000,))
        self.assertEqual(code, 0, said)
        self.assertEqual(len(said), 3, said)        # said once, and nothing about putting back
        self.assertRegex(said[1], r"^no hub yet: .* \(looking for it; Ctrl-C ends\)$")
        self.assertEqual(said[2], "stopped")
        self.assertFalse(seen[8000]["connected"])
        self.assertEqual(w.typed_lines[start:], [])
        self.assertGreater(len(w.ports), 1)         # it went on trying

    def test_stopped_at_once(self):
        w = self.start()
        end = w.ms + 2000

        def stop():
            if w.ms >= end:
                raise KeyboardInterrupt       # Ctrl-C a second time
            return False

        code, said, seen = self.run_main(0, stop=stop)
        self.assertEqual(code, 130, said)
        self.assertIn("stopped at once", said[-1])
        self.assertEqual(self.typed("depth o"), ["depth on"])

    def test_the_pages_port_is_taken(self):
        w = self.start()
        other = monitor.serve(monitor.Feed(monitor.Model()), 0)
        self.addCleanup(other.server_close)
        self.addCleanup(other.shutdown)
        out = io.StringIO()
        code = monitor.main(["--port", "fake", "--http-port", str(other.server_address[1])],
                            open_port=lambda name: rig.FakePort(w), stream=out)
        self.assertEqual(code, 1)
        self.assertRegex(out.getvalue(), r"^error: cannot serve the page on port \d+ \(.*\)\. "
                         r"--http-port names another one\.\n$")
        self.assertEqual(w.ports, [])


if __name__ == "__main__":
    unittest.main()
