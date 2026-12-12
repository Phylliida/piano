//! The keyboard on a page while it is played: tools/monitor.py's Feed,
//! Session, watch and main. What is known of the keyboard is model.rs; the
//! page's server is http.rs.
//!
//! One thread talks with the hub (`watch`, in the thread that has the
//! `World`); the page's server has its own, one for each page that asks.
//! Between them is the `Feed`: the model behind a lock, and the pages that
//! listen for what changes in it.
//!
//! What the script has not: the page can ask for a flash or an update
//! (desk.rs). `watch` leaves the hub as it was found, lets the job have
//! the port, and begins again when it is done. And the page can type a
//! line for the hub's console: that is asked between two looks at what
//! the hub sends by itself, and the page gets the answer.

use std::collections::{BTreeMap, VecDeque};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex, MutexGuard};
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use crate::args::{unknown, Arg, ArgError, Args};
use crate::desk::{Desk, Job, Paged, ENDING};
use crate::flash;
use crate::http;
use crate::hub::Hub;
use crate::inside;
use crate::json::Json;
use crate::model::Model;
use crate::update;
use crate::world::{lock, Error, Res, Scan, World};

pub const HTTP_PORT: u16 = 8137;

/// How the lines begin that the hub sends by itself.
const STREAMS: [&str; 5] = ["ev ", "depth ", "log ", "adc ", "power: "];

const POLL: f64 = 1.0; // seconds between two rounds of questions
const INFO_A_ROUND: usize = 8; // so many tiles' `info` in one round
const SETTINGS_EVERY: u64 = 5; // rounds between two looks at the settings
const FLUSH: f64 = 0.03; // seconds between two messages to the pages
const BACK_POLL: f64 = 1.0; // seconds between two tries for a hub that is not there
pub const FEED_QUEUE: usize = 2000; // messages a page may be behind
pub const KEEP_ALIVE: f64 = 2.0; // seconds of silence on /events
const ANSWER_WAIT: f64 = 3.0;
const TYPED_WAIT: f64 = 10.0; // seconds for the answer to a line that the page typed


pub const USAGE: &str = "[-h] [--port PORT] [--http-port N] [--keep-posmode] [-v]";

pub const HELP: &str = "\
Show the keyboard on a page in the browser while it is played: every key's
depth, the notes, the cables' rates and what goes wrong on them.

options:
  -h, --help      show this help message and exit
  --port PORT     the hub's serial port (default: found by its USB ID)
  --http-port N   where the page is served, on 127.0.0.1 (default 8137; 0: any
                  free one)
  --keep-posmode  leave the tiles' `posmode` alone: the page shows only what
                  they send by themselves
  -v, --verbose   show every console command and its answer

firmware/tools/monitor.py, which this is a port of, says at its top what it
does to the hub and the tiles.";

// ------------------------------------------------------------ to the pages ---

/// One page that listens: what it has not been sent yet.
pub struct Listener {
    /// None: the end.
    queue: Mutex<VecDeque<Option<Arc<str>>>>,
    more: Condvar,
    /// Nothing more comes: it was cut off, or the feed has closed.
    dead: AtomicBool,
    /// It did not read, and was cut off: what waits is not worth sending.
    cut: AtomicBool,
}

impl Listener {
    fn new() -> Listener {
        Listener {
            queue: Mutex::new(VecDeque::new()),
            more: Condvar::new(),
            dead: AtomicBool::new(false),
            cut: AtomicBool::new(false),
        }
    }

    /// False: it is full.
    fn put(&self, message: Option<Arc<str>>) -> bool {
        let mut queue = lock(&self.queue);
        if queue.len() >= FEED_QUEUE {
            return false;
        }
        queue.push_back(message);
        self.more.notify_one();
        true
    }

