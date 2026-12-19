#!/usr/bin/env python3
"""Play the keyboard through the computer: its keys in, sound out.

    make play
    make play ARGS="--patch PIPES --equal 13"
    python3 tools/play.py --scale some/scale.scl --wav take.wav

No sound module is needed for it: the synth of synth/ runs on the computer
(tests/synthsim.c, which `make play` builds) and this program tells it what
the keys do. It is for trying tunings and sounds on the keyboard. The hub's
MIDI goes its own way meanwhile.

What it does:

 1. Starts the synth (build/host/synthsim -p) with its sound into pw-cat,
    or into aplay where there is no pw-cat. --player names another program
    that takes 16 bits, two channels and no header on its standard input,
    --no-sound has nobody take it, and --wav writes it to a file as well.
 2. Finds the hub and reads its console as monitor.py does: where the tiles
    lie, the settings, every key as it goes down and up, and how far down
    each one is. --page serves monitor.py's page from the same talk (the
    console is one line of talk, so the two programs cannot both run).
 3. Plays every key that goes down, at the speed the hub measured: the note
    that the hub's settings give it (`divisions`, `period`, `base`, `tune`
    and the layout's two steps) at the place the hub's line of the key has
    for its tile, whatever `mpe` says. A key whose pitch is not one of
    MIDI's notes 0 to 127 is silent, as it is for the hub, and so is a key
    of a tile that has no place.
 4. Tells the synth how far down a sounding key is, from where the tile's
    notes begin (its `hi`) to the bottom: the pressure that SWELL, REED,
    PIPES and HOLLOW answer to (KEYS and the others do nothing with it).
    --press-from counts from another depth, --no-pressure sends none.
 5. On Ctrl-C or `quit`: the hub and the tiles as they were found, as
    monitor.py leaves them, and what sounds has up to a second to die away.

On the keyboard it changes what monitor.py changes, and nothing is saved:
every tile's `posmode` is 2 while it runs, and the `events` and `depth`
streams are on. So with `set aftertouch 1` the hub's own aftertouch is
counted from where a key is up meanwhile, as monitor.py says of itself.
(With --no-pressure and no --page the tiles are left alone.) No setting of
the hub is touched. What these options choose holds in this program only:

    --equal N [--period CENTS]  N equal steps to a period (1200 cents)
    --scale FILE                a Scala scale (.scl): steps of any sizes
    --layout NAME               harmonic, janko, wicki or fifths, worked out
                                for the tuning as the hub's `layout` does it
    --steps A B                 the layout's two steps themselves: to the
                                key up and to the right, and straight up
    --base NOTE                 the note of the south-west key of the tile
                                at 0,0 (60 is middle C; it need not be whole)
    --patch NAME  --match 0..1  --volume X

With a tuning chosen here and neither --layout nor --steps, the hub's
layout is worked out again for that tuning if it has a name; a custom one's
two steps are taken as they are. --match is how far the sound's partials
are moved onto the tuning that plays (synth/README.md): all the way unless
told.

Typed while it plays, a line each: `help` lists them.

To know: the sound is later than a sound module's would be. Between a line
to the synth and its sound there is at most a page of a pipe (21 ms at
48000 Hz), and after that what the player and the computer's sound server
hold. And the console is one line of talk: stop monitor.py, update.py and
flash_tile.py first.

Needs Python 3.8, what flash_tile.py needs, and Linux for the sound.
"""

import argparse
import contextlib
import math
import os
import re
import select
import shlex
import shutil
import subprocess
import sys
import threading

import flash_tile
import monitor
from flash_tile import Failure, HubError

HERE = os.path.dirname(os.path.abspath(__file__))
SYNTHSIM = os.path.join(os.path.dirname(HERE), "build", "host", "synthsim")

COLS, ROWS = 8, 5               # core/proto.h: KEYS_COLS, KEYS_ROWS
FIFTH, THIRD, OCTAVE = 701955, 386314, 1200000      # thousandths of a cent, as core/notes.c
LAYOUTS = ("harmonic", "janko", "wicki", "fifths")
FITTED = 256                    # synth/tuning.h: TUNING_MAX, the notes of a tuning it fits to
DEPTH_MAX = 255                 # a key at the bottom, in the `depth` stream
HI = 600                        # core/keys.c: where a tile's notes begin unless it is told
PATCH = "KEYS"                  # the sound unless told, where there is one of that name
NAME_MAX = 4000                 # bytes of a scale file's name: a line to the synth is one write
ENDS_IN = 5.0                   # seconds the synth and the player have to end in
LAST_WORDS = r"([\d.]+ s, peak [\d.]+)(: nobody takes the sound any more)?"

