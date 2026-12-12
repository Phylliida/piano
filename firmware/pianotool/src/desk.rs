//! What the page asks to have done, and what is said while it is done.
//!
//! The page's server takes what is asked (it has a thread for each
//! request). The thread that has the hub does it, one job at a time,
//! between two looks at the keyboard. The desk is where the two meet: the
//! job that waits, and what the one that runs has said so far. And the
//! lines that the page types for the hub's console, which the thread with
//! the hub asks between two looks.

use std::collections::VecDeque;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::time::{Duration, Instant};

use crate::args::ArgError;
use crate::dfu;
use crate::flash;
use crate::json::{Json, Obj};
use crate::update;
use crate::world::{lock, ours, Error, Res, Setup, UsbDevice, UsbFail, World};

const LINES_MOST: usize = 4000; // lines of a job that are kept for the page
const LINES_LESS: usize = 1000; // so many go when there are more
const SLICE: f64 = 0.1; // seconds between two looks at what the page says
const TYPED_MOST: usize = 16; // lines for the console that wait for the hub, at most
const LINE_MOST: usize = 159; // what the hub's console takes in a line (HUB_LINE_MAX)
const PATIENCE_MS: u64 = 20_000; // a typed line waits so long to be sent

const NO_FILE: &str = "the page gives the program that is inside pianotool: no file";
const NO_PORT: &str = "the port is the one this pianotool was started with: no --port";
const NO_BUILD: &str = "the page gives the programs that are inside pianotool: no --build";
pub const STOPPED_FIRST: &str = "stopped before it began";
pub const CTRL_C: &str = "Ctrl-C: this goes on to its end, and then the program ends. \
                          Ctrl-C again stops it now.";
const NOT_TYPED: &str = "nothing was typed";
const NOT_ASCII: &str = "the console takes one line of letters, digits and signs (ASCII)";
const NO_BRIDGE: &str = "`bridge` turns the hub's serial port into a UART on the cable, and its \
                         console is gone until the port is closed: the page has no use for \
                         that (flash does it by itself)";
const TOO_MANY: &str = "too many lines wait for the hub";
const NOT_SENT: &str = "not sent: pianotool did not get to it";
pub const ENDING: &str = "pianotool is ending";

/// What the page can ask for.
pub enum Job {
    Flash(flash::Opt),
    Update(update::Opt),
    /// The hub's first program, over USB: with no hub's port to do it through.
    Hub(dfu::Opt),
}

enum Fate {
    Waits,
    Sent,
    /// The answer's status, and what the console said or why it was not
    /// asked.
    Answered(u16, String),
}

/// A line that the page typed for the hub's console, and what came of it.
pub struct Typed {
    pub line: String,
    fate: Mutex<Fate>,
    came: Condvar,
}

impl Typed {
    /// From the thread with the hub: what the console said to it.
    pub fn answer(&self, code: u16, text: &str) {
        *lock(&self.fate) = Fate::Answered(code, text.to_string());
        self.came.notify_all();
    }

    /// It goes to the hub now. False: the page has given it up.
    fn send(&self) -> bool {
        let mut fate = lock(&self.fate);
        let waits = matches!(*fate, Fate::Waits);
        if waits {
            *fate = Fate::Sent;
        }
        waits
    }

    /// For the page's server: what came of it. A line waits so long to be
    /// sent and is given up then; one that was sent has its answer when
    /// the thread with the hub has it, which waits no longer than it says.
    pub fn wait(&self, patience: Duration) -> (u16, String) {
        let end = Instant::now() + patience;
        let mut fate = lock(&self.fate);
        loop {
            let left = end.saturating_duration_since(Instant::now());
            match &*fate {
                Fate::Answered(code, text) => return (*code, text.clone()),
                Fate::Waits if left.is_zero() => {
                    *fate = Fate::Answered(504, NOT_SENT.to_string());
                }
                Fate::Waits => {
                    fate = self.came.wait_timeout(fate, left).unwrap_or_else(|e| e.into_inner()).0;
                }
                Fate::Sent => fate = self.came.wait(fate).unwrap_or_else(|e| e.into_inner()),
            }
        }
    }
}

