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

# The Scales tab. The scales that are drawn now, by the names under them, in
# the order of their places in the grid.
CELLS = """
const place = cell => parseFloat(cell.style.top) * 1000 + parseFloat(cell.style.left);
return [...document.querySelectorAll('#grid button.cell')]
  .sort((a, b) => place(a) - place(b)).map(cell => cell.querySelector('span').textContent);
"""
# The bars: of each its name and how many scales it has, and which one is chosen.
BARS = """
return [...document.querySelectorAll('#bins button.bin')].map(bar =>
  bar.querySelector('b').textContent + ' ' + bar.querySelector('u').textContent +
  (bar.matches('.on') ? ' on' : '') +
  (bar.getAttribute('aria-pressed') === 'true' ? ', said' : ''));
"""
LINES = "return [...document.getElementById(arguments[0]).options].map(o => o.textContent)"
ONE = ("return ['one-name', 'one-is', 'one-says', 'one-notes'].map(id => "
       "document.getElementById(id).textContent)")
# which of the two is there: all the scales, or the one that is shown large
LARGE = "return [document.querySelector('#choose').hidden, document.querySelector('#one').hidden]"
AT = "return document.activeElement.id || document.activeElement.title"
DOT = " \u00b7 "
# how many scales the grid has in a row, while its first row is drawn
ACROSS = ("return [...document.querySelectorAll('#grid button.cell')]"
          ".filter(cell => cell.style.top === '0px').length")
# whether something is drawn on every one of these canvases
INKED = """
return [...document.querySelectorAll(arguments[0])].every(canvas => canvas.getContext('2d')
  .getImageData(0, 0, canvas.width, canvas.height).data.some(part => part));
"""
# The lines that go to the instrument go to the page from now on, which keeps
# them. (The instrument gets no more of them.)
CATCH = """
const caught = [];
{
  const pair = new MessageChannel();
  pair.port1.onmessage = m => {
    caught.push(...String(m.data).split("\\n"));
    document.documentElement.dataset.caught = JSON.stringify(caught);
  };
  listener.postMessage({port: pair.port2}, [pair.port2]);
  document.documentElement.dataset.caught = "[]";
}
"""
# The bars' titles: what each says when the mouse rests on it.
TITLES = "return [...document.querySelectorAll('#bins button.bin')].map(bar => bar.title)"
# pianotool is asked for the scales, and how often is kept. The first time
# nobody answers; the second time the answer is that there is no such thing,
# though what comes with it reads as no scales at all.
ASKED = """
{
  const real = window.fetch;
  const none = '{"from": "", "credit": "", "refused": 0, "why": [], "scales": []}';
  let asked = 0;
  window.fetch = (what, how) => {
    if (what !== "scales") return real(what, how);
    document.documentElement.dataset.asked = ++asked;
    if (asked === 1) return Promise.reject(new Error("nobody there"));
    if (asked === 2) return Promise.resolve(new Response(none, {status: 404}));
    return real(what, how);
  };
}
"""
# What the page tells its listener is kept from now on, and goes to it all the
# same: each with how often pianotool had said by then what the instrument is to be.
TOLD = """
{
  const real = listener.postMessage.bind(listener), all = [];
  listener.postMessage = (what, hand) => {
    all.push({...what, port: undefined, at: told});
    document.documentElement.dataset.told = JSON.stringify(all);
    return hand ? real(what, hand) : real(what);
  };
  document.documentElement.dataset.told = "[]";
}
"""
# a scale file's name that an address would take apart, and a page make markup of
MARK = "mark<b>up & #1+%41"
FORGET = "caught.length = 0; document.documentElement.dataset.caught = '[]';"
CAUGHT = "return document.documentElement.dataset.caught"
HEARD_KEYS = 4294967040     # the keys of a scale that is heard, as the page numbers them


