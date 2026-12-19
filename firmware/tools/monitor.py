#!/usr/bin/env python3
"""Watch the keyboard on the computer's screen while it is played.

    python3 tools/monitor.py
    ... and open the address it prints (http://127.0.0.1:8137/) in a browser

The page draws every tile where the hub has placed it and every key as far
down as it is, marks the keys whose notes sound, and lists what a first
board is looked at for: each cable's rate, the cables that stay slow and
why, every tile's bad frames and full queues as they are counted, the hub's
own counters and its power. It is for bring-up and for looking at a
keyboard, not for playing through: MIDI goes its own way meanwhile.

What it does:

 1. Finds the hub's serial port as flash_tile.py does (--port names it).
 2. Asks the console what there is: `version`, `get`, `layout`, `tiles`,
    `grid`, `info <tile>`, `stats`, `power`. It asks again every second
    (the settings and the power every five), which is how new tiles, new
    counts and new rates get onto the page.
 3. Remembers every tile's `posmode` and sets it to 2, the whole travel of
    every key, then switches the `events` and `depth` streams on. It looks
    at `posmode` again with every round of questions: a tile that comes
    later, or starts again, sends its keys' travel a second after.
 4. Serves one page, to this computer only (127.0.0.1). The page changes
    nothing: it has no way to send the hub a command.
 5. On Ctrl-C: `depth off`, `events off`, and every tile's `posmode` as it
    was.

Nothing it sets is saved in flash, and a tile that restarts has its own
`posmode` again. Two things to know while it runs:

 - With `set aftertouch 1`, aftertouch is counted from where a key is up
   and not from where its note begins, as always with `posmode 2`
   (`set atfrom 153` moves that; README.md, "Console"). --keep-posmode
   leaves `posmode` alone, and the page then shows what the tiles send by
   themselves: nothing with `posmode 0`.
 - The console is one line of talk: a terminal program on the same port
   at the same time gets in its way, and so do update.py and flash_tile.py.
   Stop it first. If the hub goes away (unplugged, restarted, updated) it
   waits for it to come back.

Needs Python 3.8 and what flash_tile.py needs.
"""

import argparse
import collections
import http.server
import json
import os
import queue
import re
import signal
import sys
import threading
import time

import flash_tile
from flash_tile import Failure, HubError, NoAnswer

HERE = os.path.dirname(os.path.abspath(__file__))
PAGE = os.path.join(HERE, "monitor.html")

HTTP_PORT = 8137
STREAMS = ("ev ", "depth ", "log ", "adc ", "power: ")  # lines nobody asked for (core/hub.c)
KEYS = 40                       # core/proto.h: KEYS_N
POLL = 1.0                      # seconds between two rounds of questions
INFO_A_ROUND = 8                # tiles asked for their `info` in one round
SETTINGS_EVERY = 5              # rounds between two `get`
FLUSH = 0.03                    # seconds of key movement in one message to the page
LOG_KEPT = 60                   # key events and log lines the page starts with
BACK_POLL = 1.0                 # seconds between two looks for a hub that went away
FEED_QUEUE = 2000               # messages a page may be behind before it is cut off
KEEP_ALIVE = 2.0                # seconds of nothing before a page is sent a blank
ANSWER_WAIT = 3.0
UPTIME_TURNS = 65536        # a tile counts its seconds in 16 bits: 18 hours, then from 0


def now():
    return flash_tile.now()             # looked up each time: the test puts its clock there


def sleep(seconds):
    flash_tile.sleep(seconds)


# ------------------------------------------------------- what is known ---