    /// The next message, waiting so long for one; None if none came. The
    /// message that is None is the end.
    pub fn get(&self, wait: Duration) -> Option<Option<Arc<str>>> {
        let end = Instant::now() + wait;
        let mut queue = lock(&self.queue);
        loop {
            if let Some(message) = queue.pop_front() {
                return Some(message);
            }
            let left = end.saturating_duration_since(Instant::now());
            if left.is_zero() {
                return None;
            }
            queue = self.more.wait_timeout(queue, left).unwrap_or_else(|e| e.into_inner()).0;
        }
    }

    pub fn waiting(&self) -> usize {
        lock(&self.queue).len()
    }

    pub fn dead(&self) -> bool {
        self.dead.load(Ordering::SeqCst)
    }

    pub fn cut(&self) -> bool {
        self.cut.load(Ordering::SeqCst)
    }
}

struct Pages {
    listeners: Vec<Arc<Listener>>,
    closed: bool,
}

/// The model, and what goes to the pages that are open. Each gets the
/// whole state when it joins and what is published from then on, in that
/// order.
pub struct Feed {
    model: Mutex<Model>,
    pages: Mutex<Pages>,
}

impl Feed {
    pub fn new(model: Model) -> Feed {
        Feed {
            model: Mutex::new(model),
            pages: Mutex::new(Pages { listeners: Vec::new(), closed: false }),
        }
    }

    /// The model, for one call: nobody keeps it while waiting for anything.
    pub fn model(&self) -> MutexGuard<'_, Model> {
        lock(&self.model)
    }

    pub fn join(&self) -> Arc<Listener> {
        let one = Arc::new(Listener::new());
        let mut pages = lock(&self.pages);
        one.dead.store(pages.closed, Ordering::SeqCst);
        one.put(Some(self.model().state().packed().into()));
        pages.listeners.push(one.clone());
        one
    }

    pub fn leave(&self, one: &Arc<Listener>) {
        lock(&self.pages).listeners.retain(|other| !Arc::ptr_eq(other, one));
    }

    pub fn publish(&self, message: &Json) {
        self.publish_text(&message.packed());
    }

    /// A message as it goes out: JSON in one line.
    pub fn publish_text(&self, message: &str) {
        let message: Arc<str> = message.into();
        lock(&self.pages).listeners.retain(|one| {
            if one.put(Some(message.clone())) {
                return true;
            }
            // A page that does not read. It is cut off, asks again by
            // itself and begins with the whole state.
            one.cut.store(true, Ordering::SeqCst);
            one.dead.store(true, Ordering::SeqCst);
            false
        });
    }

    /// The end. A page still gets what waits for it (the script's does
    /// not: there the last state may or may not arrive).
    pub fn close(&self) {
        let mut pages = lock(&self.pages);
        pages.closed = true;
        for one in pages.listeners.drain(..) {
            one.dead.store(true, Ordering::SeqCst);
            if !one.put(None) {
                one.cut.store(true, Ordering::SeqCst); // full: it would wait for an end that is not there
            }
            one.more.notify_one();
        }
    }

    pub fn listeners(&self) -> Vec<Arc<Listener>> {
        lock(&self.pages).listeners.clone()
    }
}

// ------------------------------------------------------------ with the hub ---

/// The talk with one hub's console on one open port: commands one at a
/// time, and between their answers the lines of the streams.
pub struct Session<'a, 'f> {
    pub hub: Hub<'a>,
    feed: &'f Feed,
    keep: bool,
    /// Tile id: its posmode before this program came. The caller's: what
    /// was found outlasts a hub that went and came.
    was: &'f mut BTreeMap<String, i64>,
    rounds: u64,
    /// Whose `info` is next.
    turn: usize,
    flushed: f64,
    /// The model's serial the pages have.
    told: Option<u64>,
    /// Where the page's jobs wait: listening ends when one does.
    pub desk: Option<&'f Desk>,
}