def counted(*lines):
    """Lines of a list of the Scales tab, each with how many scales it has."""
    return [line.replace(": ", DOT) for line in lines]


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

    def test_practice_records_and_replays_a_drum_loop(self):
        w = self.open()
        ff = self.ff
        self.sound_tab()
        ff.click("#patch option[value='10']")
        ff.until(SOUNDS % "off. ")
        self.assertIn("KICK", self.voice()[1])
        ff.js(SELECT, "practice-tempo")
        ff.keys("#practice-tempo", "240")
        ff.js(SELECT, "practice-beats-per-bar")
        ff.keys("#practice-beats-per-bar", "7")
        ff.click("#practice-beat-unit option:nth-child(4)")
        ff.keys("#practice-grouping", "2+2+3")
        ff.js(SELECT, "practice-bars")
        ff.keys("#practice-bars", "5")
        self.assertEqual(ff.js("return document.querySelector('#practice-beats').childElementCount"), 7)
        ff.click("#practice-click")
        ff.click("#practice-record")
        self.shows("#practice-status", "Count-in")
        self.shows("#practice-status", "Recording loop")
        self.key(w, 65535, 10, 1)
        w.after(50, lambda: w.pipe("v 2 7 0 50"))
        ff.until(LET_GO)
        self.shows("#practice-bar", "Bar 5 of 5")
        self.shows("#practice-status", "Playing loop")
        ff.click("#practice-stop")
        self.shows("#practice-status", "Loop ready")
        self.assertTrue(ff.has("#practice-tempo:disabled"))

        ff.click("#speaker")
        ff.until(SOUNDS % "off. ")
        self.shows("#practice-status", "Loop ready")
        self.in_words("patch PIPES")
        ff.click("#practice-play")
        self.shows("#practice-status", "Playing loop")
        ff.until("return parseFloat(document.querySelector('#level i').style.width) > 0")
        ff.click("#practice-overdub")
        self.shows("#practice-status", "Recording overdub")
        self.key(w, 65535, 10, 1)
        w.after(50, lambda: w.pipe("v 2 7 0 50"))
        ff.until(LET_GO)
        self.shows("#practice-status", "Playing loop")
        self.assertFalse(ff.has("#practice-undo:disabled"))
        ff.click("#practice-undo")
        ff.until("return document.querySelector('#practice-undo').disabled")
        ff.click("#practice-stop")
        self.shows("#practice-status", "Loop ready")
        ff.click("#practice-clear")
        self.shows("#practice-status", "Ready")
        self.assertFalse(ff.has("#practice-tempo:disabled"))
        self.end()

    def test_keyboard_sound_scale_overlay_and_unisons(self):
        self.open()
        ff = self.ff
        self.keyboard(True)
        ff.until("return !%s.querySelector('#sound-scale-control').hidden" % KEYBOARD)
        ff.js("%s.querySelector('#sound-scale').click()" % KEYBOARD)
        self.in_words("steps 0 0")
        ff.until("return [...%s.querySelectorAll('g.key')].every(k => k.dataset.pitch === '48.0000')"
                 % KEYBOARD)
        self.assertEqual(ff.js("return %s.querySelectorAll('g.key.tonic text').length" % KEYBOARD), 120)
        ff.js("%s.querySelector('g.key .cap').dispatchEvent(new MouseEvent('mouseover', {bubbles: true}))"
              % KEYBOARD)
        self.assertEqual(ff.js("return %s.querySelectorAll('g.key.same-pitch').length" % KEYBOARD), 120)

        scale = b"Two notes\n2\n300.5\n1000.0\n"
        self.assertEqual(test_pianotool.send(self.port, "/scale?name=two.scl", scale)[0], 200)
        self.in_words("steps 1 1")
        state = json.loads(self.get(self.port, "/state")[1])
        root = next(tile["n"] for tile in state["tiles"] if tile["placed"] and tile["u"] == tile["v"] == 0)
        css = f'g.key[data-tile="{root}"][data-key="1"]'
        ff.until("return %s.querySelector(arguments[0]).dataset.pitch === '51.0050'" % KEYBOARD, css)
        self.assertEqual(ff.js("return %s.querySelector(arguments[0]).textContent" % KEYBOARD, css), "1")
        self.end()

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
        # which way each of the two is, as the page says it beside the boxes and of them
        self.assertEqual(ff.js("return [...document.querySelectorAll('#steps input')]"
                               ".map(e => [e.id, e.getAttribute('aria-label')])"),
                         [["step-a", "the layout's step to the key up and to the right"],
                          ["step-b", "the layout's step to the key straight up"]])
        self.assertEqual(ff.js("return [...document.querySelectorAll('#steps span')]"
                               ".map(e => e.textContent.replace(/\\s+/g, ' ').trim())"),
                         ["\u2197", "\u2191", "steps of the tuning to the next key up and to "
                          "the right, and to the one straight up"])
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
                         r"there are\n(.+\n){11}show +what plays\n$")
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

    # -- the Scales tab

    def shelf(self, more=()):
        """A directory of scale files, made up: 311 scales, and one file that
        is none. What the Scales tab is to make of each is written out where
        it is asked. `more` are more files for it, each a name and its bytes."""
        scl, where = test_pianotool.scl, os.path.join(self.dir.name, "shelf")
        files = {
            "five.scl": scl("Five equal steps", "240.0", "480.0", "720.0", "960.0", "2/1"),
            # where a scale is from is said by its name, or by what it says of itself:
            # by the first kind that has a word of either
            "pelog.scl": scl("Seven notes, as they were measured",
                             "120.0", "270.0", "540.0", "670.0", "785.0", "950.0", "2/1"),
            "ptolemy.scl": scl("Ptolemy's intense diatonic",
                               "9/8", "5/4", "4/3", "3/2", "5/3", "15/8", "2/1"),
            "bp.scl": scl("Bohlen-Pierce in ratios, not tempered", "27/25", "25/21", "9/7",
                          "7/5", "75/49", "5/3", "9/5", "49/25", "15/7", "7/3", "63/25", "25/9",
                          "3/1"),
            MARK + ".scl": scl("<img src=x onerror=alert(1)> & stretched",
                               "400.0", "800.0", "1210.0"),
            # this one does not say what it is, and has a note twice
            "mixed.scl": scl("", "100.0", "100.0", "5/4", "2/1"),
            "fifth.scl": scl("A period of a fifth", "699.0"),
            "falls.scl": scl("Notes that do not rise", "700.0", "200.0", "900.0", "2/1"),
            "meantone.scl": scl("Quarter-comma meantone", "76.049", "193.157", "310.265",
                                "386.314", "503.422", "579.471", "696.578", "772.627",
                                "889.735", "1006.843", "1082.892", "2/1"),
            "many.scl": scl("A hundred and twenty", *("%d.0" % (10 * n) for n in range(1, 121))),
            "thirty-five.scl": scl("Thirty-five to the octave",
                                   *("%.5f" % (1200 * n / 35) for n in range(1, 36))),
            "none.scl": b"nothing\n",
        }
        for n in range(300):
            files["z%03d.scl" % n] = scl("Filler %d" % n, "%d.0" % (100 + n), "2/1")
        files.update(more)
        os.mkdir(where)
        for name, data in files.items():
            with open(os.path.join(where, name), "wb") as f:
                f.write(data)
        return where

    def scales_tab(self, found="311 scales"):
        """The Scales tab, once it has the scales."""
        self.ff.click("nav button[data-tab=scales]")
        self.shows("#found", found)

    def cells(self, first):
        """The scales that are drawn, once the first of them is this one."""
        self.ff.until("return (() => {%s})()[0] === arguments[0]" % CELLS, first)
        return self.ff.js(CELLS)

    def to_the_end(self, last):
        """The grid is scrolled to its end: the scales that are drawn then."""
        self.ff.js("const grid = document.querySelector('#grid');"
                   "grid.scrollTop = grid.scrollHeight")
        self.ff.until("return (() => {%s})().pop() === arguments[0]" % CELLS, last)
        return self.ff.js(CELLS)

    def enlarge(self, stem):
        """A scale of the grid is clicked: it is the one that is shown large,
        and the button that lets it be heard is where the keyboard is."""
        self.ff.click('#grid button.cell[title^="%s.scl"]' % stem)
        self.assertEqual((self.ff.js(LARGE), self.ff.js(AT)), ([True, False], "hear"))

    def test_the_scales_there_are_to_choose_from(self):
        ff = self.ff
        where = self.shelf()
        self.open(3, "--scales", where)
        self.scales_tab()
        self.assertEqual((ff.js("return location.hash"), ff.text("#credit"), ff.js(LARGE)),
                         ("#scales", "The scale files of " + where, [False, True]))
        self.assertFalse(ff.has("#any:disabled") or ff.has("#found.not"))
        # the file that is no scale: that it is left out, and why if that is asked
        self.assertEqual(
            ff.js("const out = document.querySelector('#left-out');"
                  "return [out.hidden, out.open, out.querySelector('summary').textContent, "
                  "out.querySelector('pre').textContent]"),
            [False, False, "1 file is left out, and why", "none.scl: " + test_pianotool.NO_SCALE])
        # the bars sort them by how many notes they have, and the lists by their kind
        bars = ["All 311 on, said", "1 1", "2 300", "3 1", "4 2", "5 1", "7 2", "12 1", "13 1",
                "31-40 1", "100+ 1"]
        self.assertEqual(ff.js(BARS), bars)
        self.assertEqual(ff.js(TITLES),
                         ["any number of notes: 311 scales", "1 note: 1 scale",
                          "2 notes: 300 scales", "3 notes: 1 scale", "4 notes: 2 scales",
                          "5 notes: 1 scale", "7 notes: 2 scales", "12 notes: 1 scale",
                          "13 notes: 1 scale", "31-40 notes: 1 scale", "100+ notes: 1 scale"])
        self.assertEqual(
            (ff.js(LINES, "family"), ff.js(LINES, "made"), ff.js(LINES, "span"),
             ff.js(LINES, "order")),
            (counted("All families: 311", "Gamelan: 1", "Greek & ancient: 1", "Middle Eastern: 0",
                     "Indian: 0", "East & SE Asian: 0", "Historical temperaments: 1", "Partch: 0",
                     "Bohlen-Pierce: 1", "Wilson / CPS: 0", "Carlos: 0", "Other: 307"),
             counted("Any intonation: 311", "Just ratios: 2", "Tempered cents: 304", "Mixed: 1",
                     "Equal steps: 4"),
             counted("Any period: 311", "Octave: 308", "Stretched octave: 1", "Tritave: 1",
                     "Exotic period: 1"),
             ["A to Z", "Fewest notes", "Smallest period"]))
        # the grid is as high as all its rows, and has the scales of those that are seen:
        # by their names, each a ring that is drawn
        named = ["bp", "falls", "fifth", "five", "many", MARK, "meantone", "mixed",
                 "pelog", "ptolemy", "thirty-five"]
        order = named + ["z%03d" % n for n in range(300)]
        cells, across = ff.js(CELLS), ff.js(ACROSS)
        self.assertEqual(cells, order[:len(cells)])
        self.assertTrue(4 < across < len(cells) < 200, (across, len(cells)))
        self.assertEqual(ff.js("return document.querySelector('#pad').style.height"),
                         "%dpx" % (math.ceil(311 / across) * 100))
        self.assertTrue(ff.js(INKED, "#grid canvas"))
        self.assertEqual(ff.js("return document.querySelector(arguments[0]).title",
                               '#grid button.cell[title^="mark"]'),
                         MARK + ".scl: <img src=x onerror=alert(1)> & stretched")
        ff.shot("scales")
        last = self.to_the_end("z299")
        self.assertEqual(last, order[-len(last):])
        self.assertLess(len(last), 200)
        ff.js("document.querySelector('#grid').scrollTop = 0")
        self.assertEqual(self.cells("bp"), cells)

        # a bar: the scales of seven notes. The lists say what they have among those
        ff.click("#bins button.bin:nth-child(7)")
        self.shows("#found", "2 of 311")
        seven = ["All 311"] + bars[1:6] + ["7 2 on, said"] + bars[7:]
        self.assertEqual((ff.js(CELLS), ff.js(BARS)), (["pelog", "ptolemy"], seven))
        # the bars are made anew at every choice: the keyboard is at the chosen one still
        self.assertEqual(ff.js(AT), "7 notes: 2 scales")
        self.assertEqual(
            (ff.js(LINES, "family"), ff.js(LINES, "made")),
            (counted("All families: 2", "Gamelan: 1", "Greek & ancient: 1", "Middle Eastern: 0",
                     "Indian: 0", "East & SE Asian: 0", "Historical temperaments: 0", "Partch: 0",
                     "Bohlen-Pierce: 0", "Wilson / CPS: 0", "Carlos: 0", "Other: 0"),
             counted("Any intonation: 2", "Just ratios: 1", "Tempered cents: 1", "Mixed: 0",
                     "Equal steps: 0")))
        # and a line of a list: the bars have what that leaves
        ff.click("#family option:nth-child(2)")
        self.shows("#found", "1 of 311")
        self.assertEqual((ff.js(CELLS), ff.js(BARS), ff.js(LINES, "made")[1:3]),
                         (["pelog"], ["All 1", "7 1 on, said"],
                          counted("Just ratios: 0", "Tempered cents: 1")))
        # its own list shows it chosen, and says of its other lines what they would show
        self.assertEqual((ff.js("return document.getElementById('family').value"),
                          ff.js(LINES, "family")[:3]),
                         ("Gamelan",
                          counted("All families: 2", "Gamelan: 1", "Greek & ancient: 1")))
        # a line that leaves the chosen bar nothing: all the bars are chosen then
        ff.click("#family option:nth-child(9)")
        self.assertEqual((self.cells("bp"), ff.js(BARS), ff.text("#found")),
                         (["bp"], ["All 1 on, said", "13 1"], "1 of 311"))
        ff.click("#family option:nth-child(1)")
        self.shows("#found", "311 scales")
        self.assertEqual((ff.js(BARS), ff.js(CELLS)), (bars, cells))

        # a word: of the name, or of what the file says it is, in letters of either size
        ff.keys("#search", "FILLER 29")
        self.shows("#found", "11 of 311")
        self.assertEqual((ff.js(CELLS), ff.js(BARS)),
                         (["z029"] + ["z%d" % n for n in range(290, 300)],
                          ["All 11 on, said", "2 11"]))
        ff.js(SELECT, "search")
        ff.keys("#search", "  ptol ")           # the spaces round it are none of the word
        self.shows("#found", "1 of 311")
        # Surprise me: one of those that are found, whichever
        ff.click("#any")
        self.assertEqual(ff.js(LARGE), [True, False])
        cents = ["0", "203.9", "386.3", "498", "702", "884.4", "1088.3", "1200 cents"]
        ptolemy = ["ptolemy.scl", DOT.join(["7 notes", "period 1200 cents (an octave)",
                                            "just ratios", "Greek & ancient"]),
                   "Ptolemy's intense diatonic", DOT.join(cents)]
        self.assertEqual(ff.js(ONE), ptolemy)
        self.assertTrue(ff.js(INKED, "#ring, #ruler"))
        ff.shot("scale-large")
        # and back: to where it was come from
        ff.click("#back")
        self.assertEqual((ff.js(LARGE), ff.js(AT), ff.text("#found")),
                         ([False, True], "ptolemy.scl: Ptolemy's intense diatonic", "1 of 311"))
        # a word that none has. Surprise me is one of them all then, and another one
        # the next time
        ff.js(SELECT, "search")
        ff.keys("#search", "no such")
        self.shows("#found", "0 of 311")
        self.assertEqual((ff.js(CELLS), ff.js(BARS)), ([], ["All 0 on, said"]))
        some = set()
        for _ in range(12):
            ff.click("#any")
            some.add(ff.text("#one-name")[:-4])
        self.assertTrue(some <= set(order) and len(some) > 3, some)
        ff.click("#back")
        ff.js(SELECT, "search")
        ff.keys("#search", BACKSPACE)
        self.shows("#found", "311 scales")
        # a word is typed, and a scale is clicked before the page has looked for the word:
        # what is shown then is the scales that have it, not the one
        self.assertEqual(
            ff.js("const search = document.querySelector('#search');"
                  "search.value = 'ptol';"
                  "search.dispatchEvent(new Event('input'));"
                  "document.querySelector('#grid button.cell').click();" + LARGE),
            [True, False])
        self.shows("#found", "1 of 311")
        self.assertEqual((ff.js(LARGE), ff.js(CELLS)), ([False, True], ["ptolemy"]))
        ff.js(SELECT, "search")
        ff.keys("#search", BACKSPACE)
        self.shows("#found", "311 scales")

        # the order they are in: the fewest notes first, or the smallest period
        ff.click("#order option:nth-child(2)")
        self.assertEqual(self.cells("fifth")[:3], ["fifth", "z000", "z001"])
        self.assertEqual(self.to_the_end("many")[-3:], ["bp", "thirty-five", "many"])
        ff.click("#order option:nth-child(3)")
        self.assertEqual(self.cells("fifth")[:3], ["fifth", "falls", "five"])
        self.assertEqual(self.to_the_end("bp")[-3:], ["z299", MARK, "bp"])
        ff.click("#order option:nth-child(1)")
        self.assertEqual(self.cells("bp"), cells)

        # one of them, large: what it is, in words. What a file says of itself is
        # text and no more, whatever it looks like. A note that is as high as the one
        # before it is in rising order still
        octave = "period 1200 cents (an octave)"
        for stem, what, says, notes in (
                ("bp", ["13 notes", "period 1901.955 cents", "just ratios", "Bohlen-Pierce"],
                 "Bohlen-Pierce in ratios, not tempered", None),
                ("falls", ["4 notes", octave, "tempered cents",
                           "its notes are not in rising order"],
                 "Notes that do not rise", ["0", "700", "200", "900", "1200 cents"]),
                ("fifth", ["1 note", "period 699 cents", "equal steps"],
                 "A period of a fifth", ["0", "699 cents"]),
                (MARK, ["3 notes", "period 1210 cents", "tempered cents"],
                 "<img src=x onerror=alert(1)> & stretched", ["0", "400", "800", "1210 cents"]),
                ("mixed", ["4 notes", octave, "mixed"],
                 "", ["0", "100", "100", "386.3", "1200 cents"]),
                ("pelog", ["7 notes", octave, "tempered cents", "Gamelan"],
                 "Seven notes, as they were measured", None)):
            self.enlarge(stem)
            shown = ff.js(ONE)
            self.assertEqual(shown[:3], [stem + ".scl", DOT.join(what),
                                         says or "(the file does not say what it is)"])
            if notes:
                self.assertEqual(shown[3], DOT.join(notes))
            self.assertTrue(ff.js(INKED, "#ring, #ruler"), stem)
            ff.click("#back")
            self.assertEqual(ff.js(AT), stem + ".scl: " + says if says else stem + ".scl")
        self.assertFalse(ff.has("#scales img") or ff.has("#grid b") or ff.has("#one b"))

        # Use it: the keys play it, and the Sound tab has it as a file that was chosen there
        self.enlarge("ptolemy")
        self.assertEqual((ff.js(ONE), ff.text("#playing"), ff.text("#used")),
                         (ptolemy, "The keys play " + test_pianotool.PLAYS[6:], ""))
        ff.click("#use")
        is_it = "ptolemy.scl (Ptolemy's intense diatonic, 7 notes to 1200 cents)"
        ff.until("return document.querySelector('#playing').textContent.startsWith(arguments[0])",
                 "The keys play " + is_it + ", ")
        plays = self.voice()[0]
        self.assertTrue(plays.startswith("plays " + is_it + ", ")
                        and plays.endswith(", from note 48 (the tuning chosen here)"), plays)
        self.assertEqual((ff.text("#playing"), ff.text("#plays"), ff.text("#scale-is"),
                          ff.text("#used"), ff.has("#use:disabled")),
                         ("The keys play " + plays[6:], plays, is_it, "", False))
        # Escape is Back: the scale that was shown is where the keyboard is, and the grid
        # is where it was
        ff.keys("#hear", ESCAPE)
        self.assertEqual((ff.js(LARGE), ff.js(AT)),
                         ([False, True], "ptolemy.scl: Ptolemy's intense diatonic"))
        # a name that an address would take apart is used like any other, and is text
        # wherever it is shown
        self.enlarge(MARK)
        ff.click("#use")
        is_it = MARK + ".scl (<img src=x onerror=alert(1)> & stretched, 3 notes to 1210 cents)"
        ff.until("return document.querySelector('#playing').textContent.startsWith(arguments[0])",
                 "The keys play " + is_it + ", ")
        self.assertEqual((self.voice()[0][:len(is_it) + 6], ff.text("#scale-is"), ff.text("#used"),
                          ff.has("img") or ff.has("#sound b")),
                         ("plays " + is_it, is_it, "", False))
        ff.click("#back")
        self.to_the_end("z299")
        top = ff.js("return document.querySelector('#grid').scrollTop")
        self.assertGreater(top, 1000)
        self.enlarge("z299")
        ff.click("#back")
        self.assertEqual((ff.js("return document.querySelector('#grid').scrollTop"), ff.js(AT)),
                         (top, "z299.scl: Filler 299"))
        # and where it was before the first of them, if more than one was shown
        self.enlarge("z298")
        ff.click("#any")
        ff.click("#back")
        self.assertEqual(ff.js("return document.querySelector('#grid').scrollTop"), top)
        # nor does the grid move for a scale that is just out of sight, in a row above
        # the ones that show: the keyboard is at it afterwards, and it is not brought
        # into sight
        above = ("[...document.querySelectorAll('#grid button.cell')]"
                 ".find(cell => cell.style.top === '900px')")
        ff.js("document.querySelector('#grid').scrollTop = 1030")
        ff.until("return %s !== undefined" % above)
        title = ff.js("const cell = %s; cell.click(); return cell.title" % above)
        self.assertEqual(ff.js(LARGE), [True, False])
        ff.click("#back")
        self.assertEqual((ff.js("return document.querySelector('#grid').scrollTop"), ff.js(AT)),
                         (1030, title))
        ff.js("document.querySelector('#grid').scrollTop = 0")
        self.assertEqual(self.cells("bp"), cells)

        # a narrow window: fewer scales in a row, and nothing to scroll sideways for. It
        # is made narrow while one scale is shown: the grid is laid out when it is back
        window = ff.call("WebDriver:GetWindowRect", {})
        self.addCleanup(ff.call, "WebDriver:SetWindowRect",
                        {"width": window["width"], "height": window["height"]})
        self.enlarge("ptolemy")
        ff.js("addEventListener('resize',"
              "  () => { document.documentElement.dataset.wide = innerWidth; })")
        ff.call("WebDriver:SetWindowRect", {"width": 520, "height": 700})
        ff.until("return Number(document.documentElement.dataset.wide) < 600")
        ff.click("#back")
        narrow = ff.js(ACROSS)
        self.assertTrue(1 < narrow < across, (narrow, across))
        self.assertEqual((ff.js(CELLS)[:11], ff.js("return document.querySelector('#pad')"
                                                  ".style.height")),
                         (named, "%dpx" % (math.ceil(311 / narrow) * 100)))
        self.assertTrue(ff.js("const all = document.documentElement;"
                              "return all.scrollWidth <= all.clientWidth"))
        ff.shot("scales-narrow")
        # and as many as before when the window is as wide as before, which it is made
        # with the grid in sight
        ff.call("WebDriver:SetWindowRect", {"width": window["width"], "height": window["height"]})
        ff.until("return (() => { %s })() === arguments[0]" % ACROSS, across)
        self.assertEqual(ff.js(CELLS)[:11], named)

        # pianotool is gone: a scale cannot be used, and that is said
        self.enlarge("five")
        self.end()
        ff.click("#use")
        self.shows("#used", "pianotool does not answer")
        self.assertEqual((ff.js("return document.querySelector('#used').className"),
                          ff.has("#use:disabled")), ("not", False))
        # which is said of that scale, and not of the next one
        ff.click("#any")
        self.assertEqual((ff.text("#used"), ff.js("return document.querySelector('#used')"
                                                  ".className")), ("", "dim"))

    def caught(self, ending, struck):
        """The lines that went to the instrument since they were forgotten
        last, once they end so and have so many notes struck among them."""
        self.ff.until(
            "const lines = JSON.parse(document.documentElement.dataset.caught);"
            "const end = arguments[0];"
            "return lines.filter(line => line.startsWith('on ')).length >= arguments[1] &&"
            "  lines.slice(lines.length - end.length).join('\\n') === end.join('\\n')",
            ending, struck)
        return json.loads(self.ff.js(CAUGHT))

    def heard(self, lines, tuning, notes, own, between=(), low=60):
        """These are the lines of a scale that was heard to its end: its
        tuning, with its first note at middle C, or as low as is said; its
        notes one after another, and every one of them let go; then the
        tuning of what the keys play again. And whatever else came between."""
        keys = [HEARD_KEYS + i for i in range(len(notes))]
        ons = ["on %d %s 90" % (key, note) for key, note in zip(keys, notes)]
        offs = ["off %d" % key for key in keys]
        self.assertEqual((lines[:2], lines[-2:]), ([tuning, "base %d" % low], own))
        self.assertEqual([line for line in lines
                          if line.startswith("on ") and line not in between], ons)
        self.assertEqual(sorted(lines[2:-2]), sorted(ons + offs + list(between)))
        for on, off in zip(ons, offs):
            self.assertLess(lines.index(on), lines.index(off))

    def told(self):
        """What the page has told its listener since that is kept (TOLD)."""
        return json.loads(self.ff.js("return document.documentElement.dataset.told"))

    def cut_short(self, lines, tuning):
        """These are the lines of a scale that was heard for its first few
        notes and no further: each of those was let go, and no more come."""
        struck = [line.split()[1] for line in lines if line.startswith("on ")]
        self.assertEqual(struck, [str(HEARD_KEYS + i) for i in range(len(struck))])
        self.assertLess(len(struck), 8)
        self.assertEqual((lines[:2], sorted(line.split()[1] for line in lines[2:-2]
                                            if line.startswith("off "))),
                         ([tuning, "base 60"], struck))
        time.sleep(0.6)
        self.assertEqual(json.loads(self.ff.js(CAUGHT)), lines)

    def test_a_scale_is_heard_before_it_is_used(self):
        ff, scl = self.ff, test_pianotool.scl
        w = self.open(3, "--scales", self.shelf({
            "wide.scl": scl("Six octaves", *("%d.0" % (1200 * n) for n in range(1, 7))),
            "vast.scl": scl("Ten octaves, and a note below the first", "-1300.0", "2400.0",
                            "4800.0", "7200.0", "9600.0", "12000.0")}))
        self.scales_tab("313 scales")
        own = ["tuning equal 12 1200", "base 48"]
        # the sound is off. Hear it turns it on, in its click, and the scale is heard
        self.enlarge("five")
        self.assertEqual((ff.text("#speaker"), ff.text("#loud")),
                         ("Turn the sound on", "the sound is off"))
        ff.js(SCRIPT, TOLD)
        ff.click("#hear")
        ff.until(SOUNDS % "on: ")
        ff.until("return Number(document.querySelector('#loud').dataset.most) > 0.01")
        self.assertEqual((ff.text("#speaker"), ff.text("#used"), ff.has("#hear:disabled")),
                         ("Turn the sound off", "", False))
        # not before pianotool has said what the instrument is to be, which it is asked
        # when the sound is on
        told = self.told()
        self.assertEqual([sorted(said) for said in told[:2]], [["at", "listen"], ["at", "tried"]])
        self.assertGreater(told[1]["at"], told[0]["at"])
        ff.click("#back")

        # what the instrument is told of it: the scale for a tuning, so that the sound is
        # fitted to it, each note with a key that no tile has, and the keys' tuning again
        ff.js(SCRIPT, CATCH)
        self.enlarge("five")
        ff.click("#hear")
        self.heard(self.caught(own, 6), "tuning notes 240 480 720 960 1200",
                   ["60", "62.4", "64.8", "67.2", "69.6", "72"], own)
        # none of it is a key's: the page shows none struck, and the keys play what they did
        self.assertEqual((ff.text("#struck"), self.voice()[0], ff.text("#playing")),
                         ("none yet", test_pianotool.PLAYS,
                          "The keys play " + test_pianotool.PLAYS[6:]))
        ff.click("#back")
        # a period that is a long way up: from lower than middle C, so that more of it
        # is heard, and no note of it that is above all that sounds, or below
        for stem, low, tuning, notes in (
                ("wide", 36, "1200 2400 3600 4800 6000 7200",
                 ["36", "48", "60", "72", "84", "96", "108"]),
                ("vast", 24, "-1300 2400 4800 7200 9600 12000", ["24", "48", "72", "96", "120"])):
            self.enlarge(stem)
            ff.js(SCRIPT, FORGET)
            ff.click("#hear")
            self.heard(self.caught(own, len(notes)), "tuning notes " + tuning, notes, own,
                       low=low)
            ff.click("#back")
        # a scale of many notes: every so many of them, and the period at the end
        self.enlarge("many")
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        many = "tuning notes " + " ".join(str(10 * n) for n in range(1, 121))
        notes = ["60", "60.8", "61.6", "62.4", "63.2", "64", "64.8", "65.6", "66.4", "67.2",
                 "68", "68.8", "69.6", "70.4", "71.2", "72"]
        self.heard(self.caught(own, 16), many, notes, own)

        # what the keys play is changed while a scale is heard: the instrument is told, and
        # has the scale that is heard again at once. In the end it has what the keys play
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        self.caught([], 3)
        self.in_words("equal 19")
        new = ["tuning equal 19 1200", "base 48"]
        said = ["alloff"] + new + [many, "base 60"]
        lines = self.caught(new, 16)
        self.heard(lines, many, notes, new, said)
        at = lines.index("alloff")
        self.assertEqual(lines[at:at + 5], said)

        # Back cuts it short: the note that sounds is let go, and no more of them come
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        self.caught([], 2)
        ff.click("#back")
        self.cut_short(self.caught(new, 2), many)
        self.assertEqual((ff.text("#struck"), ff.js(LARGE)), ("none yet", [False, True]))
        # so does Use it, and the scale is what the keys play from then on
        self.enlarge("many")
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        self.caught([], 2)
        ff.click("#use")
        used = [many, "base 48"]
        lines = self.caught(["alloff"] + used, 2)
        self.cut_short(lines, many)
        self.assertEqual(lines[-5:-3], new)
        # and Surprise me, which shows another scale
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        self.caught([], 2)
        ff.click("#any")
        self.cut_short(self.caught(used, 2), many)
        ff.click("#back")
        # Hear it once more while it is heard: from the first note again
        self.enlarge("many")
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        self.caught([], 3)
        ff.click("#hear")
        lines = self.caught(used, 19)
        keys = [int(line.split()[1]) - HEARD_KEYS for line in lines if line.startswith("on ")]
        first = len(keys) - 16
        self.assertTrue(3 <= first < 8, keys)
        self.assertEqual(keys, list(range(first)) + list(range(16)))
        self.assertEqual(sorted(int(line.split()[1]) - HEARD_KEYS for line in lines
                                if line.startswith("off ")), sorted(keys))
        self.assertEqual([lines.count(line) for line in ("base 60", "base 48")], [2, 2])

        # a key of a tile is struck while a scale is heard: it sounds among the scale's
        # notes, and the instrument is not told the scale's tuning again for it
        ff.js(SCRIPT, FORGET)
        ff.click("#hear")
        self.caught([], 2)
        self.key(w, 65535, 10, 1)
        lines = self.caught(used, 17)
        keys = [line for line in lines[2:-2]
                if line.split()[0] in ("on", "press") and int(line.split()[1]) < HEARD_KEYS]
        self.assertEqual([line.split()[0] for line in keys[:1]], ["on"])
        self.heard(lines, many, notes, used, keys)
        self.let_go(w)

        # the sound is off, and the scale is used before Hear it has the sound on: it
        # is not heard then
        ff.click("#speaker")
        ff.until(SOUNDS % "off. ")
        before = len(self.told())
        ff.js("document.querySelector('#hear').addEventListener('click',"
              "  () => document.querySelector('#use').click(), {once: true})")
        ff.click("#hear")
        ff.until(SOUNDS % "on: ")
        ff.until("return !document.querySelector('#hear').disabled")
        self.assertEqual(([sorted(said) for said in self.told()[before:]], ff.text("#used")),
                         ([["at", "listen"]], ""))

        # no sound is to be had, with pianotool gone: Hear it says so, and where the reason is
        ff.click("#speaker")
        ff.until(SOUNDS % "off. ")
        self.end()
        ff.click("#hear")
        self.shows("#used", "There is no sound to hear it with: the Sound tab says why")
        self.assertEqual((ff.js("return document.querySelector('#used').className"),
                          ff.has("#hear:disabled"), ff.has("#sounds.not")), ("not", False, True))

    def test_a_scale_is_used_with_no_hub_and_then_one(self):
        ff = self.ff
        w = self.start(3, cables=test_monitor.CORNER)
        w.pipe("p 0 h")                 # the hub has no power: its port says nothing
        w.run(20)
        self.port = self.begin("--scales", self.shelf())
        self.assertRegex(self.said(), "^no hub yet: ")
        ff.go("http://127.0.0.1:%d/#sound" % self.port)
        self.addCleanup(ff.right)
        # pianotool does not say which scales it has: that is said, and nothing is shown.
        # The tab is opened once more, and it is asked again: what it says then is not
        # taken for scales, as it says that there is no such thing
        ff.js(SCRIPT, ASKED)
        asked = "return document.documentElement.dataset.asked"
        for times in "12":
            ff.click("nav button[data-tab=scales]")
            self.shows("#found", "pianotool did not say which scales it has: it is asked again "
                       "when this tab is opened next")
            self.assertTrue(ff.has("#found.not") and ff.has("#any:disabled"))
            self.assertEqual((ff.js(LARGE), ff.text("#credit"), ff.js(asked)),
                             ([True, True], "", times))
            ff.click("nav button[data-tab=sound]")
        # the third time it is said. It is not asked after that, however often the tab
        # is opened
        for _ in range(2):
            self.scales_tab()
            self.assertFalse(ff.has("#found.not") or ff.has("#any:disabled"))
            self.assertEqual((ff.js(LARGE), ff.js(asked)), ([False, True], "3"))
            ff.click("nav button[data-tab=sound]")
        self.scales_tab()
        # with no hub nothing plays. A scale is used all the same: for when one comes
        self.enlarge("five")
        self.assertEqual((ff.text("#playing"), ff.text("#used")),
                         ("Nothing plays: the hub has not said its settings yet", ""))
        # and it is heard. No tuning was ever said for the keys: after it the instrument
        # has none, as when it began
        ff.click("#hear")
        ff.until(SOUNDS % "on: ")
        ff.until("return !document.querySelector('#hear').disabled")
        ff.click("#back")
        ff.js(SCRIPT, CATCH)
        self.enlarge("five")
        ff.click("#hear")
        none = ["tuning none", "base 60"]
        self.heard(self.caught(none, 6), "tuning notes 240 480 720 960 1200",
                   ["60", "62.4", "64.8", "67.2", "69.6", "72"], none)
        ff.click("#use")
        self.shows("#used", "It is what the keys play once they do")
        self.assertEqual((ff.js("return document.querySelector('#used').className"),
                          ff.text("#playing")),
                         ("dim", "Nothing plays: the hub has not said its settings yet"))
        # the hub comes
        w.after(50, lambda: w.pipe("p 1 h"))
        plays = "plays five.scl (Five equal steps, 5 notes to 1200 cents), "
        line = self.said()
        while not line.startswith(plays):
            self.assertRegex(line, "^no hub yet: ")
            line = self.said()
        self.assertRegex(self.said(), "^piano hub, firmware ")
        self.shows("#playing", "The keys play " + line[6:])
        self.assertEqual(self.voice()[0], line)
        # it is used once more, now that the keys play it: there is no more to say of that
        ff.click("#use")
        ff.until("return !document.querySelector('#use').disabled")
        self.assertEqual((ff.text("#used"), ff.text("#playing")),
                         ("", "The keys play " + line[6:]))
        self.end()

    def test_the_scales_inside_this_pianotool(self):
        """The ones it is built with: the Scala scale archive's, some
        thousands of them (pianotool/scales.pack)."""
        ff = self.ff
        self.open()
        inside = json.loads(self.get(self.port, "/scales")[1])
        count = len(inside["scales"])
        ff.click("nav button[data-tab=scales]")
        # whose they are is said, and of so many only the ones that are seen are drawn
        self.assertGreater(count, 5000)
        self.shows("#found", "%d scales" % count)
        self.assertEqual((ff.text("#credit"), ff.js(LARGE), ff.js(BARS)[0],
                          ff.js(LINES, "family")[0], ff.text("#left-out summary")),
                         (test_pianotool.CREDIT, [False, True], "All %d on, said" % count,
                          "All families%s%d" % (DOT, count),
                          "%d files are left out, and why" % inside["refused"]))
        self.assertEqual(ff.text("#left-out pre"), "\n".join(inside["why"]))
        cells, across = ff.js(CELLS), ff.js(ACROSS)
        self.assertEqual(cells, [scale[0][:-4] for scale in inside["scales"][:len(cells)]])
        self.assertTrue(4 < across < len(cells) < 200, (across, len(cells)))
        self.assertTrue(ff.js(INKED, "#grid canvas"))
        last = self.to_the_end(inside["scales"][-1][0][:-4])
        self.assertLess(len(last), 200)
        # one of them is used
        self.enlarge(last[-1])
        ff.click("#use")
        ff.until("return document.querySelector('#playing').textContent.startsWith(arguments[0])",
                 "The keys play %s (" % inside["scales"][-1][0])
        self.assertEqual("The keys play " + self.voice()[0][6:], ff.text("#playing"))
        self.end()

    def test_a_directory_with_no_scale_in_it(self):
        ff = self.ff
        where = os.path.join(self.dir.name, "shelf")
        os.mkdir(where)
        for name, data in (("none.scl", b"nothing\n"), ("Empty.SCL", b"")):
            with open(os.path.join(where, name), "wb") as f:
                f.write(data)
        self.open(3, "--scales", where)
        self.scales_tab("none of the files of %s is a scale" % where)
        self.assertEqual((ff.js(LARGE), ff.text("#credit"), ff.has("#any:disabled"),
                          ff.has("#found.not"), ff.text("#left-out summary")),
                         ([True, True], "The scale files of " + where, True, False,
                          "2 files are left out, and why"))
        why = ff.text("#left-out pre").split("\n")
        self.assertEqual(len(why), 2)
        self.assertRegex(why[0], r"^Empty\.SCL: ")
        self.assertEqual(why[1], "none.scl: " + test_pianotool.NO_SCALE)
        self.end()

    def test_a_directory_with_one_scale_in_it(self):
        """And more files that are none than the page is told the reasons of.
        The page is opened at the Scales tab, by its address."""
        ff = self.ff
        where = os.path.join(self.dir.name, "shelf")
        os.mkdir(where)
        files = {"no%03d.scl" % n: b"nothing\n" for n in range(103)}
        files["only.scl"] = test_pianotool.scl("The only one", "3/2", "2/1")
        for name, data in files.items():
            with open(os.path.join(where, name), "wb") as f:
                f.write(data)
        self.start(3, cables=test_monitor.CORNER)
        self.port = self.begin("--scales", where)
        self.hello()
        ff.go("http://127.0.0.1:%d/#scales" % self.port)
        self.addCleanup(ff.right)
        self.shows("#found", "1 scale")
        self.assertEqual((ff.js(CELLS), ff.js(BARS), ff.js(TITLES), ff.js(LARGE),
                          ff.text("#left-out summary")),
                         (["only"], ["All 1 on, said", "2 1"],
                          ["any number of notes: 1 scale", "2 notes: 1 scale"], [False, True],
                          "103 files are left out, and why"))
        why = ff.text("#left-out pre").split("\n")
        self.assertEqual(why, ["no%03d.scl: %s" % (n, test_pianotool.NO_SCALE)
                               for n in range(100)] + ["and 3 more"])
        self.end()


if __name__ == "__main__":
    unittest.main()