HELP = """\
patch NAME | patches    the sound; the sounds there are
match X                 how far its partials are moved onto the tuning, 0 to 1
volume X                how loud: 1 is the synth's own
equal N [CENTS]         N equal steps to a period (1200 cents)
scale FILE              a Scala scale file
layout NAME             harmonic, janko, wicki or fifths, for the tuning that plays
steps A B               the layout's two steps themselves: to the key up and to the
                        right, and to the key straight up
base NOTE               the note of the first key (60 is middle C)
hub                     tuning, layout and base as the hub has them
pressure on|off|DEPTH   how far down a key is: told to the sound or not, or counted
                        from this depth (0 to 254) and not from each tile's `hi`
panic                   every note off
show                    what plays
quit"""


# ----------------------------------------------------------- the notes ---

def number(x):
    """A number as it is said: no more of it than there is."""
    return ("%.6f" % (round(x, 6) + 0.0)).rstrip("0").rstrip(".")


class Equal:
    """Equal steps: so many of them to a period of so many cents."""

    def __init__(self, divisions, period=1200):
        if not (1 <= divisions <= 1200 and 1 <= period <= 12000):
            raise Failure("an equal tuning has 1 to 1200 steps to a period of 1 to 12000 cents")
        self.n, self.period = divisions, period
        self.same = ("equal", divisions, period)
        self.said = "%d equal steps to %s cents" % (divisions, number(period))
        self.line = "tuning equal %d %s" % (divisions, number(period))
        if divisions > FITTED:
            self.said += " (more than the sound is fitted to)"
            self.line = "tuning none"

    def cents(self, steps):
        return steps * self.period / self.n

    def interval(self, millicents):
        """How many steps come nearest to an interval; of two as near, the
        higher. The hub's sum in whole numbers (core/notes.c) gives the same
        for its tunings: what is not exactly a half there is further from
        one than this is wrong."""
        return math.floor(self.n * millicents / (self.period * 1000.0) + 0.5)


class Scale:
    """A Scala scale: each note of a period in cents above the first one,
    and the last of them is the period."""

    def __init__(self, path, name, cents):
        self.c, self.n, self.period = cents, len(cents), cents[-1]
        if not self.period > 0:
            raise Failure("%s: its last note, the period, is not above its first" % path)
        self.same = ("scale", path, tuple(cents))
        name = "".join(ch for ch in name if ch.isprintable())[:60].strip()
        self.said = "%s (%s%d notes to %s cents)" % (os.path.basename(path),
                                                    name + ", " if name else "", self.n,
                                                    number(self.period))
        self.line = "tuning scale " + path

    def cents(self, steps):
        turn, note = divmod(steps, self.n)
        return turn * self.period + (self.c[note - 1] if note else 0.0)

    def interval(self, millicents):
        """The step that comes nearest to an interval; of two as near, the higher."""
        want = millicents / 1000.0
        # Of each note of the scale, the steps on both sides of the interval:
        # the nearest of all is one of these. (And not every step of every
        # period that may hold it. A file's notes need not rise, nor stay
        # within the period: they may lie millions of its periods apart.)
        near = []
        for note in range(self.n):
            turn = math.floor((want - (self.c[note - 1] if note else 0.0)) / self.period)
            near += [(turn + more) * self.n + note for more in (-1, 0, 1, 2)]
        return min(near, key=lambda step: (abs(self.cents(step) - want), -step))


def run_synth(argv):
    """The synth for a question: the lines it answers, and what is wrong
    if it has no answer."""
    try:
        done = subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                              stderr=subprocess.PIPE, timeout=30)
    except FileNotFoundError:
        raise Failure("%s is not there: `make play` builds it" % argv[0]) from None
    except (OSError, subprocess.TimeoutExpired) as e:
        raise Failure("cannot run %s: %s" % (argv[0], e)) from None
    said = done.stdout.decode("utf-8", "replace").split("\n")
    if done.returncode == 0:
        return said, None
    wrong = done.stderr.decode("utf-8", "replace").strip().split("\n")[0]
    return said, re.sub(r"^synthsim: ", "", wrong) or "%s: exit code %d" % (argv[0],
                                                                            done.returncode)