impl<'a, 'f> Session<'a, 'f> {
    pub fn new(
        mut hub: Hub<'a>,
        feed: &'f Feed,
        keep_posmode: bool,
        was: &'f mut BTreeMap<String, i64>,
    ) -> Session<'a, 'f> {
        let flushed = hub.now();
        Session {
            hub,
            feed,
            keep: keep_posmode,
            was,
            rounds: 0,
            turn: 0,
            flushed,
            told: None,
            desk: None,
        }
    }

    pub fn was(&self) -> &BTreeMap<String, i64> {
        self.was
    }

    /// Has the end been asked for?
    pub fn stop(&mut self) -> Res<bool> {
        self.hub.w.stop()
    }

    /// Does the page want something of the port: a job, or a line for
    /// the console?
    fn called(&self) -> bool {
        self.desk.is_some_and(|desk| desk.waits() || desk.typed_waits())
    }

    /// Tell the pages what has changed, if it is time to.
    fn flush(&mut self, now_too: bool) {
        let t = self.hub.now();
        if !now_too && t - self.flushed < FLUSH {
            return;
        }
        self.flushed = t;
        let moved = self.feed.model().changes();
        if let Some(moved) = moved {
            self.feed.publish(&moved);
        }
    }

    /// The whole state to the pages, if any of it is new.
    fn tell(&mut self) {
        self.flush(true); // first: the log in the state has these events
        let (serial, state) = {
            let model = self.feed.model();
            (model.serial, model.state())
        };
        if self.told != Some(serial) {
            self.told = Some(serial);
            self.feed.publish(&state);
        }
    }

    /// One command; the lines it answers before its `ok`. The streams'
    /// lines that come meanwhile go where they belong.
    pub fn ask(&mut self, command: &str, wait: f64) -> Res<Vec<String>> {
        self.hub.detail(&format!("> {}", command));
        let mut data = command.as_bytes().to_vec();
        data.push(b'\r');
        self.hub.send(&data)?;
        let end = self.hub.now() + wait;
        let mut lines = Vec::new();
        loop {
            let text = self.hub.line(end)?; // NoAnswer when the wait is over
            if STREAMS.iter().any(|start| text.starts_with(start)) {
                self.feed.model().stream(&text);
                self.flush(false);
                continue;
            }
            self.hub.detail(&format!("< {}", text));
            if text == "ok" {
                return Ok(lines);
            }
            if let Some(why) = text.strip_prefix("error: ") {
                return Err(Error::Hub(why.to_string(), lines));
            }
            lines.push(text);
        }
    }

    fn ask3(&mut self, command: &str) -> Res<Vec<String>> {
        self.ask(command, ANSWER_WAIT)
    }

    /// `ask`, of a tile that may have gone since it was last seen.
    fn ask_tile(&mut self, command: &str) -> Res<Option<Vec<String>>> {
        match self.ask3(command) {
            Ok(lines) => Ok(Some(lines)),
            Err(Error::Hub(..)) => Ok(None),
            Err(e) => Err(e),
        }
    }

    pub fn now(&mut self) -> f64 {
        self.hub.now()
    }

    /// Take what the streams say, for so long, or until the end is asked
    /// for or the page wants something of the port.
    pub fn listen(&mut self, seconds: f64) -> Res<()> {
        let end = self.hub.now() + seconds;
        self.listen_until(end)
    }

    pub fn listen_until(&mut self, end: f64) -> Res<()> {
        while !self.stop()? && !self.called() {
            let t = self.hub.now();
            if t >= end {
                break;
            }
            let text = match self.hub.line(end.min(t + FLUSH)) {
                Ok(text) => text,
                Err(Error::NoAnswer) => {
                    self.flush(false);
                    continue;
                }
                Err(e) => return Err(e),
            };
            if STREAMS.iter().any(|start| text.starts_with(start)) {
                self.feed.model().stream(&text);
            }
            self.flush(false);
        }
        Ok(())
    }