class Model:
    """The keyboard as the console's lines describe it. Lines in, and out
    of it what the page gets: state(), the whole of it, and changes(), the
    keys that moved since the last call."""

    def __init__(self):
        self.lock = threading.Lock()
        self.run = "%x" % int(time.time() * 1000)       # tells a page that this is another run
        self.connected = False
        self.why = "looking for the hub"
        self.version = ""
        self.posmode = ""               # what was done about it, for the page
        self.settings = {}
        self.layout = ""
        self.tiles = {}                 # number: what `tiles` and `info` say of it
        self.hub_tile = None
        self.width = self.height = 0
        self.problems = []
        self.slow = []
        self.stats = {}
        self.power = []
        self.depth = {}                 # (tile, key): depth, for keys that are not up
        self.on = {}                    # (tile, key): the `ev ... on` that holds
        self.log = collections.deque(maxlen=LOG_KEPT)
        self.first = {}                 # what each counter was when first seen
        self.up_seen = {}               # tile id: when its uptime was last read
        self.serial = 0                 # goes up with every change of state()
        self.seq = 0                    # numbers the entries of the log
        self._moved = {}
        self._events = []

    # -- lines nobody asked for

    def stream(self, text):
        w = text.split()
        try:
            if w[0] == "depth":
                tile = int(w[1])
                pairs = [(int(k), int(d)) for k, d in zip(w[2::2], w[3::2])]
                with self.lock:
                    for key, d in pairs:
                        if not 0 <= key < KEYS:
                            continue
                        if d:
                            self.depth[tile, key] = d
                        else:
                            self.depth.pop((tile, key), None)
                        self._moved[tile, key] = d
            elif w[0] == "ev":
                e = {"tile": int(w[1]), "key": int(w[2]), "on": w[3] == "on",
                     "speed": int(w[4]), "note": int(w[5])}
                if w[3] not in ("on", "off") or not 0 <= e["key"] < KEYS:
                    return
                if e["on"]:
                    e["vel"] = int(w[6])
                    more = w[7:]
                    if len(more) >= 2 and more[-2] == "at":
                        # where its tile was as the key went down, if it had a place
                        u, v = more[-1].split(",")
                        e["at"] = [int(u), int(v)]
                        more = more[:-2]
                    if len(more) >= 2:  # a note in MPE: its channel and that channel's bend
                        e["chan"], e["bend"] = int(more[0]), int(more[1])
                with self.lock:
                    if e["on"]:
                        self.on[e["tile"], e["key"]] = e
                    else:
                        self.on.pop((e["tile"], e["key"]), None)
                    self._logged(e)
            elif w[0] == "log":
                e = {"tile": int(w[1]), "log": text.split(" ", 2)[2] if len(w) > 2 else ""}
                with self.lock:
                    self._logged(e)
            elif w[0] == "power:":
                with self.lock:
                    self._logged({"log": text})
        except (IndexError, ValueError):
            pass                        # half a line, from before the port was ours

    def _logged(self, e):
        self.seq += 1
        e["seq"] = self.seq
        self.log.append(e)
        self._events.append(e)

    def changes(self):
        """What moved since the last call, or None."""
        with self.lock:
            if not self._moved and not self._events:
                return None
            m = {"kind": "keys",
                 "depth": [[t, k, d] for (t, k), d in sorted(self._moved.items())],
                 "events": self._events}
            self._moved = {}
            self._events = []
            return m

    # -- answers

    def _count(self, name, value):
        """A counter and how far it has gone up since it was first seen."""
        if value < self.first.setdefault(name, value):
            self.first[name] = 0        # its owner started again
        return {"n": value, "new": value - self.first[name]}

    def offline(self, why):
        with self.lock:
            self.connected = False
            self.why = why
            self.depth.clear()
            self.on.clear()
            self._moved = {}
            self.serial += 1

    def online(self, version):
        with self.lock:
            self.connected = True
            self.why = ""
            self.version = version
            self.first = {}
            self.up_seen = {}
            self.serial += 1

    def take_settings(self, lines, layout):
        got = {}
        for text in lines:
            m = re.fullmatch(r"(\w+) = (-?\d+)", text)
            if m:
                got[m.group(1)] = int(m.group(2))
        with self.lock:
            if got != self.settings or layout != self.layout:
                self.settings, self.layout = got, layout
                self.serial += 1

    def take_tiles(self, lines):
        """`tiles`: who is there. Gives the numbers that are new."""
        seen = {}
        for text in lines:
            m = re.match(r"(\d+) ([0-9a-f]{8}) (?:at (-?\d+),(-?\d+)|unplaced)(.*)$", text)
            if not m:
                continue
            n, rest = int(m.group(1)), m.group(5)
            fw = re.search(r" fw ([0-9a-f]{4})", rest)
            seen[n] = {"n": n, "id": m.group(2), "placed": m.group(3) is not None,
                       "u": int(m.group(3) or 0), "v": int(m.group(4) or 0),
                       "fw": fw.group(1) if fw else "", "said": rest.strip()}
        with self.lock:
            new = [n for n, t in seen.items()
                   if n not in self.tiles or self.tiles[n]["id"] != t["id"]]
            for n in list(self.tiles):
                if n not in seen or n in new:
                    del self.tiles[n]
                    for at in [at for at in self.depth if at[0] == n]:
                        del self.depth[at]
                    # A replacement may have sent a key-down before this list.
                    if n not in seen:
                        for at in [at for at in self.on if at[0] == n]:
                            del self.on[at]
            for n, t in seen.items():
                old = self.tiles.get(n, {})
                for name in ("ports", "bad", "dropped", "up", "calibrated", "heard", "down",
                             "way"):
                    if name in old:
                        t[name] = old[name]
                self.tiles[n] = t
            self.serial += 1
            return sorted(new)

    def take_grid(self, lines):
        hub, size, problems, slow = None, (0, 0), [], []
        for text in lines:
            m = re.fullmatch(r"hub on tile (\d+)", text)
            if m:
                hub = int(m.group(1))
            m = re.fullmatch(r"(\d+) x (\d+)", text)
            if m:
                size = (int(m.group(1)), int(m.group(2)))
            if text.startswith("problem: "):
                problems.append(text[9:])
            if text.startswith("slow: "):
                slow.append(text[6:])
        with self.lock:
            self.hub_tile = hub
            self.width, self.height = size
            self.problems, self.slow = problems, slow
            self.serial += 1

    def take_info(self, n, lines):
        """`info <tile>`. True if the tile has started again since the last one."""
        ports, got, again = {}, {}, False
        keys_down = None
        for text in lines:
            m = re.fullmatch(r"([WNES]): (.*)", text)
            if m:
                rate = re.search(r"(\d+) Mbaud", m.group(2))
                ports[m.group(1)] = {"text": m.group(2), "nobody": m.group(2) == "nobody",
                                     "hub": m.group(2).startswith("the hub"),
                                     "rate": int(rate.group(1)) if rate else 0}
            m = re.fullmatch(r"up (\d+) s, (\d+) bad frames, (\d+) frames dropped from a full "
                             r"queue", text)
            if m:
                got["up"] = int(m.group(1))
                got["bad"], got["dropped"] = int(m.group(2)), int(m.group(3))
            m = re.match(r"heard (\d+) ms ago, (\d+) keys down", text)
            if m:
                got["heard"], got["down"] = int(m.group(1)), int(m.group(2))
            m = re.fullmatch(r"keys down: ([0-9a-f]{10})", text)
            if m:
                keys_down = int(m.group(1), 16)
            if text.startswith("firmware "):
                got["calibrated"] = "not calibrated" not in text
            if text.startswith("to the hub") or text == "no way to the hub":
                got["way"] = text
        with self.lock:
            t = self.tiles.get(n)
            if t is None:
                return False
            if ports:
                t["ports"] = ports
            if "bad" in got:
                who = "tile %s " % t["id"]
                seen, self.up_seen[t["id"]] = self.up_seen.get(t["id"]), now()
                if (got["up"] < t.get("up", 0) and seen is not None
                        and t["up"] + (now() - seen) < UPTIME_TURNS - 5):
                    again = True                # it started again, and counts from 0
                    self.first[who + "bad"] = self.first[who + "dropped"] = 0
                    for at in [at for at in self.depth if at[0] == n]:
                        del self.depth[at]
                got["bad"] = self._count(who + "bad", got["bad"])
                got["dropped"] = self._count(who + "dropped", got["dropped"])
            # The snapshot follows the events and can repair a lost key-up.
            if got.get("down") == 0:
                keys_down = 0
            if keys_down is not None:
                for at in [at for at in self.on if at[0] == n and not keys_down & (1 << at[1])]:
                    del self.on[at]
            t.update(got)
            self.serial += 1
            return again

    def take_stats(self, lines):
        got = {"lines": lines}
        for text in lines:
            m = re.match(r"cable: (\d+) bad frames, (\d+) dropped from a full queue(.*)", text)
            if m:
                rate = re.search(r"(\d+) Mbaud", m.group(3))
                got["bad"] = self._count("hub bad", int(m.group(1)))
                got["dropped"] = self._count("hub dropped", int(m.group(2)))
                got["rate"] = int(rate.group(1)) if rate else 0
            m = re.match(r"usb: (\d+) midi messages and (\d+) characters dropped", text)
            if m:
                got["midi_lost"] = self._count("midi lost", int(m.group(1)))
                got["text_lost"] = self._count("text lost", int(m.group(2)))
        with self.lock:
            self.stats = got
            self.serial += 1

    def take_power(self, lines):
        with self.lock:
            if lines != self.power:
                self.power = lines
                self.serial += 1

    def numbers(self):
        with self.lock:
            return sorted(self.tiles)

    def ident(self, n):
        with self.lock:
            return self.tiles[n]["id"] if n in self.tiles else None

    def state(self):
        with self.lock:
            return {
                "kind": "state", "run": self.run, "serial": self.serial,
                "connected": self.connected, "why": self.why, "version": self.version,
                "posmode": self.posmode, "settings": dict(self.settings), "layout": self.layout,
                "hub_tile": self.hub_tile, "width": self.width, "height": self.height,
                "problems": list(self.problems), "slow": list(self.slow),
                "tiles": [dict(self.tiles[n]) for n in sorted(self.tiles)],
                "stats": dict(self.stats), "power": list(self.power),
                "depth": [[t, k, d] for (t, k), d in sorted(self.depth.items())],
                "on": [self.on[at] for at in sorted(self.on)],
                "log": list(self.log),
            }