struct Inner {
    /// Asked for and not begun.
    waiting: Option<Job>,
    /// Jobs asked for so far: the number of the one that waits, runs or
    /// ran last.
    number: u64,
    /// That one, as it was asked for: "update --check".
    name: String,
    running: bool,
    /// How it ended.
    code: Option<i32>,
    /// What it has said. A page asks for the lines it does not have yet.
    lines: Vec<String>,
    /// So many lines were said before these, and are kept no more.
    dropped: usize,
    /// The line that the next one overwrites.
    progress: String,
    /// What it asks the person, until that is answered.
    question: Option<String>,
    answer: Option<String>,
    /// The page said stop.
    stop: bool,
    /// What the page typed for the console, and the hub has not been
    /// asked yet.
    typed: VecDeque<Arc<Typed>>,
    /// The thread with the hub has ended: nothing is taken any more.
    ended: bool,
}

impl Inner {
    /// How many typed lines wait. (One that the page gave up is not one.)
    fn typed_wait(&mut self) -> usize {
        self.typed.retain(|typed| matches!(*lock(&typed.fate), Fate::Waits));
        self.typed.len()
    }

    /// None of the typed lines that wait is sent: why not.
    fn untyped(&mut self, code: u16, why: &str) {
        for typed in self.typed.drain(..) {
            if typed.send() {
                typed.answer(code, why);
            }
        }
    }

    fn say(&mut self, text: &str) {
        self.progress.clear();
        self.lines.push(text.to_string());
        if self.lines.len() > LINES_MOST {
            self.lines.drain(..LINES_LESS);
            self.dropped += LINES_LESS;
        }
    }
}

pub struct Desk {
    /// What a request that changes anything has to know: only this run's
    /// own page does.
    pub token: String,
    /// Milliseconds a typed line waits to be sent before it is given up.
    pub patience: AtomicU64,
    inner: Mutex<Inner>,
}

/// 128 bits that nobody can guess, in hex. (std seeds its hash maps from
/// the system's random numbers; this is two such seeds at work.)
fn secret() -> String {
    use std::collections::hash_map::RandomState;
    use std::hash::{BuildHasher, Hasher};
    let one = || {
        let mut hasher = RandomState::new().build_hasher();
        hasher.write(b"pianotool");
        hasher.finish()
    };
    format!("{:016x}{:016x}", one(), one())
}

fn bad<T>(text: &str) -> Result<T, (u16, String)> {
    Err((400, text.to_string()))
}

/// Why the console is not the page's while a job is there.
fn has_the_hub(job: &str) -> String {
    format!("`{}` has the hub: the console is free when it is done", job)
}

/// What a command line that is wrong gets, as the terminal has it.
fn usage(tool: &str, usage: &str, help: &str, e: ArgError) -> (u16, String) {
    match e {
        ArgError::Help => (400, format!("usage: pianotool {} {}\n\n{}", tool, usage, help)),
        ArgError::Bad(text) => (
            400,
            format!("usage: pianotool {} {}\npianotool {}: error: {}", tool, usage, tool, text),
        ),
    }
}

impl Desk {
    pub fn new() -> Desk {
        Desk {
            token: secret(),
            patience: AtomicU64::new(PATIENCE_MS),
            inner: Mutex::new(Inner {
                waiting: None,
                number: 0,
                name: String::new(),
                running: false,
                code: None,
                lines: Vec::new(),
                dropped: 0,
                progress: String::new(),
                question: None,
                answer: None,
                stop: false,
                typed: VecDeque::new(),
                ended: false,
            }),
        }
    }

    // ------------------------------------------------------ from the page ---