def read_scale(path, synth):
    """A scale file, read by the synth itself (synthsim -t): the sound is
    fitted to what the synth reads, and the keys are to play the same. It
    says each note to a thousandth of a cent."""
    path = os.path.abspath(os.path.expanduser(path))
    if "#" in path or "\n" in path or path != path.rstrip() \
            or len(os.fsencode(path)) > NAME_MAX:
        raise Failure("%s: the synth takes no file whose name has # or a new line in it, "
                      "ends in a space or is this long" % path[:200])
    said, wrong = run_synth([synth, "-t", path])
    if wrong:
        raise Failure(wrong)
    count = re.match(r"(\d+) notes to a period of ", said[1] if len(said) > 1 else "")
    cents = [float(m.group(1)) for m in (re.fullmatch(r" *\d+ +(-?[\d.]+)", text)
                                         for text in said[2:]) if m]
    if not count or not cents or int(count.group(1)) != len(cents):
        raise Failure("%s: not read as a scale" % path)
    return Scale(path, said[0], cents)


def layout_steps(tuning, name):
    """A named layout's two steps in a tuning (core/notes.c: notes_layout)."""
    fifth, third, octave = (tuning.interval(mc) for mc in (FIFTH, THIRD, OCTAVE))
    tone = 2 * fifth - octave
    return {"harmonic": (third, fifth), "janko": (3 * octave - 5 * fifth, tone),
            "wicki": (fifth, tone), "fifths": (fifth, octave)}[name]


def lattice(u, v, key):
    """Where a key of the tile at u, v is, in the layout's two directions
    (core/notes.c: notes_lattice)."""
    a = COLS * u + key // ROWS
    return a, ROWS * v + key % ROWS - a // 2


def key_id(at):
    """A key's number for the synth."""
    return at[0] * monitor.KEYS + at[1]


def patch_named(name, patches):
    """Which of the patches: by its number, as the synth counts them, or by
    its name, in letters of any size. None: the one that plays unless told."""
    if name is None:
        return patches.index(PATCH) if PATCH in patches else 0
    if name.isdigit() and int(name) < len(patches):
        return int(name)
    found = [i for i, patch in enumerate(patches) if patch == name] or \
            [i for i, patch in enumerate(patches) if patch.strip().upper() == name.strip().upper()]
    if not found:
        raise Failure("no patch %s: there is %s" % (name.strip() or "without a name",
                                                    ", ".join(p.strip() for p in patches)))
    return found[0]


def a_match(x):
    if not 0 <= x <= 1:
        raise Failure("match: 0 to 1")
    return x


def a_depth(x):
    if not 0 <= x < DEPTH_MAX:
        raise Failure("the depth that pressure counts from is 0 to %d" % (DEPTH_MAX - 1))
    return x


def a_layout(name):
    if name not in LAYOUTS:
        raise Failure("layout: %s" % ", ".join(LAYOUTS))
    return name


def a_steps(steps):
    most = (1 << 53) - 1            # the browser can show every step exactly
    if not all(-most <= x <= most for x in steps):
        raise Failure(f"steps: -{most} to {most}")
    return tuple(steps)


def a_base(x):
    if not -500 <= x <= 500:
        raise Failure("base: -500 to 500")
    return x


# ----------------------------------------------------------- the sound ---

def player(opt):
    """The command that takes the sound."""
    rate = str(opt.rate)
    if opt.player is not None:
        words = [word.replace("{rate}", rate) for word in shlex.split(opt.player)]
        if not words:
            raise Failure("--player: a command that takes the sound on its standard input")
        return words
    if shutil.which("pw-cat"):
        return ["pw-cat", "--playback", "--raw", "--rate", rate, "--channels", "2",
                "--format", "s16", "--latency", "256", "-"]
    if shutil.which("aplay"):
        return ["aplay", "-q", "-t", "raw", "-f", "S16_LE", "-c", "2", "-r", rate,
                "--buffer-size=1024", "-"]
    raise Failure("there is no pw-cat and no aplay to take the sound: --player names a program "
                  "that does, --no-sound has nobody take it (and --wav writes it to a file)")


