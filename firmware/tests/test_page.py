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
import test_update      # noqa: E402

FIREFOX = os.environ.get("FIREFOX") or shutil.which("firefox")
SHOTS = os.environ.get("SHOTS")
ENTER = ""        # the key, as WebDriver names it
UP, DOWN = "\ue013", "\ue015"
LOG = "document.querySelector('#log').textContent"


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
            for name, value in (("marionette.port", port),
                                ("browser.shell.checkDefaultBrowser", "false"),
                                ("browser.aboutwelcome.enabled", "false"),
                                ("datareporting.policy.dataSubmissionEnabled", "false"),
                                ("app.update.auto", "false")):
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
        self.call("WebDriver:Navigate", {"url": url})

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

    def open(self, tiles=3):
        """pianotool with a keyboard, and its page in the browser."""
        w = self.start(3, cables=test_monitor.CORNER) if tiles == 3 else self.start(tiles)
        self.port = self.begin()
        self.assertRegex(self.said(), "^piano hub, firmware ")
        self.ff.go("http://127.0.0.1:%d/" % self.port)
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
        ff.go("http://127.0.0.1:%d/#programs" % self.port)
        self.assertEqual(ff.js("return document.querySelector('nav button.on').dataset.tab"),
                         "programs")
        ff.until(STATE % "done")
        self.assertEqual(ff.text("#said"), "\n".join(job["lines"]))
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


if __name__ == "__main__":
    unittest.main()