# ------------------------------------------------------ to the pages ---

class Listener:
    def __init__(self):
        self.queue = queue.Queue(maxsize=FEED_QUEUE)
        self.dead = False


class Feed:
    """What goes to the pages that are open. Each gets the whole state
    when it joins and what is published from then on, in that order."""

    def __init__(self, model):
        self.model = model
        self.lock = threading.Lock()
        self.listeners = []
        self.closed = False

    def join(self):
        one = Listener()
        with self.lock:
            one.dead = self.closed
            one.queue.put(self.model.state())
            self.listeners.append(one)
        return one

    def leave(self, one):
        with self.lock:
            if one in self.listeners:
                self.listeners.remove(one)

    def publish(self, message):
        with self.lock:
            for one in list(self.listeners):
                try:
                    one.queue.put_nowait(message)
                except queue.Full:
                    # A page that does not read. It is cut off, asks again
                    # by itself and begins with the whole state.
                    one.dead = True
                    self.listeners.remove(one)

    def close(self):
        with self.lock:
            self.closed = True
            for one in self.listeners:
                one.dead = True
                try:
                    one.queue.put_nowait(None)          # wake its thread
                except queue.Full:
                    pass
            self.listeners = []


# ------------------------------------------------------- with the hub ---

class Session:
    """The talk with one hub's console on one open port: commands one at a
    time, and between their answers the lines of the streams."""

    def __init__(self, port, model, feed, out, keep_posmode=False, was=None):
        self.hub = flash_tile.Hub(port, out)
        self.wire = self.hub.wire
        self.model = model
        self.feed = feed
        self.out = out
        self.keep = keep_posmode
        # Tile id: its own posmode, of the tiles that posmodes() has looked
        # at and that have not had it back since. The caller's, if it gives
        # one: what was found outlasts a hub that went and came.
        self.was = {} if was is None else was
        self.rounds = 0
        self.turn = 0                   # whose `info` is next
        self.flushed = now()
        self.told = -1                  # the model's serial the pages have

    def flush(self, now_too=False):
        """Tell the pages what has changed, if it is time to."""
        t = now()
        if not now_too and t - self.flushed < FLUSH:
            return
        self.flushed = t
        moved = self.model.changes()
        if moved:
            self.feed.publish(moved)

    def tell(self):
        """The whole state to the pages, if any of it is new."""
        self.flush(True)                # first: the log in the state has these events
        state = self.model.state()
        if state["serial"] != self.told:
            self.told = state["serial"]
            self.feed.publish(state)

    def ask(self, command, wait=ANSWER_WAIT):
        """One command; the lines it answers before its `ok`. The streams'
        lines that come meanwhile go where they belong."""
        self.out.detail("> " + command)
        self.wire.send(command.encode("ascii") + b"\r")
        end = now() + wait
        lines = []
        while True:
            text = self.wire.line(end)          # NoAnswer when the wait is over
            if text.startswith(STREAMS):
                self.model.stream(text)
                self.flush()
                continue
            self.out.detail("< " + text)
            if text == "ok":
                return lines
            if text.startswith("error: "):
                raise HubError(text[7:], lines)
            lines.append(text)

    def listen(self, seconds, stop):
        """Take what the streams say, for so long or until `stop`."""
        end = now() + seconds
        while not stop():
            t = now()
            if t >= end:
                break
            try:
                text = self.wire.line(min(end, t + FLUSH))
            except NoAnswer:
                self.flush()
                continue
            if text.startswith(STREAMS):
                self.model.stream(text)
            self.flush()

    def posmodes(self):
        """Remember what each tile sends of its keys' travel, and ask the
        ones that send less for all of it. Every round: a tile that has
        started again has its own `posmode` again, and nothing else says
        so for certain."""
        if self.keep:
            return
        try:
            lines = self.ask("tget all posmode")
        except HubError as e:
            lines = e.lines             # no tiles; or the ones that answered
        for text in lines:
            m = re.fullmatch(r"tile (\d+): posmode = (\d+)", text)
            ident = self.model.ident(int(m.group(1))) if m else None
            if ident is None:
                continue                # no answer; or it came after `tiles`: the next round
            self.was.setdefault(ident, int(m.group(2)))
            if m.group(2) != "2":
                try:
                    self.ask("tset %s posmode 2" % m.group(1))
                except HubError:
                    pass                # it went away since

    def round(self, everything=False):
        """Ask the console what there is and how it does."""
        m = self.model
        if everything or self.rounds % SETTINGS_EVERY == 0:
            m.take_settings(self.ask("get"), " ".join(self.ask("layout")))
            m.take_power(self.ask("power"))
        new = m.take_tiles(self.ask("tiles"))
        m.take_grid(self.ask("grid"))
        numbers = m.numbers()
        if everything or len(numbers) <= INFO_A_ROUND:
            asked = numbers
        else:
            asked = [numbers[(self.turn + i) % len(numbers)] for i in range(INFO_A_ROUND)]
            self.turn = (self.turn + INFO_A_ROUND) % len(numbers)
            asked += [n for n in new if n not in asked]
        for n in asked:
            try:
                m.take_info(n, self.ask("info %d" % n))
            except HubError:
                pass                    # it went away between `tiles` and now
        self.posmodes()
        m.take_stats(self.ask("stats"))
        self.rounds += 1
        self.tell()

    def begin(self):
        version = self.hub.wake()
        self.model.online(version)
        self.model.posmode = "as the tiles have it (--keep-posmode)" if self.keep else "2"
        self.round(everything=True)
        self.ask("events on")
        self.ask("depth on")
        return version

    def end(self):
        """Leave the hub as it was found."""
        self.ask("depth off")
        self.ask("events off")
        if not self.was:
            return
        self.model.take_tiles(self.ask("tiles"))
        for n in self.model.numbers():
            ident = self.model.ident(n)
            if self.was.get(ident, 2) != 2:
                try:
                    self.ask("tset %d posmode %d" % (n, self.was[ident]))
                except HubError:
                    continue            # it went away since
            self.was.pop(ident, None)   # it has its own, and is remembered no more