class Sound:
    """The synth and the program that takes its sound: two processes and a
    short pipe between them. Lines go in; what the synth says comes out."""

    def __init__(self, opt, out):
        self.out = out
        self.said = []
        self.wav = opt.wav
        self.player = self.synth = None
        more = ["-b", opt.bank] if opt.bank else []
        said, wrong = run_synth([opt.synth, "-l"] + more)
        if wrong:
            raise Failure(wrong)
        self.patches = [text.split(" ", 1)[1] for text in said if " " in text]
        self.takes = None if opt.no_sound else player(opt)
        if opt.wav:
            try:
                open(opt.wav, "wb").close()     # said here, with its name; the synth writes it
            except OSError as e:
                raise Failure("cannot write %s: %s" % (opt.wav, e.strerror or e)) from None
        argv = [opt.synth, "-p", "-r", str(opt.rate)] + more + \
            (["-w", opt.wav] if opt.wav else []) + ([] if self.takes else ["-c"])
        # Both in sessions of their own: a Ctrl-C at the terminal is for
        # this program, which ends them in order.
        try:
            if self.takes:
                self.player = subprocess.Popen(self.takes, stdin=subprocess.PIPE,
                                               start_new_session=True)
            self.synth = subprocess.Popen(
                argv, stdin=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0,
                stdout=self.player.stdin if self.player else subprocess.DEVNULL,
                start_new_session=True)
        except OSError as e:
            if self.player:
                self.player.kill()
                self.player.stdin.close()
                self.player.wait()
            raise Failure("cannot start %s: %s" % ((argv if self.player or not self.takes
                                                    else self.takes)[0],
                                                   e.strerror or e)) from None
        if self.player:
            self.player.stdin.close()           # the synth has the pipe's end now
        # A line is written whole or not at all, and never waited for: if
        # the sound stands still, the keyboard is read all the same.
        os.set_blocking(self.synth.stdin.fileno(), False)
        self.ears = threading.Thread(target=self.hear, name="synth", daemon=True)
        self.ears.start()

    def hear(self):
        """What the synth says: a line of ours that it did not take, or how
        it ended."""
        for raw in self.synth.stderr:
            text = re.sub(r"^synthsim: ", "", raw.decode("utf-8", "replace").rstrip())
            self.said.append(text)
            if not re.fullmatch(LAST_WORDS, text):
                self.out.say("the synth: " + text)

    def say(self, line):
        """A line for the synth. False if it is not taken: the synth has
        ended, or has not read for so long that its pipe is full."""
        try:
            os.write(self.synth.stdin.fileno(), line.encode() + b"\n")
            return True
        except (OSError, ValueError):
            return False

    def alive(self):
        """Does the synth run. When its player ends it does too: it has
        nobody to write its sound to."""
        return self.synth.poll() is None

    def trouble(self):
        """Why it has ended by itself, if it has."""
        code = self.synth.poll()
        if code is None:
            return None
        if self.player and code == 3:           # 3: its sound was not taken any more
            try:
                ended = self.player.wait(timeout=1.0)
            except subprocess.TimeoutExpired:
                ended = None
            return "%s %s: nobody takes the sound" % (
                self.takes[0], "has closed its input" if ended is None
                else "has ended (exit code %d)" % ended)
        return "the synth has ended (exit code %d)" % code

    def close(self, at_once=False):
        """The lines end: the synth lets every key go, gives what sounds up
        to a second to die away and ends, and the player after it. What it
        played, in a line, if it says so."""
        try:
            self.synth.stdin.close()
        except OSError:
            pass
        for p in (self.synth, self.player):
            if p is None:
                continue
            try:
                if at_once:
                    p.kill()
                p.wait(timeout=ENDS_IN)
            except subprocess.TimeoutExpired:
                p.kill()
                p.wait()
        self.ears.join(ENDS_IN)
        self.synth.stderr.close()
        for text in reversed(self.said):
            m = re.fullmatch(LAST_WORDS, text)
            if m:
                return "played %s%s" % (m.group(1), ", in " + self.wav if self.wav else "")
        return None


# ------------------------------------------------------- what is played ---

