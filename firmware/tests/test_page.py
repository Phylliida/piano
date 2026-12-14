#!/usr/bin/env python3
"""pianotool's page in a real browser.

    python3 tests/test_page.py          (or: make test-page)

test_pianotool.py asks the page's server what a browser would ask, and
knows nothing of what the page's own script does with the answers. Here a
browser has the page: Firefox, with no window, told what to click and
asked what it shows over its Marionette port (the one its own tests use).
pianotool is started as a person starts it, with tests/hubsim.c behind a
pseudo-terminal for a hub, so the seconds here are real ones.

Where there is no `firefox` this is skipped. FIREFOX names another one;
SHOTS names a directory to leave pictures of the page in.
"""
import base64
import json
import math
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import test_monitor     # noqa: E402
import test_pianotool   # noqa: E402
import test_play        # noqa: E402
import test_update      # noqa: E402

FIREFOX = os.environ.get("FIREFOX") or shutil.which("firefox")
SHOTS = os.environ.get("SHOTS")
ENTER = ""        # the key, as WebDriver names it
UP, DOWN = "\ue013", "\ue015"
HOME, END, LEFT, ESCAPE = "\ue011", "\ue010", "\ue012", "\ue00c"
BACKSPACE = "\ue003"
ELEMENT = "element-6066-11e4-a52e-4f735466cecf"     # an element, as WebDriver names one
LOG = "document.querySelector('#log').textContent"

# The Sound tab: its controls, and what is asked of the page about it.
SOUND = ("patch", "volume", "match", "equal", "period", "layout", "step-a", "step-b", "base")
HAS = "return document.querySelector(arguments[0]).textContent === arguments[1]"
VALUE = "return document.getElementById(arguments[0]).value === arguments[1]"
SELECT = "document.getElementById(arguments[0]).select()"
PRESSURE = ("return [document.querySelector('#pressure').checked, "
            "document.querySelector('#pressure').disabled]")
SOUNDS = "return document.querySelector('#sounds').textContent.startsWith('The sound is %s')"
LET_GO = "return document.querySelector('#struck').textContent.endsWith(', let go')"
SILENT = "return document.querySelector('#level i').style.width === '0%'"
OVER = "return document.querySelector('#level.over') !== null"
# A script of the page's own kind, which so gets at what the page's script has.
SCRIPT = ("const script = document.createElement('script');"
          "script.textContent = arguments[0];"
          "document.head.append(script);")
# What goes wrong in the page's script from now on is kept.
WATCH = """{
  const all = document.documentElement;
  all.dataset.wrong = "";
  addEventListener("error", e => { all.dataset.wrong += e.message + "\\n"; });
  addEventListener("unhandledrejection", e => { all.dataset.wrong += e.reason + "\\n"; });
}"""
# What goes to each of the two loudspeakers: hear() says the most of it just now.
EARS = """
const split = audio.createChannelSplitter(2);
node.connect(split);
const ears = [0, 1].map(channel => {
  const ear = audio.createAnalyser();
  split.connect(ear, channel);
  return ear;
});
function hear() {
  document.documentElement.dataset.ears = JSON.stringify(ears.map(ear => {
    const wave = new Float32Array(ear.fftSize);
    ear.getFloatTimeDomainData(wave);
    return wave.reduce((most, x) => Math.max(most, Math.abs(x)), 0);
  }));
}
"""
HEARD = "return JSON.parse(document.documentElement.dataset.ears)"
ROUNDED = ": so loud that the instrument rounds it off (a lower volume keeps the sound as it is)"
CLASSES = "return [...document.querySelectorAll('#voiced span')].map(s => s.className)"
# What the keys play: whether each of its controls can be used.
PLAN = ("return [...document.querySelectorAll('#plan input, #plan select, #plan button, "
        "#as-hub')].map(e => !e.matches(':disabled'))")

# A file is chosen for the scale: its name, what is in it, and so many bytes
# of a comment after that. (As the browser's own window for it would, which
# no test can use.)
CHOOSE = """
const file = document.querySelector('#scale-file');
const chosen = new DataTransfer();
const bytes = Uint8Array.from(arguments[1], c => c.charCodeAt(0));
chosen.items.add(new File([bytes, '!'.repeat(arguments[2])], arguments[0]));
file.files = chosen.files;
file.dispatchEvent(new Event('change'));
"""


# The last: its sound is made and is not heard, so a test disturbs nobody.
PREFS = (("browser.shell.checkDefaultBrowser", "false"),
         ("browser.aboutwelcome.enabled", "false"),
         ("datareporting.policy.dataSubmissionEnabled", "false"),
         ("app.update.auto", "false"),
         ("media.volume_scale", '"0"'))