TROUBLE = (Failure, NoAnswer, HubError, OSError)


def reason(e):
    if isinstance(e, NoAnswer):
        return "the hub's console stopped answering"
    if isinstance(e, HubError):
        return "the hub's console refused a command: " + e.text
    return str(e)


def watch(opt, model, feed, out, open_port, find_hub, stop, session_of=None):
    """Talk with the hub until `stop` says so. When it goes away, look for
    it until it is back. `session_of`: a Session that does more (play.py)."""
    said = None
    lost = False                        # there was a hub, and it went
    was = {}
    left = True                         # the hub and its tiles are as they were found
    while not stop():
        port = session = None
        try:
            port = open_port(opt.port or find_hub())
            session = (session_of or Session)(port, model, feed, out, opt.keep_posmode, was)
            out.say(session.begin())
            said, lost = None, False
            while not stop():
                session.listen(POLL, stop)
                if not stop():
                    session.round()
            session.end()
            left = True
        except TROUBLE as e:
            why = reason(e)
            if model.connected:
                out.say("lost the hub: " + why + " (looking for it; Ctrl-C ends)")
                lost = True
                left = False            # it has heard some of what begin() says
            elif not lost and why != said:
                out.say("no hub yet: " + why + " (looking for it; Ctrl-C ends)")
            said = why
            model.offline(why)
            feed.publish(model.state())
        finally:
            if port is not None:
                try:
                    port.close()
                except OSError:
                    pass
        end = now() + BACK_POLL
        while not stop() and now() < end:
            sleep(0.1)
    if not left:
        changed = sorted(ident for ident, value in was.items() if value != 2)
        out.say("the hub was not there at the end, so it was not left as it was found: `depth "
                "off` and `events off` are yours to type"
                + (", and tiles %s have `posmode 2` until their power goes or `tset` says "
                   "otherwise" % ", ".join(changed) if changed else ""))
    model.offline("the monitor has ended")
    feed.publish(model.state())