class Voice:
    """What the keys play. It is told what the hub says (its settings, and
    through the Model its keys) and what is chosen here, and tells the
    synth."""

    def __init__(self, sound, out, opt, own):
        self.lock = threading.RLock()   # the keys come in one thread, typed lines in another
        self.sound = sound
        self.out = out
        self.synth = opt.synth
        self.own = own                  # tuning, layout, steps, base: None is the hub's
        self.hub = None                 # the hub's settings and layout, once they are known
        self.plan = None                # what a key plays: the tuning, two steps, the base
        self.why_not = "the hub has not said its settings yet"
        self.held = {}                  # (tile, key): [its `on`, does it sound, pressure told]
        self.lost = False               # a line did not get to the synth
        self.told_lost = False
        self.quit = False
        self.patch = patch_named(opt.patch, sound.patches)
        self.match, self.volume = opt.match, opt.volume
        self.pressing = not opt.no_pressure
        self.can_press = not opt.keep_posmode   # do the tiles say how far down a key is
        self.press_from = opt.press_from        # None: each tile's `hi`
        self.hi = {}                    # tile: where its notes begin, thousandths of travel
        self.state()

    # -- to the synth

    def tell(self, line):
        if self.lost:
            return                      # nothing more until all of it can be said again
        self.out.detail("synth < " + line)
        if not self.sound.say(line):
            self.lost = True
            if self.sound.alive() and not self.told_lost:
                self.told_lost = True
                self.out.say("the synth does not take its lines (is its sound not taken?): "
                             "what is played now is not heard")

    def state(self):
        """Everything the synth is to know that is not a key."""
        self.tell("patch %d" % self.patch)
        if self.volume is not None:
            self.tell("volume " + number(self.volume))
        self.tell("match " + number(self.match))
        if self.plan:
            self.tell(self.plan["tuning"].line)
            self.tell("base " + number(self.plan["cents"] / 100.0))

    def silence(self):
        """Every note off. The keys that are down stay silent until they
        are struck again."""
        self.tell("alloff")
        for k in self.held.values():
            k[1] = False

    def again(self, on):
        """The synth takes lines again, perhaps: all of it from the start."""
        self.lost = False
        self.held = {at: [e["seq"], False, 0.0] for at, e in on.items()}
        self.tell("alloff")
        self.state()
        if not self.lost:
            self.told_lost = False
            self.out.say("the synth takes its lines again: keys that are down are silent until "
                         "they are struck again")

    # -- from the hub

    def settings(self, settings, layout):
        """The hub's settings, as it has just said them."""
        with self.lock:
            if (settings, layout) != self.hub:
                self.hub = (dict(settings), layout)
                self.replan()

    def his(self, hi):
        """Where each tile's notes begin."""
        with self.lock:
            self.hi = hi

    def wants_hi(self):
        with self.lock:
            return self.pressing and self.press_from is None

    def worked_out(self):
        """What a key plays, from the hub's settings and what is chosen here."""
        set_, layout = self.hub
        own = self.own
        tuning = own["tuning"] or Equal(set_.get("divisions", 12), set_.get("period", 1200))
        name = (layout.split() or ["custom"])[0]
        a, b = set_.get("stepa", 4), set_.get("stepb", 7)
        as_they_are = False
        if own["steps"] is not None:
            name, (a, b) = "custom", own["steps"]
        elif own["layout"] or (own["tuning"] and name in LAYOUTS):
            name = own["layout"] or name
            a, b = layout_steps(tuning, name)
        elif own["tuning"]:
            as_they_are = True
        # The base in cents, and whole where the hub's is: a key that is
        # exactly between two notes is then as near to 0 and to 127 here as
        # it is there.
        cents = own["base"] * 100.0 if own["base"] is not None \
            else set_.get("base", 48) * 100 + set_.get("tune", 0)
        here = [what for what, chosen in (("the tuning", own["tuning"]),
                                          ("the layout", own["steps"] is not None
                                           or own["layout"]),
                                          ("the base", own["base"] is not None)) if chosen]
        said = "plays %s, %s %d %d, from note %s (%s)" % (
            tuning.said, name, a, b, number(cents / 100.0),
            ", ".join(here) + " chosen here" if here else "as the hub has it")
        if as_they_are:
            said += ": the hub's custom steps, taken as they are"
        return {"tuning": tuning, "a": a, "b": b, "cents": cents, "said": said}

    def replan(self):
        """Work out again what a key plays. If that is new, the synth is
        told and the keys that are down fall silent. True if something was
        said about it."""
        with self.lock:
            if self.hub is None:
                return False
            try:
                plan = self.worked_out()
            except Failure as e:        # settings no hub of ours gives
                plan, self.why_not = None, str(e)
                self.out.say("nothing plays: " + self.why_not)

            def what(p):
                return p and (p["tuning"].same, p["a"], p["b"], p["cents"])
            was, self.plan = self.plan, plan
            if what(plan) != what(was):
                self.silence()
                if plan:
                    self.tell(plan["tuning"].line)
                    self.tell("base " + number(plan["cents"] / 100.0))
            if plan and (was is None or plan["said"] != was["said"]):
                self.out.say(plan["said"])
                return True
            return plan is None

    def note(self, u, v, key):
        """The note of a key of the tile at u, v: MIDI's numbers, and not whole."""
        p = self.plan
        a, b = lattice(u, v, key)
        return (p["cents"] + p["tuning"].cents(a * p["a"] + b * p["b"])) / 100.0

    def strike(self, at, e):
        """A key has gone down. True if it sounds. Its tile is where the
        hub's line of the key says, and not where `tiles` last had it: a
        tile that joins in the west or the south moves all the others, and
        then the two differ until the next `tiles`."""
        if self.plan is None or "at" not in e:
            return False                # or its tile has no place
        note = self.note(e["at"][0], e["at"][1], at[1])
        if not 0 <= math.floor(note + 0.5) <= 127:
            return False
        self.tell("on %d %.4f %d" % (key_id(at), note, e["vel"]))
        return True

    def pressure(self, tile, depth):
        """How far down a key is, for the synth: 0 where its note begins, 1 at the bottom."""
        start = self.press_from
        if start is None:
            start = min(self.hi.get(tile, HI) * DEPTH_MAX / 1000.0, DEPTH_MAX - 1.0)
        return round(min(1.0, max(0.0, (depth - start) / (DEPTH_MAX - start))), 3)

    def keys(self, model):
        """Tell the synth what has changed of the keys."""
        with self.lock, model.lock:
            on = model.on
            if self.lost:
                self.again(on)          # the keys that are down are silent after it
            for at in [at for at, k in self.held.items()
                       if at not in on or on[at]["seq"] != k[0]]:
                if self.held.pop(at)[1]:
                    self.tell("off %d" % key_id(at))
            for at, e in on.items():
                k = self.held.get(at)
                if k is None:
                    k = self.held[at] = [e["seq"], self.strike(at, e), 0.0]
                if k[1] and self.pressing:
                    p = self.pressure(at[0], model.depth.get(at, 0))
                    if p != k[2]:
                        k[2] = p
                        self.tell("press %d %s" % (key_id(at), number(p)))

    # -- from whoever sits at it

    def show(self):
        """What a key plays."""
        self.out.say(self.plan["said"] if self.plan else "nothing plays: " + self.why_not)

    def show_sound(self):
        how = "not told"
        if self.pressing:
            how = "from each tile's `hi`" if self.press_from is None \
                else "from depth %d" % self.press_from
        self.out.say("the sound: %s, match %s%s, pressure %s"
                     % (self.sound.patches[self.patch].strip(), number(self.match),
                        "" if self.volume is None else ", volume " + number(self.volume), how))

    def typed(self, text):
        """A line typed while it plays. Failure says what is wrong with it."""
        word, _, rest = text.strip().partition(" ")
        rest = rest.strip()

        def numbers(count, usage, whole=False):
            try:
                got = [int(x) if whole else float(x) for x in rest.split()]
            except ValueError:
                got = []
            if len(got) not in count or not all(math.isfinite(x) for x in got):
                raise Failure(usage)
            return got

        # First what may be wrong with the line, and what takes time (a
        # scale file is read): the keys are not kept waiting for that.
        value = None
        if word == "patch":
            value = patch_named(rest, self.sound.patches)
        elif word == "match":
            value = a_match(*numbers((1,), "match: 0 to 1"))
        elif word == "volume":
            (value,) = numbers((1,), "volume: a number")
        elif word == "pressure" and rest not in ("on", "off"):
            value = a_depth(*numbers((1,), "pressure: on, off, or the depth it counts from, 0 "
                                     "to %d" % (DEPTH_MAX - 1), whole=True))
        elif word == "equal":
            got = numbers((1, 2), "equal: how many steps, and perhaps the period in cents")
            if got[0] != int(got[0]):
                raise Failure("equal: a whole number of steps")
            value = Equal(int(got[0]), *got[1:])
        elif word == "scale":
            if not rest:
                raise Failure("scale: a Scala scale file")
            value = read_scale(rest, self.synth)
        elif word == "layout":
            value = a_layout(rest)
        elif word == "steps":
            value = a_steps(numbers((2,), "steps: two whole numbers", whole=True))
        elif word == "base":
            value = a_base(*numbers((1,), "base: a note (60 is middle C)"))
        elif word not in ("", "quit", "help", "patches", "pressure", "panic", "show", "hub"):
            raise Failure("%s: not a word here (`help` lists them)" % word)

        with self.lock:
            if word == "quit":
                self.quit = True
            elif word == "help":
                self.out.say(HELP)
            elif word == "patches":
                self.out.say("  ".join("%d %s" % (i, patch.strip())
                                       for i, patch in enumerate(self.sound.patches)))
            elif word == "patch":
                self.patch = value
                self.tell("patch %d" % value)
                self.show_sound()
            elif word == "match":
                self.match = value
                self.tell("match " + number(value))
                self.show_sound()
            elif word == "volume":
                self.volume = value
                self.tell("volume " + number(value))
                self.show_sound()
            elif word == "pressure":
                if rest != "off" and not self.can_press:
                    raise Failure("the tiles were left alone (--no-pressure), so they do not say "
                                  "how far down a key is: start again without it")
                self.press_from = value             # None: each tile's `hi`
                self.pressing = rest != "off"
                for at, k in self.held.items():
                    if k[1] and k[2] and not self.pressing:
                        k[2] = 0.0
                        self.tell("press %d 0" % key_id(at))
                self.show_sound()
            elif word == "panic":
                self.silence()
            elif word == "show":
                self.show()
                self.show_sound()
            elif word:
                own = dict(self.own)
                if word in ("equal", "scale"):
                    own["tuning"] = value
                elif word == "layout":
                    own["layout"], own["steps"] = value, None
                elif word == "steps":
                    own["steps"] = value            # they are the layout until one is named
                elif word == "base":
                    own["base"] = value
                else:
                    own = dict.fromkeys(own)        # hub: nothing is chosen here
                self.own = own
                if not self.replan():
                    self.show()