    /// A job, in the words of a command line: "flash", "--blank". Err: the
    /// answer's status, and why not.
    pub fn order(&self, words: &[String]) -> Result<(), (u16, String)> {
        let Some((tool, rest)) = words.split_first() else {
            return bad("no job was named: there is flash, update and hub");
        };
        let job = match tool.as_str() {
            "flash" => match flash::parse(rest) {
                Ok((_, Some(_))) => return bad(NO_FILE),
                Ok((opt, None)) if opt.port.is_some() => return bad(NO_PORT),
                Ok((opt, None)) => Job::Flash(opt),
                Err(e) => return Err(usage("flash", flash::USAGE, flash::HELP, e)),
            },
            "update" => match update::parse(rest) {
                Ok(opt) if opt.build.is_some() => return bad(NO_BUILD),
                Ok(opt) if opt.port.is_some() => return bad(NO_PORT),
                Ok(opt) => Job::Update(opt),
                Err(e) => return Err(usage("update", update::USAGE, update::HELP, e)),
            },
            "hub" => match dfu::parse(rest) {
                Ok((_, Some(_))) => return bad(NO_FILE),
                Ok((opt, None)) => Job::Hub(opt),
                Err(e) => return Err(usage("hub", dfu::USAGE, dfu::HELP, e)),
            },
            other => {
                return bad(&format!(
                    "no job is called '{}': there is flash, update and hub",
                    other
                ))
            }
        };
        let mut inner = lock(&self.inner);
        if inner.ended {
            return Err((503, ENDING.to_string()));
        }
        if inner.waiting.is_some() || inner.running {
            return Err((409, format!("`{}` is not done yet", inner.name)));
        }
        inner.waiting = Some(job);
        inner.number += 1;
        inner.name = words.join(" ");
        inner.code = None;
        inner.lines.clear();
        inner.dropped = 0;
        inner.progress.clear();
        inner.question = None;
        inner.answer = None;
        inner.stop = false;
        let why = has_the_hub(&inner.name);
        inner.untyped(409, &why);
        Ok(())
    }

    /// A line for the hub's console. Err: the answer's status, and why it
    /// is not sent.
    pub fn type_line(&self, text: &str) -> Result<Arc<Typed>, (u16, String)> {
        let line = text.trim();
        if line.is_empty() {
            return bad(NOT_TYPED);
        }
        if !line.chars().all(|c| (' '..='~').contains(&c)) {
            return bad(NOT_ASCII);
        }
        if line.len() > LINE_MOST {
            return bad(&format!(
                "the console takes {} characters in a line, and this has {}",
                LINE_MOST,
                line.len()
            ));
        }
        if line.split(' ').next() == Some("bridge") {
            return bad(NO_BRIDGE);
        }
        let mut inner = lock(&self.inner);
        if inner.ended {
            return Err((503, ENDING.to_string()));
        }
        if inner.waiting.is_some() || inner.running {
            return Err((409, has_the_hub(&inner.name)));
        }
        if inner.typed_wait() >= TYPED_MOST {
            return Err((503, TOO_MANY.to_string()));
        }
        let typed = Arc::new(Typed {
            line: line.to_string(),
            fate: Mutex::new(Fate::Waits),
            came: Condvar::new(),
        });
        inner.typed.push_back(typed.clone());
        Ok(typed)
    }

    /// What came of a line that was typed: this waits for it.
    pub fn typed_answer(&self, typed: &Typed) -> (u16, String) {
        typed.wait(Duration::from_millis(self.patience.load(Ordering::SeqCst)))
    }

    /// What the person says to the job's question. False: none is asked.
    pub fn answer(&self, text: &str) -> bool {
        let mut inner = lock(&self.inner);
        let Some(question) = inner.question.take() else { return false };
        inner.say(&format!("{}{}", question, text));
        inner.answer = Some(text.to_string());
        true
    }

    /// Stop the job. False: there is none.
    pub fn stop(&self) -> bool {
        let mut inner = lock(&self.inner);
        if inner.waiting.take().is_some() {
            inner.say(STOPPED_FIRST);
            inner.code = Some(130);
            return true;
        }
        inner.stop = inner.running;
        inner.running
    }