# ----------------------------------------------------------- the page ---

class Handler(http.server.BaseHTTPRequestHandler):
    """The page, the state as JSON, and the state and its changes as they
    come (server-sent events). Nothing can be sent in."""

    feed = None                         # serve() puts it here
    timeout = 30                        # seconds a page may take to read what it is sent
    server_version = "piano-monitor"

    def log_message(self, format, *args):
        pass

    def answer(self, code, kind, body):
        self.send_response(code)
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        # Only a page that was asked for by this address gets an answer:
        # a page from elsewhere cannot read the keyboard through a name
        # that it has pointed at 127.0.0.1.
        host = self.headers.get("Host", "").rsplit(":", 1)[0]
        if host not in ("127.0.0.1", "localhost"):
            self.answer(403, "text/plain", b"ask for http://127.0.0.1 itself\n")
            return
        path = self.path.split("?", 1)[0]
        if path == "/":
            try:
                with open(PAGE, "rb") as f:
                    self.answer(200, "text/html; charset=utf-8", f.read())
            except OSError as e:
                self.answer(500, "text/plain", ("cannot read %s: %s\n" % (PAGE, e)).encode())
        elif path == "/state":
            body = json.dumps(self.feed.model.state(), indent=1).encode()
            self.answer(200, "application/json", body)
        elif path == "/events":
            self.events()
        else:
            self.answer(404, "text/plain", b"there is /, /state and /events\n")

    def events(self):
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        one = self.feed.join()
        try:
            while not one.dead:
                try:
                    message = one.queue.get(timeout=KEEP_ALIVE)
                except queue.Empty:
                    self.wfile.write(b": still here\n\n")     # and is the page?
                    continue
                if message is None:
                    break
                text = json.dumps(message, separators=(",", ":"))
                self.wfile.write(b"data: " + text.encode() + b"\n\n")
        except OSError:
            pass                        # the page was closed
        finally:
            self.feed.leave(one)