# ------------------------------------------------------- with the hub ---

class Model(monitor.Model):
    """monitor.py's, with a voice that hears of every change."""

    def __init__(self, voice):
        super().__init__()
        self.voice = voice

    def stream(self, text):
        super().stream(text)
        self.voice.keys(self)

    def offline(self, why):
        super().offline(why)
        self.voice.keys(self)

    def take_tiles(self, lines):
        new = super().take_tiles(lines)
        self.voice.keys(self)
        return new

    def take_info(self, n, lines):
        again = super().take_info(n, lines)
        self.voice.keys(self)
        return again

    def take_settings(self, lines, layout):
        super().take_settings(lines, layout)
        self.voice.settings(self.settings, self.layout)


class Session(monitor.Session):
    """monitor.py's, which asks as well where each tile's notes begin."""

    def posmodes(self):
        super().posmodes()
        voice = self.model.voice
        if not voice.wants_hi():
            return
        # With the settings, and when there is a tile that has not said.
        if self.rounds % monitor.SETTINGS_EVERY and \
                all(n in voice.hi for n in self.model.numbers()):
            return
        try:
            lines = self.ask("tget all hi")
        except HubError as e:
            lines = e.lines             # no tiles; or the ones that answered
        found = (re.fullmatch(r"tile (\d+): hi = (\d+)", text) for text in lines)
        voice.his({int(m.group(1)): int(m.group(2)) for m in found if m})