class Firefox:
    """A Firefox with no window and a profile of its own, and the few
    things of Marionette that are needed to use a page."""

    def __init__(self):
        self.dir = tempfile.mkdtemp(prefix="pianotool-firefox-")
        profile = os.path.join(self.dir, "profile")
        os.mkdir(profile)
        with socket.socket() as s:
            s.bind(("127.0.0.1", 0))
            port = s.getsockname()[1]
        with open(os.path.join(profile, "user.js"), "w") as f:
            for name, value in (("marionette.port", port),) + PREFS:
                f.write('user_pref("%s", %s);\n' % (name, value))
        self.log = open(os.path.join(self.dir, "log.txt"), "wb")
        # a home of its own: it writes nothing into the person's
        self.child = subprocess.Popen(
            [FIREFOX, "--headless", "--marionette", "--no-remote", "--profile", profile,
             "--width", "1100", "--height", "800", "about:blank"],
            env=dict(os.environ, HOME=self.dir), stdin=subprocess.DEVNULL, stdout=self.log,
            stderr=subprocess.STDOUT, start_new_session=True)
        self.s = None
        try:
            until = time.monotonic() + 60
            while self.s is None:
                try:
                    self.s = socket.create_connection(("127.0.0.1", port), 1)
                except OSError:
                    if self.child.poll() is not None or time.monotonic() > until:
                        raise AssertionError("firefox did not start: see " + self.log.name)
                    time.sleep(0.1)
            self.s.settimeout(60)
            self.buf = b""
            self.count = 0
            self.take()                 # it says what it is
            self.call("WebDriver:NewSession", {})
        except BaseException:
            self.close(keep=True)
            raise

    def take(self):
        """One message: its length, a colon, and so many bytes of JSON."""
        while b":" not in self.buf:
            self.buf += self.more()
        length, _, rest = self.buf.partition(b":")
        while len(rest) < int(length):
            rest += self.more()
        self.buf = rest[int(length):]
        return json.loads(rest[:int(length)])

    def more(self):
        data = self.s.recv(65536)
        if not data:
            raise AssertionError("firefox has gone")
        return data

    def call(self, name, params):
        self.count += 1
        data = json.dumps([0, self.count, name, params]).encode()
        self.s.sendall(b"%d:%s" % (len(data), data))
        kind, count, error, result = self.take()
        assert (kind, count) == (1, self.count), (kind, count)
        if error:
            raise AssertionError("%s: %s" % (name, error.get("message", error)))
        return result

    def go(self, url):
        """To another page. (Not to another tab of the page that is there:
        for that nothing is loaded.)"""
        self.loaded(lambda: self.call("WebDriver:Navigate", {"url": url}))

    def again(self):
        """The page is loaded once more, as the button of the browser does it."""
        self.loaded(lambda: self.call("WebDriver:Refresh", {}))

    def loaded(self, load):
        """Firefox may say that it is at a page while the one before is still
        there (it does when both addresses end in the same #tab). So the one
        that is there gets a mark, and what is waited for is a page with none."""
        self.right()
        self.js("document.documentElement.dataset.old = '1'")
        load()
        self.until("const all = document.documentElement;"
                   "return all && !all.dataset.old && document.readyState === 'complete'")
        self.js(SCRIPT, WATCH)

    def right(self):
        """Nothing went wrong in the script of the page that is there, since
        soon after it was loaded."""
        wrong = self.js("return document.documentElement.dataset.wrong || ''")
        if wrong:
            raise AssertionError("the page's script went wrong: " + wrong)

    def js(self, script, *args):
        """What a piece of the page's own language gives, run in the page."""
        return self.call("WebDriver:ExecuteScript", {"script": script, "args": list(args)})["value"]

    def text(self, css):
        return self.js("return document.querySelector(arguments[0]).textContent", css)

    def has(self, css):
        return self.js("return document.querySelector(arguments[0]) !== null", css)

    def element(self, css):
        found = self.call("WebDriver:FindElement", {"using": "css selector", "value": css})
        return list(found["value"].values())[0]

    def click(self, css):
        """As a person does: one that is covered or disabled is not clicked."""
        self.call("WebDriver:ElementClick", {"id": self.element(css)})

    def keys(self, css, text):
        self.call("WebDriver:ElementSendKeys", {"id": self.element(css), "text": text})

    def hold(self, css, right):
        """The mouse goes down on an element, so far to the right of its
        middle, and stays down."""
        self.js("document.querySelector(arguments[0]).scrollIntoView({block: 'center'})", css)
        self.mouse([{"type": "pointerMove", "duration": 0, "x": right, "y": 0,
                     "origin": {ELEMENT: self.element(css)}},
                    {"type": "pointerDown", "button": 0}])

    def let_up(self):
        self.mouse([{"type": "pointerUp", "button": 0}])

    def mouse(self, actions):
        self.call("WebDriver:PerformActions", {"actions": [{
            "type": "pointer", "id": "mouse", "parameters": {"pointerType": "mouse"},
            "actions": actions}]})

    def until(self, script, *args, seconds=30.0):
        end = time.monotonic() + seconds
        while True:
            value = self.js(script, *args)
            if value:
                return value
            if time.monotonic() > end:
                raise AssertionError("the page never had it: " + script)
            time.sleep(0.05)

    def shot(self, name):
        if SHOTS:
            data = self.call("WebDriver:TakeScreenshot", {"full": True})["value"]
            with open(os.path.join(SHOTS, name + ".png"), "wb") as f:
                f.write(base64.b64decode(data))

    def close(self, keep=False):
        try:
            if self.s is not None:
                self.s.settimeout(5)
                self.call("Marionette:Quit", {"flags": ["eForceQuit"]})
        except (AssertionError, OSError, ValueError):
            pass
        if self.s is not None:
            self.s.close()
        try:
            self.child.wait(10)
        except subprocess.TimeoutExpired:
            os.killpg(self.child.pid, signal.SIGKILL)
            self.child.wait()
        self.log.close()
        if not keep:
            shutil.rmtree(self.dir, ignore_errors=True)


# what the page inside the Keyboard tab has
KEYBOARD = "document.querySelector('iframe').contentDocument"
STATE = "return document.querySelector('#state').textContent === '%s'"