    /// The lines that the page typed for the console: each is asked, and
    /// the page gets what the console says to it. Then the hub sends again
    /// what the page's keyboard is made of, whatever was typed, and the
    /// page has what has changed. True: there was a line.
    pub fn typed(&mut self) -> Res<bool> {
        let Some(desk) = self.desk else { return Ok(false) };
        let mut any = false;
        while let Some(typed) = desk.typed() {
            any = true;
            self.hub.say(&format!("the page types `{}`", typed.line));
            let (mut lines, last) = match self.ask(&typed.line, TYPED_WAIT) {
                Ok(lines) => (lines, "ok".to_string()),
                Err(Error::Hub(why, lines)) => (lines, format!("error: {}", why)),
                Err(e) => {
                    let why = reason(&e).unwrap_or_else(|| ENDING.to_string());
                    typed.answer(502, &format!("no answer: {}", why));
                    return Err(e);
                }
            };
            lines.push(last);
            typed.answer(200, &lines.join("\n"));
        }
        if any {
            self.ask3("events on")?;
            self.ask3("depth on")?;
            self.round(true)?;
        }
        Ok(any)
    }

    /// Remember what each tile sends of its keys' travel, and ask the ones
    /// that send less for all of it. Every round: a tile that has started
    /// again has its own `posmode` again, and nothing else says so for
    /// certain.
    fn posmodes(&mut self) -> Res<()> {
        if self.keep {
            return Ok(());
        }
        let lines = match self.ask3("tget all posmode") {
            Ok(lines) => lines,
            Err(Error::Hub(_, lines)) => lines, // no tiles; or the ones that answered
            Err(e) => return Err(e),
        };
        for text in lines {
            let found = (|| {
                let mut s = Scan::new(&text);
                s.must("tile ")?;
                let n = s.digits()?;
                s.must(": posmode = ")?;
                let value = s.digits()?;
                s.end().then_some((n, value))
            })();
            let Some((n, value)) = found else { continue };
            let ident = match n.parse::<i64>() {
                Ok(n) => self.feed.model().ident(n).map(str::to_string),
                Err(_) => None,
            };
            // no answer; or it came after `tiles`: the next round
            let (Some(ident), Ok(before)) = (ident, value.parse::<i64>()) else { continue };
            self.was.entry(ident).or_insert(before);
            if value != "2" {
                self.ask_tile(&format!("tset {} posmode 2", n))?; // or it went away since
            }
        }
        Ok(())
    }

    /// Ask the console what there is and how it does.
    pub fn round(&mut self, everything: bool) -> Res<()> {
        if everything || self.rounds % SETTINGS_EVERY == 0 {
            let settings = self.ask3("get")?;
            let layout = self.ask3("layout")?.join(" ");
            self.feed.model().take_settings(&settings, &layout);
            let power = self.ask3("power")?;
            self.feed.model().take_power(&power);
        }
        let tiles = self.ask3("tiles")?;
        let new = self.feed.model().take_tiles(&tiles);
        let grid = self.ask3("grid")?;
        self.feed.model().take_grid(&grid);
        let numbers = self.feed.model().numbers();
        let asked = if everything || numbers.len() <= INFO_A_ROUND {
            numbers
        } else {
            let mut asked: Vec<i64> =
                (0..INFO_A_ROUND).map(|i| numbers[(self.turn + i) % numbers.len()]).collect();
            self.turn = (self.turn + INFO_A_ROUND) % numbers.len();
            for n in new {
                if !asked.contains(&n) {
                    asked.push(n);
                }
            }
            asked
        };
        for n in asked {
            // None: it went away between `tiles` and now
            if let Some(lines) = self.ask_tile(&format!("info {}", n))? {
                let now = self.hub.now();
                self.feed.model().take_info(n, &lines, now);
            }
        }
        self.posmodes()?;
        let stats = self.ask3("stats")?;
        self.feed.model().take_stats(&stats);
        self.rounds += 1;
        self.tell();
        Ok(())
    }