def typed_lines(over, fd=0):
    """The lines typed at the terminal, until they end or `over` says so."""
    held = b""
    try:
        if os.isatty(fd) and os.tcgetpgrp(fd) != os.getpgrp():
            return                      # in the background: the terminal is somebody else's
        while not over():
            if not select.select([fd], [], [], 0.2)[0]:
                continue
            piece = os.read(fd, 4096)
            if not piece:
                return
            held += piece
            while b"\n" in held:
                line, _, held = held.partition(b"\n")
                yield line.decode("utf-8", "replace")
    except (OSError, ValueError):
        return                          # there is no standard input


def desk(lines, voice, out):
    """What is typed while it plays, a line at a time, from a generator
    of lines."""
    with contextlib.closing(lines):
        for text in lines:
            try:
                voice.typed(text)
            except Failure as e:
                out.say(f"error: {e}")
            if voice.quit:
                return


# ---------------------------------------------------------------- main ---

class Out(flash_tile.Out):
    """One line at a time: here the keys, the synth and the typed lines
    each have a thread that may say something."""

    def __init__(self, stream, verbose):
        super().__init__(stream, verbose)
        self.one = threading.Lock()

    def say(self, text):
        with self.one:
            super().say(text)


def parse(argv):
    p = argparse.ArgumentParser(
        description="Play the keyboard through the computer: the hub's keys in, and the sound "
                    "of the synth in synth/ out.",
        epilog="The top of this file says what it does to the hub and the tiles, and `help`, "
               "typed while it plays, what can be changed then.")
    p.add_argument("--port", help="the hub's serial port (default: found by its USB ID)")
    p.add_argument("--patch", metavar="NAME",
                   help="the sound, by name or number (default %s; `synthsim -l` lists them)"
                        % PATCH)
    p.add_argument("--match", type=float, default=1.0, metavar="X",
                   help="how far the sound's partials are moved onto the tuning, 0 to 1 "
                        "(default 1)")
    p.add_argument("--volume", type=float, metavar="X",
                   help="how loud: 1 is the synth's own, and what is too loud is held back")
    tuning = p.add_mutually_exclusive_group()
    tuning.add_argument("--equal", type=int, metavar="N",
                        help="N equal steps to the period, and not the hub's tuning")
    tuning.add_argument("--scale", metavar="FILE", help="a Scala scale file (.scl)")
    p.add_argument("--period", type=float, metavar="CENTS",
                   help="the period of --equal (default 1200)")
    layout = p.add_mutually_exclusive_group()
    layout.add_argument("--layout", choices=LAYOUTS,
                        help="a named layout, worked out for the tuning that plays")
    layout.add_argument("--steps", type=int, nargs=2, metavar=("A", "B"),
                        help="the layout's two steps, in steps of the tuning")
    p.add_argument("--base", type=float, metavar="NOTE",
                   help="the note of the first key (60 is middle C)")
    p.add_argument("--no-pressure", action="store_true",
                   help="do not tell the sound how far down a key is")
    p.add_argument("--press-from", type=int, metavar="DEPTH",
                   help="the depth (0 to %d) that pressure counts from (default: each tile's "
                        "`hi`)" % (DEPTH_MAX - 1))
    p.add_argument("--player", metavar="COMMAND",
                   help="the program that takes the sound ({rate} in it is the rate)")
    p.add_argument("--no-sound", action="store_true", help="nobody takes the sound")
    p.add_argument("--wav", metavar="FILE", help="write what is played to a WAV file as well")
    p.add_argument("--rate", type=int, default=48000, metavar="HZ",
                   help="samples a second (default 48000)")
    p.add_argument("--bank", metavar="FILE",
                   help="a file of DX7 voices (.syx): its voices are the patches then")
    p.add_argument("--synth", default=SYNTHSIM, metavar="PROGRAM",
                   help="the synth (default: build/host/synthsim)")
    p.add_argument("--page", action="store_true", help="serve monitor.py's page as well")
    p.add_argument("--http-port", type=int, default=monitor.HTTP_PORT, metavar="N",
                   help="where --page serves it (default %d; 0: any free one)" % monitor.HTTP_PORT)
    p.add_argument("-v", "--verbose", action="store_true",
                   help="show every console command and its answer, and every line to the synth")
    opt = p.parse_args(argv)
    if opt.period is not None and opt.equal is None:
        p.error("--period goes with --equal")
    if opt.no_sound and opt.player is not None:
        p.error("--player or --no-sound: one of them")
    if opt.no_pressure and opt.press_from is not None:
        p.error("--press-from or --no-pressure: one of them")
    if not 8000 <= opt.rate <= 192000:
        p.error("--rate: 8000 to 192000")
    # The tiles are left alone if nothing here needs their keys' depth.
    opt.keep_posmode = opt.no_pressure and not opt.page
    return opt