class Server(http.server.ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def serve(feed, port):
    """Start the page's server in a thread of its own."""
    handler = type("Handler", (Handler,), {"feed": feed})
    try:
        server = Server(("127.0.0.1", port), handler)
    except OSError as e:
        raise Failure("cannot serve the page on port %d (%s). --http-port names another one."
                      % (port, e.strerror or e)) from None
    threading.Thread(target=server.serve_forever, name="page", daemon=True).start()
    return server


# ---------------------------------------------------------------- main ---

def on_signals():
    """A `stop` that the first Ctrl-C makes true. A second one ends the
    program where it stands."""
    asked = threading.Event()

    def handler(number, frame):
        if asked.is_set():
            raise KeyboardInterrupt
        asked.set()

    signal.signal(signal.SIGINT, handler)
    if hasattr(signal, "SIGTERM"):
        signal.signal(signal.SIGTERM, handler)
    return asked.is_set


def parse(argv):
    p = argparse.ArgumentParser(
        description="Show the keyboard on a page in the browser while it is played: every "
                    "key's depth, the notes, the cables' rates and what goes wrong on them.",
        epilog="The top of this file says what it does to the hub and the tiles.")
    p.add_argument("--port", help="the hub's serial port (default: found by its USB ID)")
    p.add_argument("--http-port", type=int, default=HTTP_PORT, metavar="N",
                   help="where the page is served, on 127.0.0.1 (default %d; 0: any free "
                        "one)" % HTTP_PORT)
    p.add_argument("--keep-posmode", action="store_true",
                   help="leave the tiles' `posmode` alone: the page shows only what they "
                        "send by themselves")
    p.add_argument("-v", "--verbose", action="store_true",
                   help="show every console command and its answer")
    return p.parse_args(argv)


def main(argv=None, open_port=flash_tile.open_port, find_hub=flash_tile.find_hub, stream=None,
         stop=None):
    opt = parse(argv)
    out = flash_tile.Out(stream or sys.stdout, opt.verbose)
    model = Model()
    feed = Feed(model)
    try:
        server = serve(feed, opt.http_port)
    except Failure as e:
        out.say(f"error: {e}")
        return 1
    out.say("the page: http://127.0.0.1:%d/   (Ctrl-C ends)" % server.server_address[1])
    try:
        watch(opt, model, feed, out, open_port, find_hub, stop or on_signals())
    except KeyboardInterrupt:
        out.say("stopped at once: `depth`, `events` and the tiles' `posmode` are as they "
                "were left")
        return 130
    finally:
        feed.close()
        server.shutdown()
        server.server_close()
    out.say("stopped")
    return 0


if __name__ == "__main__":
    sys.exit(main())