    /// For the page: the job, how it does, and what it has said from line
    /// `after` of job `number` on (another job's lines: from its first).
    pub fn report(&self, number: u64, after: usize) -> Json {
        let inner = lock(&self.inner);
        let end = inner.dropped + inner.lines.len();
        let from = if number == inner.number { after.clamp(inner.dropped, end) } else { inner.dropped };
        let state = match (&inner.waiting, inner.running, inner.code) {
            (Some(_), _, _) => "waiting",
            (None, true, _) => "running",
            (None, false, Some(_)) => "done",
            (None, false, None) => "",
        };
        let text = |text: &Option<String>| text.as_deref().map_or(Json::Null, Json::text);
        Json::Map(
            Obj::new()
                .with("number", Json::Int(inner.number as i64))
                .with("job", Json::text(&inner.name))
                .with("state", Json::text(state))
                .with("code", inner.code.map_or(Json::Null, |code| Json::Int(code as i64)))
                .with("from", Json::Int(from as i64))
                .with("lines", Json::texts(&inner.lines[from - inner.dropped..]))
                .with("progress", Json::text(&inner.progress))
                .with("question", text(&inner.question)),
        )
    }

    // --------------------------------------- from the thread with the hub ---

    /// Does a job wait?
    pub fn waits(&self) -> bool {
        lock(&self.inner).waiting.is_some()
    }

    /// Does a line for the console wait?
    pub fn typed_waits(&self) -> bool {
        lock(&self.inner).typed_wait() > 0
    }

    /// The next line for the console: it is sent now.
    pub fn typed(&self) -> Option<Arc<Typed>> {
        let mut inner = lock(&self.inner);
        while let Some(typed) = inner.typed.pop_front() {
            if typed.send() {
                return Some(typed);
            }
        }
        None
    }

    /// None of the lines for the console that wait is sent: why not.
    pub fn untyped(&self, code: u16, why: &str) {
        lock(&self.inner).untyped(code, why);
    }

    /// The thread with the hub ends: what waits is not done, and nothing
    /// more is taken. The name of a job that waited.
    pub fn end(&self) -> Option<String> {
        let mut inner = lock(&self.inner);
        inner.ended = true;
        inner.untyped(503, ENDING);
        inner.waiting.take()?;
        inner.say(&format!("not begun: {}", ENDING));
        inner.code = Some(130);
        Some(inner.name.clone())
    }

    /// The job that waits, and its name: it runs from now on.
    pub fn take(&self) -> Option<(Job, String)> {
        let mut inner = lock(&self.inner);
        let job = inner.waiting.take()?;
        inner.running = true;
        Some((job, inner.name.clone()))
    }

    /// It has ended.
    pub fn done(&self, code: i32) {
        let mut inner = lock(&self.inner);
        inner.running = false;
        inner.code = Some(code);
        inner.progress.clear();
        inner.question = None;
        inner.answer = None;
        inner.stop = false;
    }

    pub fn say(&self, text: &str) {
        lock(&self.inner).say(text);
    }

    pub fn progress(&self, text: &str) {
        lock(&self.inner).progress = text.to_string();
    }

    pub fn ask(&self, text: &str) {
        let mut inner = lock(&self.inner);
        inner.progress.clear();
        inner.question = Some(text.to_string());
        inner.answer = None;
    }

    /// What was answered, once.
    pub fn answered(&self) -> Option<String> {
        lock(&self.inner).answer.take()
    }

    /// Nobody waits for the answer any more.
    pub fn unask(&self) {
        lock(&self.inner).question = None;
    }

    /// Has the page said stop? Said once for each time: what the job does
    /// to leave things in order is not stopped by what stopped the job.
    pub fn stop_asked(&self) -> bool {
        std::mem::take(&mut lock(&self.inner).stop)
    }
}