def chosen(opt):
    """What the options choose of tuning, layout and base."""
    own = {"tuning": None, "layout": opt.layout, "steps": None, "base": None}
    if opt.equal is not None:
        own["tuning"] = Equal(opt.equal, *([] if opt.period is None else [opt.period]))
    if opt.scale is not None:
        own["tuning"] = read_scale(opt.scale, opt.synth)
    if opt.steps is not None:
        own["steps"] = a_steps(opt.steps)
    if opt.base is not None:
        own["base"] = a_base(opt.base)
    a_match(opt.match)
    if opt.volume is not None and not math.isfinite(opt.volume):
        raise Failure("volume: a number")
    if opt.press_from is not None:
        a_depth(opt.press_from)
    return own


def main(argv=None, open_port=flash_tile.open_port, find_hub=flash_tile.find_hub, stream=None,
         stop=None, sound=Sound, typed=typed_lines):
    opt = parse(argv)
    out = Out(stream or sys.stdout, opt.verbose)
    asked = stop or monitor.on_signals()
    box = server = None
    try:
        own = chosen(opt)
        box = sound(opt, out)
        voice = Voice(box, out, opt, own)
        model = Model(voice)
        feed = monitor.Feed(model)
        if opt.page:
            server = monitor.serve(feed, opt.http_port)
    except Failure as e:
        out.say(f"error: {e}")
        if box:
            box.close(at_once=True)
        return 1
    if server:
        out.say("the page: http://127.0.0.1:%d/" % server.server_address[1])
    out.say("the sound: %s, %s%s" % (box.patches[voice.patch].strip(),
                                    "into " + box.takes[0] if box.takes
                                    else "which nobody takes (--no-sound)",
                                    " and " + opt.wav if opt.wav else ""))
    out.say("`help` and Enter lists what can be typed here; Ctrl-C ends")
    over = threading.Event()
    lines = typed(over.is_set)
    at_desk = threading.Thread(target=desk, args=(lines, voice, out), name="desk", daemon=True)
    at_desk.start()
    code, at_once = 0, False
    try:
        monitor.watch(opt, model, feed, out, open_port, find_hub,
                      lambda: asked() or voice.quit or not box.alive(), Session)
    except KeyboardInterrupt:
        out.say("stopped at once: `depth`, `events` and the tiles' `posmode` are as they "
                "were left")
        code, at_once = 130, True
    finally:
        over.set()
        at_desk.join(2.0)
        feed.close()
        if server:
            server.shutdown()
            server.server_close()
        trouble = None if at_once else box.trouble()
        played = box.close(at_once)
    if trouble:
        out.say("error: " + trouble)
        return 1
    if played:
        out.say(played)
    if code == 0:
        out.say("stopped")
    return code


if __name__ == "__main__":
    sys.exit(main())