    pub fn begin(&mut self) -> Res<String> {
        let version = self.hub.wake()?;
        {
            let mut model = self.feed.model();
            model.online(&version);
            model.posmode =
                if self.keep { "as the tiles have it (--keep-posmode)" } else { "2" }.to_string();
        }
        self.round(true)?;
        self.ask3("events on")?;
        self.ask3("depth on")?;
        Ok(version)
    }

    /// Leave the hub as it was found.
    pub fn end(&mut self) -> Res<()> {
        self.ask3("depth off")?;
        self.ask3("events off")?;
        if self.was.is_empty() {
            return Ok(());
        }
        let tiles = self.ask3("tiles")?;
        self.feed.model().take_tiles(&tiles);
        let numbers = self.feed.model().numbers();
        for n in numbers {
            let ident = self.feed.model().ident(n).map(str::to_string);
            let value = ident.and_then(|ident| self.was.get(&ident).copied()).unwrap_or(2);
            if value != 2 {
                self.ask_tile(&format!("tset {} posmode {}", n, value))?;
            }
        }
        Ok(())
    }
}

/// Why the hub is not there, if that is what `e` says: trouble that
/// `watch` waits out. None: the end was asked for, at once.
fn reason(e: &Error) -> Option<String> {
    match e {
        Error::NoAnswer => Some("the hub's console stopped answering".to_string()),
        Error::Hub(text, _) => Some(format!("the hub's console refused a command: {}", text)),
        Error::Failure(text) | Error::Refused(text, _) | Error::Os(text) => Some(text.clone()),
        Error::Stop | Error::Eof => None,
    }
}

pub struct Opt {
    pub port: Option<String>,
    pub http_port: u16,
    pub keep_posmode: bool,
    pub verbose: bool,
}

/// Do what the page asked for. The port is closed, and the hub and the
/// tiles are as they were found.
fn work(w: &mut dyn World, opt: &Opt, feed: &Feed, desk: &Desk, job: Job, name: &str) {
    w.say(&format!("the page asks for `{}`", name));
    feed.model().offline(&format!("`{}` is running", name));
    let state = feed.model().state();
    feed.publish(&state);
    let port = opt.port.clone().filter(|name| !name.is_empty());
    let mut paged = Paged::new(w, desk);
    let code = match job {
        Job::Flash(mut flash) => {
            flash.port = port;
            flash::run(&mut paged, &flash, None, inside::TILE_FACTORY)
        }
        Job::Update(mut update) => {
            update.port = port;
            update::run(&mut paged, &update, &inside::UPDATE)
        }
    };
    desk.done(code);
}