@test_pianotool.REAL
@unittest.skipUnless(FIREFOX, "there is no firefox")
class InABrowser(test_pianotool.PageRun, test_update.Case):
    @classmethod
    def setUpClass(cls):
        cls.ff = Firefox()
        cls.addClassCleanup(cls.ff.close)

    def open(self, tiles=3, *argv):
        """pianotool with a keyboard, and its page in the browser."""
        w = self.start(3, cables=test_monitor.CORNER) if tiles == 3 else self.start(tiles)
        self.port = self.begin(*argv)
        self.hello()
        self.ff.go("http://127.0.0.1:%d/" % self.port)
        self.addCleanup(self.ff.right)
        return w

    def end(self):
        self.child.send_signal(signal.SIGINT)
        self.assertEqual(self.finish(), 0, self.out)

    def keyboard(self, connected, keys=None):
        """Wait until the Keyboard tab shows a hub (or none), and so many
        keys that sound."""
        ff = self.ff
        ff.until("return %s.readyState === 'complete'" % KEYBOARD)
        ff.until("return (%s.querySelector('#link').className === 'up') === %s"
                 % (KEYBOARD, "true" if connected else "false"))
        if keys is not None:
            ff.until("return %s.querySelectorAll('g.on').length === %d" % (KEYBOARD, keys))

    def test_the_keyboard_and_a_look_at_the_programs(self):
        ff = self.ff
        w = self.open()
        # the keyboard is what one sees first, and it lives in its frame
        self.assertEqual(ff.js("return document.querySelector('nav button.on').dataset.tab"),
                         "keyboard")
        self.assertEqual(ff.js("return %s.title" % KEYBOARD), "piano monitor")
        self.keyboard(True, 0)
        w.after(100, lambda: w.pipe("v 2 7 65535 30"))
        self.keyboard(True, 1)
        ff.shot("keyboard")

        ff.click("nav button[data-tab=programs]")
        self.assertEqual(ff.js("return location.hash"), "#programs")
        self.assertEqual((ff.text("#name"), ff.text("#state"), ff.text("#said"), ff.text("#busy")),
                         ("Nothing was run yet", "", "", ""))
        self.assertTrue(ff.js("return document.querySelector('#stop').disabled"))
        self.assertFalse(ff.has("#reply.on") or ff.has("#refused.on") or ff.has("#gone.on"))
        ff.click("button[data-job='update --check']")
        ff.until(STATE % "done")
        job = test_pianotool.job_of(self.port)
        self.assertEqual((job["job"], job["code"], len(job["lines"])), ("update --check", 0, 8))
        self.assertEqual(ff.text("#said"), "\n".join(job["lines"]))
        self.assertEqual((ff.text("#name"), ff.text("#busy")), ("update --check", ""))
        self.assertTrue(ff.js("return document.querySelector('#stop').disabled"))
        self.assertFalse(ff.js("return document.querySelector('button.job').disabled"))
        ff.shot("look")

        # the tab is where it was when the page is loaded again, and so is the job
        ff.again()
        self.assertEqual(ff.js("return document.querySelector('nav button.on').dataset.tab"),
                         "programs")
        ff.until(STATE % "done")
        self.assertEqual(ff.text("#said"), "\n".join(job["lines"]))
        ff.click("nav button[data-tab=keyboard]")
        self.keyboard(True)
        self.end()

    def test_the_hubs_first_program_from_its_line(self):
        """The hub's first program goes over USB to a chip in its ROM, and
        none is here: the page shows what `hub --check` makes of this
        computer, which changes nothing. Its button is looked at and not
        pressed: a test writes to nothing that happens to be plugged in."""
        ff = self.ff
        self.open(1)
        ff.click("nav button[data-tab=programs]")
        self.assertEqual(
            ff.js("return [...document.querySelectorAll('button.job')]"
                  ".map(b => [b.dataset.job, b.textContent])"),
            [["update --check", "Look"], ["update", "Update"],
             ["hub", "First program, the hub"], ["flash --blank", "First program, all tiles"],
             ["flash", "First program, one tile"]])
        self.assertIn("hub --check looks at a hub in its ROM and changes nothing",
                      " ".join(ff.text("#how").split()))
        ff.keys("#words", "hub --check" + ENTER)
        ff.until("return ['done', 'ended with an error'].includes("
                 "document.querySelector('#state').textContent)")
        job = test_pianotool.job_of(self.port)
        self.assertEqual((job["job"], ff.text("#name")), ("hub --check", "hub --check"))
        self.assertEqual(ff.text("#said"), "\n".join(job["lines"]))
        self.assertRegex(job["lines"][0],
                         "^program: the hub's factory file inside this program, 258048 bytes: ")
        if job["code"] == 1:                    # as it is, unless a hub in its ROM is here
            self.assertRegex(job["lines"][-1], "^error: no hub in its ROM is on USB: ")
            self.assertEqual(ff.text("#state"), "ended with an error")
        else:
            self.assertEqual((job["code"], job["lines"][-1]),
                             (0, "--check: nothing was changed"))
        ff.shot("hub")
        # and the keyboard is back
        ff.click("nav button[data-tab=keyboard]")
        self.keyboard(True)
        self.end()

    def test_what_is_refused_a_question_and_stop(self):
        ff = self.ff
        self.open(1)
        ff.click("nav button[data-tab=programs]")
        ff.keys("#words", "update --frob" + ENTER)
        ff.until("return document.querySelector('#refused.on') !== null")
        self.assertRegex(ff.text("#refused"), r"^usage: pianotool update \[-h\](.|\n)*"
                         r"\npianotool update: error: unrecognized arguments: --frob$")
        self.assertEqual(ff.text("#name"), "Nothing was run yet")
        ff.shot("refused")

        # a job that asks: the question is there to be answered
        ff.js("document.querySelector('#words').value = ''")
        ff.keys("#words", "  flash   --rom ")
        ff.click("#run")
        ff.until("return document.querySelector('#reply.on') !== null")
        self.assertFalse(ff.has("#refused.on"))
        job = test_pianotool.job_of(self.port)
        self.assertEqual(job["job"], "flash --rom")
        question = ff.text("#question")
        self.assertEqual(question, job["question"])
        self.assertRegex(question, r"^The tile has to be put into its ROM bootloader by hand: "
                         r"(.|\n)*\nPress Enter when you are ready to do it: $")
        self.assertEqual(ff.js("return document.activeElement.id"), "typed")
        self.assertEqual((ff.text("#name"), ff.text("#state"), ff.text("#busy")),
                         ("flash --rom", "runs", "flash --rom"))
        self.assertTrue(ff.js("return [...document.querySelectorAll('button.job, #run')]"
                              ".every(b => b.disabled)"))
        ff.shot("question")
        ff.keys("#typed", "yes" + ENTER)
        ff.until("return document.querySelector('#said').textContent.includes(arguments[0])",
                 question + "yes")
        # the next question has a line of its own to be answered in
        ff.until("return document.querySelector('#question').textContent.startsWith("
                 "'The cables are quiet for 30 s.')")
        self.assertEqual(ff.js("return document.querySelector('#typed').value"), "")
        self.assertEqual(ff.js("return document.activeElement.id"), "typed")
        # while the job runs, the other tab has no keyboard to show
        ff.click("nav button[data-tab=keyboard]")
        self.keyboard(False)
        self.assertEqual(ff.text("#busy"), "flash --rom")
        ff.click("nav button[data-tab=programs]")
        ff.click("#stop")
        ff.until(STATE % "stopped")
        self.assertEqual(test_pianotool.job_of(self.port)["code"], 130)
        self.assertTrue(ff.js("return document.querySelector('#stop').disabled"))
        self.assertFalse(ff.js("return document.querySelector('button.job').disabled"))
        self.assertEqual(ff.text("#busy"), "")
        ff.shot("stopped")
        self.end()

    def log(self, ending):
        """What the console's log shows, once it ends so."""
        self.ff.until("return %s.endsWith(arguments[0])" % LOG, ending)
        return self.ff.js("return " + LOG)

    def test_the_console(self):
        ff = self.ff
        self.open(3)
        ff.click("nav button[data-tab=console]")
        self.assertEqual(ff.js("return [location.hash, document.activeElement.id]"),
                         ["#console", "command"])
        self.assertEqual(ff.text("#held"), "")
        ff.keys("#command", "version" + ENTER)
        log = self.log("\nok\n")
        self.assertRegex(log, r"^> version\npiano hub, firmware \w+, protocol \d+, id \w+\nok\n$")
        self.assertEqual(ff.js("return document.querySelector('#command').value"), "")
        ff.keys("#command", ENTER)                      # nothing: nothing is sent
        ff.keys("#command", "   " + ENTER)
        ff.keys("#command", "  frob 1 " + ENTER)
        wrong = "> frob 1\nerror: no such command (try help)\n"
        self.assertEqual(self.log(wrong), log + wrong)
        self.assertEqual(ff.js("return [...document.querySelectorAll('#log span')]"
                               ".map(s => s.className)"), ["typed", "", "typed", "not"])
        ff.keys("#command", "t\u00efles" + ENTER)
        refused = ("> t\u00efles\n(the console takes one line of letters, digits and signs "
                   "(ASCII))\n")
        log = self.log(refused)
        self.assertEqual(ff.js("return document.querySelector('#log').lastChild.className"), "not")
        ff.shot("console")

        # two at once: each answer is under its line, whichever came first
        ff.js("const c = document.querySelector('#command'), f = document.querySelector('#line');"
              "c.value = 'help'; f.requestSubmit(); c.value = 'bridge 9600'; f.requestSubmit();"
              "c.value = 'get base'; f.requestSubmit();")
        more = self.log("> get base\nbase = 48\nok\n")[len(log):]
        self.assertRegex(more, r"^> help\n(.+\n){20,}ok\n> bridge 9600\n\(`bridge` turns the "
                         r"hub's serial port into a UART .*\)\n> get base\nbase = 48\nok\n$")

        # the arrows: what was sent before
        seen = []
        for key in (UP, UP, UP, UP, UP, UP, UP, UP, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN, DOWN):
            ff.keys("#command", key)
            seen.append(ff.js("return document.querySelector('#command').value"))
        lines = ["version", "frob 1", "t\u00efles", "help", "bridge 9600", "get base"]
        self.assertEqual(seen, lines[::-1] + ["version"] * 2 + lines[1:] + ["", ""])
        ff.keys("#command", UP + ENTER)
        self.log("> get base\nbase = 48\nok\n> get base\nbase = 48\nok\n")
        ff.keys("#command", UP)                         # and that one is there once
        ff.keys("#command", UP)
        self.assertEqual(ff.js("return document.querySelector('#command').value"), "bridge 9600")
        ff.js("document.querySelector('#command').value = ''")
        ff.keys("#command", "x" * 170)                  # no more than the hub takes
        self.assertEqual(ff.js("return document.querySelector('#command').value"), "x" * 159)
        ff.js("document.querySelector('#command').value = ''")

        # a job has the hub, and the console says so
        ff.click("nav button[data-tab=programs]")
        ff.keys("#words", "flash --rom" + ENTER)
        ff.until("return document.querySelector('#reply.on') !== null")
        ff.click("nav button[data-tab=console]")
        busy = "`flash --rom` has the hub: the console is free when it is done"
        self.assertEqual(ff.text("#held"), busy)
        ff.keys("#command", "tiles" + ENTER)
        self.log("> tiles\n(%s)\n" % busy)
        ff.click("nav button[data-tab=programs]")
        ff.click("#stop")
        ff.until(STATE % "stopped")
        ff.click("nav button[data-tab=console]")
        ff.until("return document.querySelector('#held').textContent === ''")
        ff.keys("#command", "tiles" + ENTER)
        log = self.log("\n3 tiles\nok\n")
        self.assertRegex(log, r"> tiles\n0 \w+ at 0,0 [^\n]+\n1 [^\n]+\n2 [^\n]+\n3 tiles\nok\n$")

        # the log does not grow for ever
        ff.js("const log = document.querySelector('#log');"
              "while (log.childNodes.length < 2000) log.prepend(document.createElement('span'));"
              "log.firstChild.textContent = 'the oldest\\n';")
        ff.keys("#command", "get base" + ENTER)
        log = self.log("> get base\nbase = 48\nok\n")
        self.assertEqual(ff.js("return document.querySelector('#log').childNodes.length"), 2000)
        self.assertNotIn("the oldest", log)

        # and when pianotool has gone
        self.end()
        ff.until("return document.querySelector('#gone.on') !== null")
        ff.keys("#command", "version" + ENTER)
        self.assertEqual(self.log("> version\n(pianotool does not answer)\n")[:len(log)], log)

    def test_an_update_and_the_end(self):
        ff = self.ff
        w = self.open()
        ff.click("nav button[data-tab=programs]")
        ff.click("button[data-job='update']")
        ff.until(STATE % "runs")
        ff.until("return /^(tile [0-9a-f]{8}|the hub): \\d+ of \\d+ bytes$/.test("
                 "document.querySelector('#said').textContent.split('\\n').pop())")
        ff.shot("update")
        ff.until(STATE % "done", seconds=120)
        job = test_pianotool.job_of(self.port)
        self.assertEqual(job["code"], 0)
        self.assertRegex(job["lines"][-1], "^done: 3 tiles now run version ")
        self.assertEqual(ff.text("#said"), "\n".join(job["lines"]))
        # the keyboard is back, and plays
        ff.click("nav button[data-tab=keyboard]")
        self.keyboard(True, 0)
        w.after(100, lambda: w.pipe("v 1 9 65535 30"))
        self.keyboard(True, 1)
        # pianotool ends: the page says so, and keeps what it has
        self.end()
        self.assertEqual([w.chip(node).slot for node in (0, 1, 2, "h")], ["b"] * 4)
        ff.click("nav button[data-tab=programs]")
        ff.until("return document.querySelector('#gone.on') !== null")
        self.assertEqual(ff.text("#said"), "\n".join(job["lines"]))
        ff.shot("gone")
        # it is started again: the page is that run's from then on, and can ask it
        self.launch("--http-port", str(self.port))
        self.assertEqual(self.said(), "the page: http://127.0.0.1:%d/   (Ctrl-C ends)" % self.port)
        ff.until("return document.querySelector('#gone.on') === null && "
                 "document.querySelector('#name').textContent === 'Nothing was run yet'")
        self.assertEqual(ff.js("return location.hash"), "#programs")
        self.assertEqual(ff.text("#said"), "")
        ff.click("button[data-job='update --check']")
        ff.until(STATE % "done")
        self.assertFalse(ff.has("#refused.on"))
        said = ff.text("#said").split("\n")
        self.assertEqual(len([line for line in said if line.endswith(", which is this build")]), 4)
        self.assertEqual(said[-1], "--check: nothing was changed")
        self.end()

    # -- the Sound tab

    def sound_tab(self):
        """The Sound tab, once pianotool has said how the voice is."""
        self.ff.click("nav button[data-tab=sound]")
        self.ff.until("return document.querySelector('#patch').options.length > 0")

    def controls(self):
        """What the Sound tab's controls show, in the order of SOUND."""
        return self.ff.js("return arguments[0].map(name => document.getElementById(name).value)",
                          list(SOUND))

    def voice(self):
        """What plays, and the sound, as pianotool itself has them."""
        status, said = test_pianotool.send(self.port, "/voice", "show")
        self.assertEqual(status, 200, said)
        return said.splitlines()

    def in_words(self, line):
        """A line for the voice, from somewhere else than this page."""
        status, said = test_pianotool.send(self.port, "/voice", line)
        self.assertEqual(status, 200, said)

    def hub_number(self, w, tile):
        """The number the hub has for a tile of the rig."""
        state = json.loads(self.get(self.port, "/state")[1])
        return next(t["n"] for t in state["tiles"] if t["id"] == w.ids[tile])

    def shows(self, css, text):
        """Wait until that is what a piece of the page says."""
        try:
            self.ff.until(HAS, css, text, seconds=10)
        except AssertionError:
            self.assertEqual(self.ff.text(css), text)
            raise

    def key(self, w, depth, ms, least):
        """Key 7 of tile 2 goes so far down in so many ms: wait until the page
        has the key down, and at least so deep."""
        w.after(50, lambda: w.pipe("v 2 7 %d %d" % (depth, ms)))
        self.ff.until("const deep = document.querySelector('#deep-is').textContent;"
                      "return deep !== '' && Number(deep) >= arguments[0]", least)

    def let_go(self, w):
        """And up again: wait until the page has that, and until no more is heard."""
        w.after(50, lambda: w.pipe("v 2 7 0 50"))
        self.ff.until(LET_GO)
        self.ff.until(SILENT)

    def loudest(self):
        """The most the sound made since a key was struck last, once that
        grows no more."""
        before, end = None, time.monotonic() + 20
        while True:
            most = float(self.ff.js("return document.querySelector('#loud').dataset.most"))
            if most == before:
                return most
            self.assertLess(time.monotonic(), end)
            before = most
            time.sleep(0.3)

    def test_the_sound_and_how_a_key_is_struck(self):
        ff = self.ff
        w = self.open()
        self.sound_tab()
        self.assertEqual(ff.js("return [location.hash, "
                               "document.querySelectorAll('nav button.on').length]"), ["#sound", 1])
        # there is no sound until it is asked for. What a key does is shown all the same
        self.assertEqual((ff.text("#speaker"), ff.text("#loud"), ff.text("#struck")),
                         ("Turn the sound on", "the sound is off", "none yet"))
        self.assertRegex(ff.text("#sounds"), r"^The sound is off\. The button at the top of ")
        self.assertFalse(ff.has("#level.on") or ff.has("#sounds.not") or ff.has("#speaker.live"))
        tile = self.hub_number(w, 2)
        self.key(w, 65535, 320, 1)
        self.assertEqual((ff.text("#struck"), ff.text("#hard-is"), ff.text("#deep-is")),
                         ("tile %d, key 7: note 101" % tile, "31 of 127", "1.00"))
        hard, deep = ff.js("return [document.querySelector('#hard i').style.width, "
                           "document.querySelector('#deep i').style.width].map(parseFloat)")
        self.assertEqual((round(hard, 3), deep), (round(31 / 127 * 100, 3), 100))
        w.after(50, lambda: w.pipe("v 2 7 0 50"))
        ff.until(LET_GO)
        self.assertEqual((ff.text("#struck"), ff.text("#hard-is"), ff.text("#deep-is"),
                          ff.text("#loud")),
                         ("tile %d, key 7: note 101, let go" % tile, "31 of 127", "",
                          "the sound is off"))
        self.assertEqual(ff.js("return document.querySelector('#deep i').style.width"), "0%")

        # the sound: a click starts it
        ff.click("#speaker")
        ff.until(SOUNDS % "on: ")
        self.assertRegex(ff.text("#sounds"), r"^The sound is on: \d+ samples a second(, and "
                         r"about \d+ ms from the instrument to the loudspeaker as the browser "
                         r"has it)?\.$")
        self.shows("#loud", "nothing yet")
        self.assertEqual((ff.text("#speaker"), ff.has("#level.on"), ff.has("#speaker.live")),
                         ("Turn the sound off", True, True))
        self.assertEqual(ff.js("return document.querySelector('nav button.on').dataset.tab"),
                         "sound")
        # the same key, struck softly and then hard: so much more does the
        # instrument make of it
        loud = []
        for ms, hard in ((320, 31), (10, 122)):
            self.key(w, 65535, ms, 1)
            self.assertEqual(ff.text("#hard-is"), "%d of 127" % hard)
            loud.append(self.loudest())
            self.assertEqual(ff.text("#loud"), "%.1f dB" % (20 * math.log10(loud[-1])))
            self.assertFalse(ff.has("#level.over"))
            self.let_go(w)
        self.assertGreater(loud[0], 0.005)
        self.assertGreater(loud[1], 4 * loud[0])
        self.assertLess(loud[1], 1)

        # a sound that is held, chosen as a person does: how deep the key is
        # goes into it
        ff.click("#patch option[value='1']")
        sound = "the sound: SWELL, match 1, %spressure %s"
        test_pianotool.until(
            lambda: self.voice()[1] == sound % ("", "from each tile's `hi`"))
        self.key(w, 45000, 100, 0.1)
        self.assertLess(float(ff.text("#deep-is")), 0.4)
        first = self.loudest()
        self.key(w, 65535, 100, 1)
        self.assertGreater(self.loudest(), 1.1 * first)
        self.let_go(w)
        # and not when the sound is not to be told of it
        ff.click("#pressure")
        self.shows("#pressure-is", "how deep a key is held is not told to the sound")
        self.assertEqual(self.voice()[1], sound % ("", "not told"))
        self.key(w, 45000, 100, 0)
        first = self.loudest()
        w.after(50, lambda: w.pipe("v 2 7 65535 100"))
        time.sleep(0.5)
        self.assertEqual(ff.text("#deep-is"), "0.00")
        self.assertLess(self.loudest(), 1.02 * first)
        self.let_go(w)
        ff.click("#pressure")
        self.shows("#pressure-is", "how deep a key is held goes to the sound, counted from where "
                   "each tile's notes begin")
        self.assertEqual(self.voice()[1], sound % ("", "from each tile's `hi`"))

        # the volume, by the arrow keys. At 0 a key is struck as hard and
        # nothing is heard
        ff.keys("#volume", HOME)
        self.shows("#volume-is", "0")
        test_pianotool.until(
            lambda: self.voice()[1] == sound % ("volume 0, ", "from each tile's `hi`"))
        self.key(w, 65535, 10, 1)
        self.assertEqual((ff.text("#hard-is"), self.loudest(), ff.text("#loud")),
                         ("122 of 127", 0, "nothing yet"))
        self.let_go(w)
        # off, and on again: the instrument is another, and is told all of it anew
        ff.click("#speaker")
        ff.until(SOUNDS % "off. ")
        self.shows("#loud", "the sound is off")
        self.assertEqual((ff.text("#speaker"), ff.has("#level.on"), ff.has("#sounds.not"),
                          ff.has("#speaker.live")), ("Turn the sound on", False, False, False))
        ff.click("#speaker")
        ff.until(SOUNDS % "on: ")
        self.key(w, 65535, 10, 1)
        self.assertEqual((ff.text("#hard-is"), self.loudest()), ("122 of 127", 0))
        self.let_go(w)
        ff.keys("#volume", END + LEFT + LEFT)
        self.shows("#volume-is", "1.9")
        test_pianotool.until(
            lambda: self.voice()[1] == sound % ("volume 1.9, ", "from each tile's `hi`"))
        self.assertEqual(self.controls()[:3], ["1", "1.9", "1"])
        # every note off, with the key still down
        self.key(w, 65535, 20, 1)
        self.assertGreater(self.loudest(), 0.01)
        ff.click("#panic")
        ff.until(LET_GO)
        ff.until(SILENT)
        # the instrument took every line it was sent, and pianotool every one of the page's
        self.assertEqual((ff.text("#voiced"), ff.text("#unset"), ff.text("#unplayed")),
                         ("", "", ""))
        # one that is no line of its (no page of ours sends one) would be shown
        ff.js(SCRIPT, 'node.port.postMessage("frob 1\\non 1")')
        wrong = "(the instrument does not take `%s`: %s)\n"
        said = (wrong % ("frob 1", "on, off, press, patch, volume, tuning, base, match or alloff")
                + wrong % ("on 1", "on: a key and a note, and perhaps a velocity"))
        self.assertEqual(self.voiced("velocity)\n"), said)
        self.assertEqual(ff.js(CLASSES), ["not", "not"])
        self.end()

    def test_what_the_keys_play_and_the_sound_in_words(self):
        ff = self.ff
        w = self.open()
        self.sound_tab()
        hub = ["5", "1", "1", "12", "1200", "", "4", "7", "48"]
        self.assertEqual(self.controls(), hub)
        self.assertEqual(ff.js("return [...document.querySelector('#patch').options]"
                               ".map(o => o.text)"), test_play.PATCHES)
        self.assertEqual((ff.text("#volume-is"), ff.text("#match-is"), ff.text("#plays")),
                         ("the instrument's own", "1", test_pianotool.PLAYS))
        self.assertEqual(ff.js(PRESSURE), [True, False])
        self.assertEqual(ff.text("#pressure-is"), "how deep a key is held goes to the sound, "
                         "counted from where each tile's notes begin")

        # a tuning. What is typed is not said until it is set, and Escape takes it back
        ff.js(SELECT, "equal")
        ff.keys("#equal", "19")
        self.assertTrue(ff.has("#equal.edited"))
        self.assertEqual(self.voice()[0], test_pianotool.PLAYS)
        # nor does it go when the sound is changed meanwhile (here, from somewhere else)
        self.in_words("match 0.5")
        self.shows("#match-is", "0.5")
        self.assertEqual((self.controls()[2:4], ff.has("#equal.edited")), (["0.5", "19"], True))
        ff.keys("#equal", ESCAPE)
        self.assertEqual((self.controls(), ff.has("#equal.edited")),
                         (hub[:2] + ["0.5"] + hub[3:], False))
        # how far the sound goes with the tuning, by the arrow keys
        sound = "the sound: KEYS, match %s, pressure from each tile's `hi`"
        for keys, match in ((END, "1"), (LEFT, "0.95"), (END, "1")):
            ff.keys("#match", keys)
            self.shows("#match-is", match)
            test_pianotool.until(lambda: self.voice()[1] == sound % match)
        self.assertEqual((self.controls(), ff.text("#unset")), (hub, ""))
        # set: the line then shows it as pianotool has it, however it was typed
        ff.js(SELECT, "equal")
        ff.keys("#equal", "019")
        ff.js(SELECT, "period")
        ff.keys("#period", "1200.0" + ENTER)
        plays = "plays 19 equal steps to 1200 cents, %s, from note %s (%s chosen here)"
        self.shows("#plays", plays % ("harmonic 6 11", "48", "the tuning"))
        self.assertEqual(self.voice()[0], plays % ("harmonic 6 11", "48", "the tuning"))
        ff.until(VALUE, "equal", "19")
        ff.until(VALUE, "period", "1200")
        self.assertEqual((self.controls()[3:], ff.has("input.edited")),
                         (["19", "1200", "", "6", "11", "48"], False))
        # a key now: its note is one of that tuning
        self.key(w, 65535, 10, 1)
        self.assertEqual(ff.text("#struck"),
                         "tile %d, key 7: note 100.42" % self.hub_number(w, 2))
        w.after(50, lambda: w.pipe("v 2 7 0 50"))
        ff.until(LET_GO)
        # what is not one: why not, and what plays is what the line shows again
        ff.js(SELECT, "equal")
        ff.keys("#equal", " 0 ")
        ff.js(SELECT, "period")
        ff.keys("#period", BACKSPACE + ENTER)
        self.shows("#unplayed", "`equal 0`: an equal tuning has 1 to 1200 steps to a period "
                   "of 1 to 12000 cents")
        ff.until(VALUE, "equal", "19")
        ff.until(VALUE, "period", "1200")
        ff.js(SELECT, "period")
        ff.keys("#period", "x")
        ff.click("#tuning button")
        self.shows("#unplayed", "`equal 19 x`: equal: how many steps, and perhaps the period in "
                   "cents")
        ff.until(VALUE, "period", "1200")
        self.assertFalse(ff.has("input.edited"))
        # a layout (the third there is), two steps of one's own, the first key's note
        ff.click("#layout option:nth-child(3)")
        self.shows("#plays", plays % ("janko 2 3", "48", "the tuning, the layout"))
        self.assertEqual((self.controls()[5:], ff.text("#unplayed")),
                         (["janko", "2", "3", "48"], ""))
        ff.js(SELECT, "step-a")
        ff.keys("#step-a", "3")
        ff.js(SELECT, "step-b")
        ff.keys("#step-b", "5" + ENTER)
        self.shows("#plays", plays % ("custom 3 5", "48", "the tuning, the layout"))
        self.assertEqual(self.controls()[5:], ["steps", "3", "5", "48"])
        self.assertEqual(ff.js("return document.querySelector('#layout').selectedOptions[0].text"),
                         "two steps of its own")
        ff.js(SELECT, "base")
        ff.keys("#base", " 60.50 " + ENTER)
        self.shows("#plays", plays % ("custom 3 5", "60.5", "the tuning, the layout, the base"))
        ff.until(VALUE, "base", "60.5")
        self.assertEqual(self.controls()[3:], ["19", "1200", "steps", "3", "5", "60.5"])
        self.assertEqual(self.voice()[0],
                         plays % ("custom 3 5", "60.5", "the tuning, the layout, the base"))

        # the same in words: the answer is under the line, and the controls follow
        sound = "the sound: BELL, match 1, %spressure from %s\n"
        ff.keys("#spoken", "  patch   bell " + ENTER)
        said = "> patch   bell\n" + sound % ("", "each tile's `hi`")
        self.assertEqual(self.voiced(said), said)
        ff.until(VALUE, "patch", "9")
        self.assertEqual(ff.js("return document.querySelector('#spoken').value"), "")
        ff.keys("#spoken", ENTER)                       # nothing: nothing is said
        ff.keys("#spoken", "   " + ENTER)
        ff.keys("#spoken", "frob" + ENTER)
        said += "> frob\nfrob: not a word here (`help` lists them)\n"
        self.assertEqual(self.voiced("lists them)\n"), said)
        ff.keys("#spoken", "volume 0.333" + ENTER)
        said += "> volume 0.333\n" + sound % ("volume 0.333, ", "each tile's `hi`")
        self.assertEqual(self.voiced("`hi`\n"), said)
        self.shows("#volume-is", "0.333")               # as it is; the slider is as near as it gets
        ff.keys("#spoken", "pressure 100" + ENTER)
        said += "> pressure 100\n" + sound % ("volume 0.333, ", "depth 100")
        self.assertEqual(self.voiced("depth 100\n"), said)
        self.shows("#pressure-is",
                   "how deep a key is held goes to the sound, counted from depth 100")
        self.assertEqual((self.controls()[:3], ff.js(PRESSURE)),
                         (["9", "0.35", "1"], [True, False]))
        ff.keys("#spoken", "panic" + ENTER)             # a line that is answered nothing
        ff.keys("#spoken", "help" + ENTER)
        more = self.voiced("what plays\n")[len(said):]
        self.assertRegex(more, r"^> panic\n> help\npatch NAME \| patches +the sound; the sounds "
                         r"there are\n(.+\n){10}show +what plays\n$")
        self.assertEqual(ff.js(CLASSES), ["typed", "", "typed", "not"] + ["typed", ""] * 4)
        ff.shot("sound")

        # a slider that is held with the mouse shows where it is held, whatever
        # the sound is told from somewhere else meanwhile. Let go of, it shows
        # what pianotool has by then
        ff.hold("#volume", 30)
        held = self.controls()[1]
        self.assertNotIn(held, ("0.35", "0.4"))
        self.shows("#volume-is", held)
        test_pianotool.until(lambda: "volume %s," % held in self.voice()[1])
        self.in_words("volume 0.4")
        self.in_words("match 0.5")
        self.shows("#match-is", "0.5")
        self.assertEqual((self.controls()[1:3], ff.text("#volume-is")), ([held, "0.5"], held))
        ff.let_up()
        ff.until(VALUE, "volume", "0.4")
        self.shows("#volume-is", "0.4")
        self.in_words("volume 0.333")
        self.in_words("match 1")
        self.shows("#match-is", "1")
        self.shows("#volume-is", "0.333")

        # as the hub has it: what was chosen here of the tuning is no more
        ff.click("#as-hub")
        self.shows("#plays", test_pianotool.PLAYS)
        shown = ["9", "0.35", "1"] + hub[3:]
        self.assertEqual((self.controls(), ff.text("#unplayed"), ff.text("#unset")),
                         (shown, "", ""))
        # the page is loaded again: it shows what pianotool has, on the same tab
        ff.again()
        ff.until("return document.querySelector('#patch').options.length > 0")
        self.assertEqual((ff.js("return location.hash"), self.controls(), ff.text("#volume-is"),
                          ff.text("#voiced"), ff.text("#speaker")),
                         ("#sound", shown, "0.333", "", "Turn the sound on"))
        self.assertEqual(ff.text("#pressure-is"),
                         "how deep a key is held goes to the sound, counted from depth 100")

        # and when pianotool has gone: a control says so, and shows what it knew
        self.end()
        ff.until("return document.querySelector('#gone.on') !== null")
        ff.keys("#volume", HOME)
        self.shows("#unset", "`volume 0`: pianotool does not answer")
        ff.until(VALUE, "volume", "0.35")
        ff.keys("#spoken", "show" + ENTER)
        self.assertEqual(self.voiced("answer\n"), "> show\npianotool does not answer\n")
        self.assertEqual(ff.js("return document.querySelector('#voiced').lastChild.className"),
                         "not")

    def choose(self, name, data, more=0):
        self.ff.js(CHOOSE, name, data.decode("latin-1"), more)

    def test_a_scale_file(self):
        ff = self.ff
        w = self.open()
        self.sound_tab()
        ff.click("#speaker")
        ff.until(SOUNDS % "on: ")
        hint = "a Scala scale file (.scl): its notes play, in place of equal steps"
        self.assertEqual(ff.text("#scale-is"), hint)
        # the button asks the browser for a file, and for one that is a scale by its name
        ff.js("document.querySelector('#scale-file').click = function () {"
              "  this.dataset.asked = (this.dataset.asked || '') + this.accept; }")
        ff.click("#scale-choose")
        self.assertEqual(ff.js("return document.querySelector('#scale-file').dataset.asked"),
                         ".scl")
        self.assertFalse(ff.js("const file = document.querySelector('#scale-file');"
                               "return file.offsetWidth > 0 || file.offsetHeight > 0"))
        # a file is chosen: its scale plays, and there are no equal steps to show
        self.choose("fifths.scl", test_play.FIFTHS)
        fifths = "%s (Fifths and octaves, 2 notes to 1200 cents)"
        plays = "plays %s, %s, from note 48 (%s chosen here)"
        tuned = plays % (fifths % "fifths.scl", "harmonic 1 1", "the tuning")
        self.shows("#plays", tuned)
        self.assertEqual((ff.text("#scale-is"), self.controls()[3:], ff.text("#unplayed")),
                         (fifths % "fifths.scl", ["", "1200", "", "1", "1", "48"], ""))
        self.assertEqual(self.voice()[0], tuned)
        # a key: eight steps of the scale from the first, which is four octaves. It is heard
        self.key(w, 65535, 10, 1)
        self.assertEqual(ff.text("#struck"), "tile %d, key 7: note 96" % self.hub_number(w, 2))
        self.assertGreater(self.loudest(), 0.01)
        self.let_go(w)
        # a layout is made of the scale's steps
        ff.click("#layout option:nth-child(5)")
        laid = plays % (fifths % "fifths.scl", "fifths 1 2", "the tuning, the layout")
        self.shows("#plays", laid)
        self.assertEqual(self.controls()[5:], ["fifths", "1", "2", "48"])
        # what is no scale: why not, and what plays stays. Its name is any name
        self.choose("no&name=a #1 %41+.scl", b"nothing\n")
        self.shows("#unplayed", "no&name=a #1 %41+.scl: line 2 of it: the line that says how "
                   "many notes there are is missing, or is no number")
        self.assertEqual(ff.text("#scale-is"), fifths % "fifths.scl")
        # the same file can be chosen again, changed: the browser is not left holding it
        self.assertEqual(ff.js("return document.querySelector('#scale-file').files.length"), 0)
        ff.shot("scale")
        # a file longer than a scale file is, the page does not send. One as long as may be
        long = (1 << 18) - len(test_play.FIFTHS)
        self.choose("long.scl", test_play.FIFTHS, long + 1)
        self.shows("#unplayed", "long.scl: it is longer than a scale file is")
        self.assertEqual(ff.text("#scale-is"), fifths % "fifths.scl")
        self.choose("long ♯.scl", test_play.FIFTHS, long)
        self.shows("#scale-is", fifths % "long ♯.scl")
        self.assertEqual(ff.text("#unplayed"), "")
        # the same file again, as it is by then. It is sent as its bytes, which are no text
        self.choose("long ♯.scl", b"Th\xefrds\n2\n5/4\n2/1\n")
        self.shows("#scale-is", "long ♯.scl (Th?rds, 2 notes to 1200 cents)")
        # in words a file cannot be named, and the answer says where it is chosen
        ff.keys("#spoken", "scale fifths.scl" + ENTER)
        said = ("> scale fifths.scl\nscale: a file is not named in a line here: the page's Sound "
                "tab has a button that chooses one\n")
        self.assertEqual(self.voiced("chooses one\n"), said)
        # equal steps again, to the scale's period; and the tuning as the hub has it
        ff.js(SELECT, "equal")
        ff.keys("#equal", "19" + ENTER)
        self.shows("#plays", "plays 19 equal steps to 1200 cents, fifths 11 19, from note 48 "
                   "(the tuning, the layout chosen here)")
        self.shows("#scale-is", hint)
        self.choose("fifths.scl", test_play.FIFTHS)
        self.shows("#scale-is", fifths % "fifths.scl")
        ff.click("#as-hub")
        self.shows("#plays", test_pianotool.PLAYS)
        self.assertEqual((ff.text("#scale-is"), self.controls()[3:]),
                         (hint, ["12", "1200", "", "4", "7", "48"]))
        # the instrument took every line it was sent: the notes of a scale are among them
        self.assertEqual((ff.text("#voiced"), ff.text("#unplayed")), (said, ""))
        # a file that is gone by the time it is read
        ff.js("File.prototype.arrayBuffer = () => Promise.reject(new Error('gone'))")
        self.choose("gone.scl", test_play.FIFTHS)
        self.shows("#unplayed", "gone.scl: it cannot be read")
        self.assertEqual(ff.text("#plays"), test_pianotool.PLAYS)
        self.end()

    def voiced(self, ending):
        """What the Sound tab's log shows, once it ends so."""
        log = "document.querySelector('#voiced').textContent"
        self.ff.until("return %s.endsWith(arguments[0])" % log, ending)
        return self.ff.js("return " + log)

    def test_the_sound_of_tiles_that_are_left_alone(self):
        ff = self.ff
        w = self.open(3, "--keep-posmode")
        self.sound_tab()
        # they do not say how deep a key is, and the page does not offer it
        self.assertEqual(ff.js(PRESSURE), [False, True])
        self.assertEqual(ff.text("#pressure-is"), "the tiles do not say how deep a key is held: "
                         "pianotool was started with --keep-posmode")
        ff.keys("#spoken", "pressure on" + ENTER)
        self.assertEqual(self.voiced("without it\n"),
                         "> pressure on\nthe tiles were left alone (--keep-posmode), so they do "
                         "not say how far down a key is: start again without it\n")
        self.assertEqual(ff.js("return document.querySelector('#voiced').lastChild.className"),
                         "not")
        self.assertEqual(ff.js(PRESSURE), [False, True])
        # how hard a key is struck they say all the same
        self.key(w, 65535, 10, 0)
        self.assertEqual((ff.text("#hard-is"), ff.text("#deep-is")), ("122 of 127", "0.00"))
        self.end()

    def test_the_sound_of_two_keys_too_loud_and_cut_short(self):
        ff = self.ff
        w = self.open()
        self.sound_tab()
        stream = test_pianotool.Sounds(self.port)       # what the page is sent, to wait by
        self.addCleanup(stream.close)
        tile = self.hub_number(w, 2)
        first, other = "%d" % (tile * 40 + 7), "%d" % (tile * 40 + 33)
        ff.click("#speaker")
        ff.until(SOUNDS % "on: ")
        # one sine, which is as loud for as long as it is held: the bar at the
        # top of the page is 60 dB long
        self.in_words("patch sine")
        self.key(w, 65535, 20, 1)
        most = self.loudest()
        self.assertTrue(0.01 < most < 0.1, most)
        ff.until("const bar = document.querySelector('#level i').style.width;"
                 "return Math.abs(parseFloat(bar) - arguments[0]) < 0.5",
                 (1 + math.log10(most) / 3) * 100)
        self.assertFalse(ff.has("#level.over"))
        # and both loudspeakers get it
        ff.js(SCRIPT, EARS)
        time.sleep(0.2)
        ff.js(SCRIPT, "hear();")
        for ear in ff.js(HEARD):
            self.assertAlmostEqual(ear, most, delta=0.002)

        # another key goes down, one from further along the tile: that is the
        # one the page shows, and what the first does from then on is not its
        # business
        w.after(50, lambda: w.pipe("v 2 33 45000 100"))
        self.shows("#struck", "tile %d, key 33: note 107" % tile)
        partly = ("const deep = Number(document.querySelector('#deep-is').textContent);"
                  "return deep >= 0.2 && deep < 0.3")
        ff.until(partly)
        self.assertEqual(ff.text("#hard-is"), "52 of 127")
        stream.lines(lambda line: line.startswith("on %s " % other))
        w.after(50, lambda: w.pipe("v 2 7 50000 100"))
        stream.lines(lambda line: line.split()[:2] == ["press", first]
                     and float(line.split()[2]) < 0.5)
        time.sleep(0.3)
        self.assertTrue(ff.js(partly), ff.text("#deep-is"))
        w.after(50, lambda: w.pipe("v 2 7 0 100"))
        stream.lines(lambda line: line == "off " + first)
        w.after(50, lambda: w.pipe("v 2 33 65535 50"))
        self.shows("#deep-is", "1.00")
        self.assertEqual(ff.text("#struck"), "tile %d, key 33: note 107" % tile)
        w.after(50, lambda: w.pipe("v 2 33 0 50"))
        self.shows("#struck", "tile %d, key 33: note 107, let go" % tile)
        ff.until(SILENT)

        # so loud that the instrument rounds it off: the bar is red, and the page says so
        self.in_words("patch swell")
        self.in_words("volume 20")
        self.key(w, 65535, 10, 1)
        ff.until(OVER)
        most = self.loudest()
        self.assertTrue(0.75 < most < 1, most)
        self.assertEqual(ff.text("#loud"), "%.1f dB" % (20 * math.log10(most)) + ROUNDED)
        # the sound is turned off while it sounds: nothing of it stays
        ff.click("#speaker")
        ff.until(SOUNDS % "off. ")
        self.shows("#loud", "the sound is off")
        self.assertEqual(ff.js("return [document.querySelector('#loud').dataset.most, "
                               "document.querySelector('#level i').style.width]"), ["0", "0%"])
        self.assertFalse(ff.has("#level.on") or ff.has("#level.over")
                         or ff.has("#speaker.live"))
        time.sleep(0.3)
        self.assertFalse(ff.js(LET_GO), ff.text("#struck"))     # and the key is still down
        w.after(50, lambda: w.pipe("v 2 7 0 50"))
        ff.until(LET_GO)
        ff.click("#speaker")
        ff.until(SOUNDS % "on: ")
        self.shows("#loud", "nothing yet")

        # pianotool ends all at once while a key sounds: the note does not ring on
        self.key(w, 65535, 10, 1)
        ff.until(OVER)
        self.child.kill()
        self.assertEqual(self.finish(), -signal.SIGKILL)
        ff.until(LET_GO)
        self.assertEqual(ff.js("return [document.querySelector('#deep i').style.width, "
                               "document.querySelector('#deep-is').textContent]"), ["0%", ""])
        ff.until(SILENT)
        ff.until("return document.querySelector('#gone.on') !== null")
        # the sound is on as before, with the instrument it has. For another
        # one there is nobody to ask
        self.assertTrue(ff.js(SOUNDS % "on: "))
        ff.click("#speaker")
        ff.until(SOUNDS % "off. ")
        ff.click("#speaker")
        ff.until("return document.querySelector('#sounds.not') !== null")
        self.assertRegex(ff.text("#sounds"), r"^No sound: the instrument did not come from "
                         r"pianotool \(.*[^. ]\)\. The sound is off\. The button at the top of ")
        self.assertEqual((ff.text("#speaker"), ff.has("#speaker:disabled"), ff.has("#level.on"),
                          ff.has("#speaker.live")), ("Turn the sound on", False, False, False))

    def test_the_sound_tab_with_no_hub_and_then_one(self):
        ff = self.ff
        w = self.start(3, cables=test_monitor.CORNER)
        w.pipe("p 0 h")                 # the hub has no power: its port says nothing
        w.run(20)
        self.assertEqual(w.hub, "-")
        self.port = self.begin()
        self.assertRegex(self.said(), "^no hub yet: ")
        ff.go("http://127.0.0.1:%d/#sound" % self.port)
        ff.until("return document.querySelector('#patch').options.length > 0")
        # nothing plays, and why. Of what would play there is nothing to choose from
        why = "nothing plays: the hub has not said its settings yet"
        self.assertEqual((self.controls(), ff.text("#plays"), ff.js(PLAN)),
                         (["5", "1", "1"] + [""] * 6, why, [False] * 12))
        self.assertEqual((ff.text("#layout option:checked"), ff.text("#scale-is")),
                         ("as the hub has it", ""))
        # the sound itself is there to choose, and a line in words is taken for later
        self.assertFalse(ff.has("#patch:disabled") or ff.has("#volume:disabled")
                         or ff.has("#panic:disabled") or ff.has("#spoken:disabled"))
        ff.keys("#spoken", "equal 19" + ENTER)
        self.assertEqual(self.voiced(why + "\n"), "> equal 19\n" + why + "\n")
        self.assertEqual((self.controls()[3:], ff.js(PLAN)), ([""] * 6, [False] * 12))
        # the hub comes
        w.after(50, lambda: w.pipe("p 1 h"))
        plays = ("plays 19 equal steps to 1200 cents, harmonic 6 11, from note 48 "
                 "(the tuning chosen here)")
        line = self.said()
        while line != plays:
            self.assertRegex(line, "^no hub yet: ")
            line = self.said()
        self.assertRegex(self.said(), "^piano hub, firmware ")
        self.shows("#plays", plays)
        ff.until(VALUE, "equal", "19")
        self.assertEqual((self.controls()[3:], ff.js(PLAN)),
                         (["19", "1200", "", "6", "11", "48"], [True] * 12))
        self.assertRegex(ff.text("#scale-is"), "^a Scala scale file ")
        self.end()


if __name__ == "__main__":
    unittest.main()