/// The world of a job that the page asked for. The port and the clock are
/// the program's; the person is at the page, and what is said goes to the
/// terminal as well.
pub struct Paged<'a> {
    w: &'a mut dyn World,
    desk: &'a Desk,
    /// Ctrl-C has come, and it was said what it does here.
    told: bool,
}

impl<'a> Paged<'a> {
    pub fn new(w: &'a mut dyn World, desk: &'a Desk) -> Paged<'a> {
        Paged { w, desk, told: false }
    }

    /// Before every wait: has the page said stop? And Ctrl-C, once, does
    /// not leave a job half done. (Twice, and the program's world says
    /// stop itself.)
    fn look(&mut self) -> Res<()> {
        if self.desk.stop_asked() {
            return Err(Error::Stop);
        }
        if self.w.stop()? && !self.told {
            self.told = true;
            self.say(CTRL_C);
        }
        Ok(())
    }
}

impl World for Paged<'_> {
    fn find_hub(&mut self) -> Res<String> {
        self.w.find_hub()
    }

    fn open(&mut self, name: &str) -> Res<()> {
        self.w.open(name)
    }

    fn close(&mut self) {
        self.w.close()
    }

    fn write(&mut self, data: &[u8]) -> Res<()> {
        self.w.write(data)
    }

    fn read(&mut self, wait: f64) -> Res<Vec<u8>> {
        let end = self.w.now() + wait;
        loop {
            self.look()?;
            let left = end - self.w.now();
            let data = self.w.read(left.clamp(0.0, SLICE))?;
            if !data.is_empty() || left <= SLICE {
                return Ok(data);
            }
        }
    }

    fn set_dtr(&mut self, on: bool) -> Res<()> {
        self.w.set_dtr(on)
    }

    fn now(&mut self) -> f64 {
        self.w.now()
    }

    fn sleep(&mut self, seconds: f64) -> Res<()> {
        let end = self.w.now() + seconds;
        loop {
            self.look()?;
            let left = end - self.w.now();
            if left <= 0.0 {
                return Ok(());
            }
            self.w.sleep(left.min(SLICE))?;
        }
    }

    fn say(&mut self, text: &str) {
        self.w.say(text);
        self.desk.say(&ours(text));
    }

    fn progress(&mut self, text: &str) {
        self.w.progress(text);
        self.desk.progress(text);
    }

    fn prompt(&mut self, text: &str) -> Res<String> {
        self.w.say(&format!("{}(the page asks this)", text));
        self.desk.ask(&ours(text));
        let answer = (|| -> Res<String> {
            loop {
                if let Some(answer) = self.desk.answered() {
                    return Ok(answer);
                }
                // the program is to end: who would answer?
                if self.desk.stop_asked() || self.w.stop()? {
                    return Err(Error::Stop);
                }
                self.w.sleep(SLICE)?;
            }
        })();
        self.desk.unask();
        answer
    }

    fn stop(&mut self) -> Res<bool> {
        self.w.stop()
    }

    // USB is the program's: a job that works on it sleeps between its
    // transfers, however briefly, and that is where it is stopped.

    fn usb_list(&mut self) -> Res<Vec<UsbDevice>> {
        self.w.usb_list()
    }

    fn usb_open(&mut self, device: &UsbDevice) -> Res<()> {
        self.w.usb_open(device)
    }

    fn usb_close(&mut self) {
        self.w.usb_close()
    }

    fn usb_claim(&mut self, interface: u8) -> Res<()> {
        self.w.usb_claim(interface)
    }

    fn usb_alt(&mut self, interface: u8, alt: u8) -> Res<()> {
        self.w.usb_alt(interface, alt)
    }

    fn usb_out(&mut self, setup: Setup, data: &[u8]) -> Result<(), UsbFail> {
        self.w.usb_out(setup, data)
    }

    fn usb_in(&mut self, setup: Setup, length: usize) -> Result<Vec<u8>, UsbFail> {
        self.w.usb_in(setup, length)
    }
}