/// Talk with the hub until the world's `stop` says so. When it goes away,
/// look for it until it is back. When the page asks for a job, that has
/// the port until it is done.
pub fn watch(w: &mut dyn World, opt: &Opt, feed: &Feed, desk: &Desk) -> Res<()> {
    let mut said: Option<String> = None;
    let mut lost = false; // there was a hub, and it went
    let mut was = BTreeMap::new();
    let mut left = true; // the hub and its tiles are as they were found
    while !w.stop()? {
        if let Some((job, name)) = desk.take() {
            work(w, opt, feed, desk, job, &name);
            said = None;
            lost = false;
            continue;
        }
        let mut open = false;
        let result = (|| -> Res<()> {
            let name = match &opt.port {
                Some(name) if !name.is_empty() => name.clone(),
                _ => w.find_hub()?,
            };
            w.open(&name)?;
            open = true;
            let hub = Hub::new(&mut *w, opt.verbose);
            let mut session = Session::new(hub, feed, opt.keep_posmode, &mut was);
            session.desk = Some(desk);
            let version = session.begin()?;
            session.hub.say(&version);
            said = None;
            lost = false;
            while !session.stop()? && !desk.waits() {
                let end = session.now() + POLL;
                loop {
                    session.listen_until(end)?;
                    if !session.typed()? {
                        break;
                    }
                }
                if !session.stop()? && !desk.waits() {
                    session.round(false)?;
                }
            }
            session.end()?;
            left = true;
            Ok(())
        })();
        if open {
            w.close();
        }
        if let Err(e) = result {
            let Some(why) = reason(&e) else { return Err(e) };
            if feed.model().connected {
                w.say(&format!("lost the hub: {} (looking for it; Ctrl-C ends)", why));
                lost = true;
                left = false; // it has heard some of what begin() says
            } else if !lost && said.as_ref() != Some(&why) {
                w.say(&format!("no hub yet: {} (looking for it; Ctrl-C ends)", why));
            }
            feed.model().offline(&why);
            said = Some(why);
            let state = feed.model().state();
            feed.publish(&state);
        }
        let end = w.now() + BACK_POLL;
        while !w.stop()? && !desk.waits() {
            // a line for the console does not wait for a hub that is not there
            if let Some(why) = &said {
                desk.untyped(409, &format!("there is no hub: {}", why));
            }
            if w.now() >= end {
                break;
            }
            w.sleep(0.1)?;
        }
    }
    if !left {
        let changed: Vec<&str> =
            was.iter().filter(|(_, &value)| value != 2).map(|(ident, _)| ident.as_str()).collect();
        let mut text = "the hub was not there at the end, so it was not left as it was found: \
                        `depth off` and `events off` are yours to type"
            .to_string();
        if !changed.is_empty() {
            text += &format!(
                ", and tiles {} have `posmode 2` until their power goes or `tset` says otherwise",
                changed.join(", ")
            );
        }
        w.say(&text);
    }
    feed.model().offline("the monitor has ended");
    let state = feed.model().state();
    feed.publish(&state);
    Ok(())
}

// -------------------------------------------------------------------- main ---

pub fn parse(argv: &[String]) -> Result<Opt, ArgError> {
    let mut opt = Opt { port: None, http_port: HTTP_PORT, keep_posmode: false, verbose: false };
    let mut args = Args::new(argv);
    while let Some(arg) = args.next()? {
        match arg {
            Arg::Positional(word) => return Err(unknown(&word)),
            Arg::Option(name) => match name.as_str() {
                "--port" => opt.port = Some(args.value("--port")?),
                "--http-port" => {
                    let n = args.int("--http-port")?;
                    opt.http_port = u16::try_from(n).map_err(|_| {
                        ArgError::Bad(format!("argument --http-port: there is no port {}", n))
                    })?;
                }
                "--keep-posmode" => opt.keep_posmode = true,
                "-v" | "--verbose" => opt.verbose = true,
                _ => return Err(unknown(&name)),
            },
        }
    }
    Ok(opt)
}

/// A name for this run of the program: a page that finds another one
/// knows that it has to begin again.
pub fn run_name() -> String {
    let ms = SystemTime::now().duration_since(UNIX_EPOCH).map_or(0, |d| d.as_millis());
    format!("{:x}", ms)
}

pub fn run(w: &mut dyn World, opt: &Opt) -> i32 {
    let feed = Arc::new(Feed::new(Model::new(run_name())));
    let desk = Arc::new(Desk::new());
    let server = match http::serve(feed.clone(), desk.clone(), opt.http_port) {
        Ok(server) => server,
        Err(e) => return flash::ending(w, Err(e)),
    };
    w.say(&format!("the page: http://127.0.0.1:{}/   (Ctrl-C ends)", server.port));
    let result = watch(w, opt, &feed, &desk);
    if let Some(name) = desk.end() {
        w.say(&format!("`{}` was not begun: {}", name, ENDING));
    }
    feed.close();
    server.close();
    match result {
        Ok(()) => {
            w.say("stopped");
            0
        }
        Err(Error::Stop) => {
            w.say(
                "stopped at once: `depth`, `events` and the tiles' `posmode` are as they \
                 were left",
            );
            130
        }
        Err(e) => flash::ending(w, Err(e)),
    }
}
