//! The tests' world: the port, the clock and the person are at the other
//! end of this program's standard input and output, where the Python tests
//! (tests/test_pianotool.py) answer with their imitation hub and their
//! clock. So the scenarios written for the Python scripts run this program
//! instead, and it has to say and do the same, to the letter.
//!
//! One request a line, one answer a line; bytes and texts in hex. Every
//! answer ends with the world's time, so the clock needs no question of
//! its own.
//!
//!   open NAME, w BYTES, r SECONDS, d 0|1, c (close), find, now,
//!   sleep SECONDS, out TEXT, prompt TEXT, help TEXT, stop, exit CODE,
//!   sysexit CODE
//!
//!   ok T, data BYTES T, fail TEXT, oserr TEXT, int (Ctrl-C), eof
//!
//! `stop` is answered `ok` for no and `data 01` for yes.
//!
//! The computer's USB devices are there too, for the hub's first program
//! (dfu.rs, with tests/test_dfu.py and its imitation of the chip's ROM):
//!
//!   usb list, usb open BUS ADDRESS, usb close, usb claim INTERFACE,
//!   usb alt INTERFACE SETTING, usb out KIND REQUEST VALUE INDEX BYTES,
//!   usb in KIND REQUEST VALUE INDEX LENGTH
//!
//! The list is a text, a device a line: BUS ADDRESS VENDOR PRODUCT PLACE
//! DESCRIPTORS, the IDs and the descriptors in hex. No bytes are `-`. A
//! transfer that comes to nothing is a `fail` with one of the words
//! `stall`, `gone`, `slow`, or with what else was wrong.
//!
//! Some things of the real world's are tried from here too, because they
//! want a directory to look in that only a test would name: `--served find
//! DIR`, `--served usbfind DIR`; and `--served usbnumbers` for what the
//! real USB calls are made with (see `main`).
//!
//! `--served model` goes the other way: the test calls, and this answers.
//! It is the monitor's model (model.rs) with nothing around it, for the
//! test to give the lines that it gives tools/monitor.py's (see `model`).
//! And `--served voice` is that model with the voice that listens to it
//! (voice.rs), beside tools/play.py's (see `voice`). `--served scale` is
//! the reader of scale files (scale.rs) beside the synth's (see `scale`).

use std::cell::Cell;
use std::collections::BTreeMap;
use std::io::{BufRead, Write};
use std::rc::Rc;
use std::sync::Arc;
use std::time::Duration;

use crate::args::ArgError;
use crate::desk::{Desk, Typed};
use crate::dfu;
use crate::flash;
use crate::http;
use crate::hub::Hub;
use crate::inside;
use crate::json::{Json, Obj};
use crate::library::Library;
use crate::model::Model;
use crate::monitor::{self, Feed, Listener, Session};
use crate::scale;
use crate::update;
use crate::voice::{self, Tuning, Voice};
use crate::world::{Error, Res, Setup, UsbDevice, UsbFail, World};

pub struct Served {
    /// The world's time, as the last answer had it.
    time: Rc<Cell<f64>>,
}

fn hex(data: &[u8]) -> String {
    data.iter().map(|b| format!("{:02x}", b)).collect()
}

fn unhex(text: &str) -> Vec<u8> {
    (0..text.len() / 2)
        .filter_map(|i| u8::from_str_radix(text.get(2 * i..2 * i + 2)?, 16).ok())
        .collect()
}

fn words(data: &[u8]) -> String {
    String::from_utf8_lossy(data).into_owned()
}

/// The tests have gone, or speak another language: nothing to go on with.
fn lost(why: &str) -> ! {
    eprintln!("pianotool --served: {}", why);
    std::process::exit(3)
}

impl Served {
    pub fn new() -> Served {
        let mut w = Served { time: Rc::new(Cell::new(0.0)) };
        w.call("now").ok();
        w
    }

    /// The same world once more, for something that keeps a world to
    /// itself (a `Hub` does) beside what goes on using this one.
    fn twin(&self) -> Served {
        Served { time: self.time.clone() }
    }

    fn send(&mut self, request: &str) {
        let mut out = std::io::stdout().lock();
        if writeln!(out, "{}", request).and_then(|_| out.flush()).is_err() {
            lost("nobody reads the requests");
        }
    }

    /// One request; the bytes of the answer, if it has any.
    fn call(&mut self, request: &str) -> Res<Vec<u8>> {
        self.send(request);
        let mut line = String::new();
        match std::io::stdin().lock().read_line(&mut line) {
            Ok(n) if n > 0 => {}
            _ => lost("no answer to a request"),
        }
        let parts: Vec<&str> = line.trim_end_matches('\n').split(' ').collect();
        let time = |text: &str| -> f64 {
            text.parse().unwrap_or_else(|_| lost(&format!("a time that is none: {:?}", text)))
        };
        match parts.as_slice() {
            ["ok", t] => {
                self.time.set(time(t));
                Ok(Vec::new())
            }
            ["data", data, t] => {
                self.time.set(time(t));
                Ok(unhex(data))
            }
            ["fail", text, t] => {
                self.time.set(time(t));
                Err(Error::Failure(words(&unhex(text))))
            }
            ["oserr", text, t] => {
                self.time.set(time(t));
                Err(Error::Os(words(&unhex(text))))
            }
            ["int", t] => {
                self.time.set(time(t));
                Err(Error::Stop)
            }
            ["eof", t] => {
                self.time.set(time(t));
                Err(Error::Eof)
            }
            _ => lost(&format!("an answer that is none: {:?}", line)),
        }
    }

    fn end(&mut self, word: &str, code: i32) -> i32 {
        self.send(&format!("{} {}", word, code));
        0
    }

    /// A control transfer; the bytes that came, if it is one that brings any.
    fn transfer(&mut self, way: &str, setup: Setup, last: &str) -> Result<Vec<u8>, UsbFail> {
        let request = format!(
            "usb {} {} {} {} {} {}",
            way, setup.kind, setup.request, setup.value, setup.index, last
        );
        self.call(&request).map_err(|e| match e.failure() {
            Some("stall") => UsbFail::Stall,
            Some("gone") => UsbFail::Gone,
            Some("slow") => UsbFail::Slow,
            Some(text) => UsbFail::Other(text.to_string()),
            None => UsbFail::Other("the tests' world ended it".to_string()),
        })
    }
}

/// The devices as `usb list` and `--served usbfind` write them.
fn usb_lines(devices: &[UsbDevice]) -> String {
    let line = |d: &UsbDevice| {
        format!(
            "{} {} {:04x} {:04x} {} {}\n",
            d.bus,
            d.address,
            d.vendor,
            d.product,
            d.place,
            hex(&d.descriptors)
        )
    };
    devices.iter().map(line).collect()
}

fn usb_device(line: &str) -> UsbDevice {
    let none = || -> ! { lost(&format!("a USB device that is none: {:?}", line)) };
    let fields: Vec<&str> = line.split(' ').collect();
    let &[bus, address, vendor, product, place, descriptors] = fields.as_slice() else { none() };
    let number =
        |text: &str, radix: u32| u32::from_str_radix(text, radix).unwrap_or_else(|_| none());
    UsbDevice {
        bus: number(bus, 10),
        address: number(address, 10),
        vendor: number(vendor, 16) as u16,
        product: number(product, 16) as u16,
        place: place.to_string(),
        descriptors: unhex(descriptors),
    }
}

impl World for Served {
    fn find_hub(&mut self) -> Res<String> {
        Ok(words(&self.call("find")?))
    }

    fn open(&mut self, name: &str) -> Res<()> {
        self.call(&format!("open {}", hex(name.as_bytes()))).map(|_| ())
    }

    fn close(&mut self) {
        self.call("c").ok();
    }

    fn write(&mut self, data: &[u8]) -> Res<()> {
        self.call(&format!("w {}", hex(data))).map(|_| ())
    }

    fn read(&mut self, wait: f64) -> Res<Vec<u8>> {
        self.call(&format!("r {:?}", wait))
    }

    fn set_dtr(&mut self, on: bool) -> Res<()> {
        self.call(if on { "d 1" } else { "d 0" }).map(|_| ())
    }

    fn now(&mut self) -> f64 {
        self.time.get()
    }

    fn sleep(&mut self, seconds: f64) -> Res<()> {
        self.call(&format!("sleep {:?}", seconds)).map(|_| ())
    }

    fn say(&mut self, text: &str) {
        self.call(&format!("out {}", hex(text.as_bytes()))).ok();
    }

    fn progress(&mut self, _text: &str) {
        // the tests' stream is no terminal, and the scripts show none there
    }

    fn prompt(&mut self, text: &str) -> Res<String> {
        Ok(words(&self.call(&format!("prompt {}", hex(text.as_bytes())))?))
    }

    fn stop(&mut self) -> Res<bool> {
        Ok(!self.call("stop")?.is_empty())
    }

    fn usb_list(&mut self) -> Res<Vec<UsbDevice>> {
        Ok(words(&self.call("usb list")?).lines().map(usb_device).collect())
    }

    fn usb_open(&mut self, device: &UsbDevice) -> Res<()> {
        self.call(&format!("usb open {} {}", device.bus, device.address)).map(|_| ())
    }

    fn usb_close(&mut self) {
        self.call("usb close").ok();
    }

    fn usb_claim(&mut self, interface: u8) -> Res<()> {
        self.call(&format!("usb claim {}", interface)).map(|_| ())
    }

    fn usb_alt(&mut self, interface: u8, alt: u8) -> Res<()> {
        self.call(&format!("usb alt {} {}", interface, alt)).map(|_| ())
    }

    fn usb_out(&mut self, setup: Setup, data: &[u8]) -> Result<(), UsbFail> {
        let bytes = if data.is_empty() { "-".to_string() } else { hex(data) };
        self.transfer("out", setup, &bytes).map(|_| ())
    }

    fn usb_in(&mut self, setup: Setup, length: usize) -> Result<Vec<u8>, UsbFail> {
        self.transfer("in", setup, &length.to_string())
    }
}

/// `pianotool --served model`: a call a line on the standard input, the
/// name of one of the model's methods and what it is given, texts in hex
/// (`-` for an empty one). The answer is a line: what the method gave, a
/// tab, and the model's whole state after it, both as the page would get
/// them.
///
///   new RUN, stream TEXT, changes, offline WHY, online VERSION,
///   settings LAYOUT LINE..., tiles LINE..., grid LINE..., stats LINE...,
///   power LINE..., info TILE TIME LINE..., numbers, ident TILE, state,
///   spread (the state as `/state` has it, one item a line), posmode TEXT
fn model() -> i32 {
    let mut m = Model::new(String::new());
    let mut out = std::io::stdout().lock();
    for line in std::io::stdin().lock().lines() {
        let Ok(line) = line else { break };
        let Some(gave) = model_call(&mut m, &line) else {
            lost(&format!("a call that is none: {:?}", line))
        };
        let answer = format!("{}\t{}", gave.packed(), m.state().packed());
        if writeln!(out, "{}", answer).and_then(|_| out.flush()).is_err() {
            break;
        }
    }
    0
}

/// The voice's options as the tests give them: tools/play.py's, with what
/// is a text in hex, and `--patches` for the patches' names, one a line.
/// `--scale` is a scale file's name and then the file itself, both in hex.
fn voice_opt(args: &[String]) -> (Vec<String>, voice::Opt) {
    let mut opt = voice::Opt::default();
    let mut patches = inside::patches();
    let (mut equal, mut period) = (None, None);
    let mut args = args.iter();
    while let Some(arg) = args.next() {
        let mut word = || args.next().cloned().unwrap_or_else(|| lost(&format!("{} what?", arg)));
        fn number<T: std::str::FromStr>(text: String) -> T {
            text.parse().unwrap_or_else(|_| lost(&format!("a number that is none: {:?}", text)))
        }
        let checked = |e: Error| -> ! { lost(e.failure().unwrap_or("?")) };
        match arg.as_str() {
            "--patches" => patches = words(&unhex(&word())).split('\n').map(str::to_string).collect(),
            "--patch" => opt.patch = Some(words(&unhex(&word()))),
            "--match" => opt.match_ = voice::a_match(number(word())).unwrap_or_else(|e| checked(e)),
            "--volume" => opt.volume = Some(number(word())),
            "--equal" => equal = Some(number::<i64>(word())),
            "--period" => period = Some(number::<f64>(word())),
            "--scale" => {
                let (name, bytes) = (words(&unhex(&word())), unhex(&word()));
                opt.own.tuning = Some(Tuning::scale(&name, &bytes).unwrap_or_else(|e| checked(e)));
            }
            "--layout" => {
                let name = word();
                opt.own.layout = Some(voice::a_layout(&name).unwrap_or_else(|e| checked(e)).to_string());
            }
            "--steps" => {
                let (a, b) = (number(word()), number(word()));
                opt.own.steps = Some(voice::a_steps(a, b).unwrap_or_else(|e| checked(e)));
            }
            "--base" => opt.own.base = Some(voice::a_base(number(word())).unwrap_or_else(|e| checked(e))),
            "--press-from" => {
                opt.press_from = Some(voice::a_depth(number(word())).unwrap_or_else(|e| checked(e)))
            }
            "--no-pressure" => opt.pressing = false,
            "--keep-posmode" => opt.can_press = false,
            other => lost(&format!("no option of the voice's: {:?}", other)),
        }
    }
    if let Some(n) = equal {
        match Tuning::equal(n, period.unwrap_or(1200.0)) {
            Ok(tuning) => opt.own.tuning = Some(tuning),
            Err(e) => lost(e.failure().unwrap_or("?")),
        }
    }
    (patches, opt)
}

/// `--served voice OPTIONS`: the model, and the voice that hears of every
/// change of it as tools/play.py's does. The options are that script's
/// (a text in hex), and `--patches` names the patches, one a line.
///
/// The first line out is what the voice told and said as it began. Then a
/// call a line: the model's `stream`, `offline`, `settings`, `tiles` and
/// `info` as above, each with what the voice is then given, and the
/// voice's own
///
///   typed TEXT, scale NAME FILE, his TILE HI TILE HI ..., wants_hi
///
/// `scale` is a scale file that is chosen, as the page sends one: its name
/// and the file itself, both in hex.
///
/// The answer is `{"gave": ..., "told": [...], "said": [...]}`: what the
/// call gave (why a typed line or a scale was refused, or whether it wants
/// the `hi`s), the lines for the instrument, and the words for the person.
fn voice(args: &[String]) -> i32 {
    let (patches, opt) = voice_opt(args);

    let mut out = std::io::stdout().lock();
    let mut answer = |gave: Json, voice: Option<&mut Voice>| {
        let (told, said) = voice.map(Voice::take).unwrap_or_default();
        let all = Obj::new().with("gave", gave).with("told", Json::texts(&told)).with("said", Json::texts(&said));
        writeln!(out, "{}", Json::Map(all).packed()).and_then(|_| out.flush()).is_ok()
    };
    let mut v = match Voice::new(patches, opt) {
        Ok(v) => v,
        Err(e) => {
            answer(Json::text(e.failure().unwrap_or("?")), None);
            return 0;
        }
    };
    answer(Json::Null, Some(&mut v));
    let mut m = Model::new(String::new());
    for line in std::io::stdin().lock().lines() {
        let Ok(line) = line else { break };
        let (call, rest) = line.split_once(' ').unwrap_or((&line, ""));
        let gave = match call {
            "typed" => match v.typed(&words(&unhex(rest))) {
                Ok(()) => Json::Null,
                Err(e) => Json::text(e.failure().unwrap_or("?")),
            },
            "scale" => {
                let (name, bytes) = rest.split_once(' ').unwrap_or((rest, ""));
                match Tuning::scale(&words(&unhex(name)), &unhex(bytes)) {
                    Ok(tuning) => {
                        v.tuned(tuning);
                        Json::Null
                    }
                    Err(e) => Json::text(e.failure().unwrap_or("?")),
                }
            }
            "his" => {
                let n: Vec<i64> = rest.split(' ').filter_map(|word| word.parse().ok()).collect();
                v.his(n.chunks_exact(2).map(|pair| (pair[0], pair[1])).collect());
                Json::Null
            }
            "wants_hi" => Json::Bool(v.wants_hi()),
            "state" => {
                let lines = v.state();
                v.told.extend(lines);
                Json::Null
            }
            "stream" | "offline" | "tiles" | "info" | "settings" => {
                if model_call(&mut m, &line).is_none() {
                    lost(&format!("a call that is none: {:?}", line))
                }
                if call == "settings" {
                    v.settings(&m.settings, &m.layout);
                } else {
                    v.keys(&m);
                }
                Json::Null
            }
            _ => lost(&format!("a call that is none: {:?}", line)),
        };
        if !answer(gave, Some(&mut v)) {
            break;
        }
    }
    0
}

/// What came with one of the model's calls: words with a space between,
/// each a text in hex (`-` for none at all) or a number.
struct Given<'a> {
    line: &'a str,
    parts: Vec<&'a str>,
}

impl<'a> Given<'a> {
    fn new(line: &'a str) -> Given<'a> {
        Given { line, parts: line.split(' ').collect() }
    }

    fn text(&self, i: usize) -> String {
        match self.parts.get(i) {
            Some(&"-") => String::new(),
            Some(word) => words(&unhex(word)),
            None => lost(&format!("a call that lacks something: {:?}", self.line)),
        }
    }

    fn lines(&self, from: usize) -> Vec<String> {
        (from..self.parts.len()).map(|i| self.text(i)).collect()
    }

    fn number(&self, i: usize) -> i64 {
        match self.parts.get(i).and_then(|word| word.parse().ok()) {
            Some(n) => n,
            None => lost(&format!("a call that lacks a number: {:?}", self.line)),
        }
    }

    fn time(&self, i: usize) -> f64 {
        match self.parts.get(i).and_then(|word| word.parse().ok()) {
            Some(now) => now,
            None => lost(&format!("a call that lacks a time: {:?}", self.line)),
        }
    }
}

fn numbers(list: Vec<i64>) -> Json {
    Json::List(list.into_iter().map(Json::Int).collect())
}

/// One of the model's calls, as `--served model` has them; what it gave.
/// None: there is no call of that name.
fn model_call(m: &mut Model, line: &str) -> Option<Json> {
    let given = Given::new(line);
    let gave = match given.parts[0] {
        "new" => {
            *m = Model::new(given.text(1));
            Json::Null
        }
        "stream" => {
            m.stream(&given.text(1));
            Json::Null
        }
        "changes" => m.changes().unwrap_or(Json::Null),
        "offline" => {
            m.offline(&given.text(1));
            Json::Null
        }
        "online" => {
            m.online(&given.text(1));
            Json::Null
        }
        "settings" => {
            m.take_settings(&given.lines(2), &given.text(1));
            Json::Null
        }
        "tiles" => numbers(m.take_tiles(&given.lines(1))),
        "grid" => {
            m.take_grid(&given.lines(1));
            Json::Null
        }
        "stats" => {
            m.take_stats(&given.lines(1));
            Json::Null
        }
        "power" => {
            m.take_power(&given.lines(1));
            Json::Null
        }
        "info" => Json::Bool(m.take_info(given.number(1), &given.lines(3), given.time(2))),
        "numbers" => numbers(m.numbers()),
        "ident" => m.ident(given.number(1)).map_or(Json::Null, Json::text),
        "state" => m.state(),
        "spread" => Json::Str(m.state().spread()),
        "posmode" => {
            m.posmode = given.text(1);
            Json::Null
        }
        _ => return None,
    };
    Some(gave)
}

/// The ones of those calls that a feed has as well: its voice hears of
/// what they change. None: this is not one of them.
fn feed_call(feed: &Feed, line: &str) -> Option<Json> {
    let given = Given::new(line);
    let gave = match given.parts[0] {
        "stream" => {
            feed.stream(&given.text(1));
            Json::Null
        }
        "offline" => {
            feed.offline(&given.text(1));
            Json::Null
        }
        "settings" => {
            feed.take_settings(&given.lines(2), &given.text(1));
            Json::Null
        }
        "tiles" => numbers(feed.take_tiles(&given.lines(1))),
        "info" => Json::Bool(feed.take_info(given.number(1), &given.lines(3), given.time(2))),
        _ => return None,
    };
    Some(gave)
}

/// What `--served parts` has: one feed with its model, and what the test
/// has made around it.
struct Parts {
    feed: Arc<Feed>,
    /// Where the server puts what the page asks for.
    desk: Arc<Desk>,
    /// The scales a server that is begun now has to choose from.
    library: Arc<Library>,
    /// By the numbers the test knows them by.
    listeners: Vec<Arc<Listener>>,
    servers: Vec<Option<http::Server>>,
    session: Option<Session<'static, 'static>>,
    /// The line for the console that was taken last.
    typed: Option<Arc<Typed>>,
}

impl Parts {
    fn listener(&self, word: Option<&str>) -> &Arc<Listener> {
        match word.and_then(|word| word.parse::<usize>().ok()).and_then(|i| self.listeners.get(i)) {
            Some(one) => one,
            None => lost(&format!("no such listener: {:?}", word)),
        }
    }

    fn session(&mut self) -> &mut Session<'static, 'static> {
        self.session.as_mut().unwrap_or_else(|| lost("there is no session yet"))
    }

    /// One call; what it gave, as JSON.
    fn call(&mut self, w: &Served, line: &str) -> Res<String> {
        let words: Vec<&str> = line.split(' ').collect();
        let word = |i: usize| words.get(i).copied();
        let text = |i: usize| self::words(&unhex(word(i).unwrap_or("")));
        let none = || Ok("null".to_string());
        match words[0] {
            "join" => {
                self.listeners.push(self.feed.join());
                Ok((self.listeners.len() - 1).to_string())
            }
            "leave" => {
                self.feed.leave(self.listener(word(1)));
                none()
            }
            "publish" => {
                self.feed.publish_text(&text(1));
                none()
            }
            "close" => {
                self.feed.close();
                none()
            }
            // null: nothing waits. {"got": null}: the end waits.
            "get" => match self.listener(word(1)).get(Duration::ZERO) {
                None => none(),
                Some(None) => Ok("{\"got\":null}".to_string()),
                Some(Some(message)) => Ok(format!("{{\"got\":{}}}", message)),
            },
            "waiting" => Ok(self.listener(word(1)).waiting().to_string()),
            "dead" => Ok(self.listener(word(1)).dead().to_string()),
            // every page there is, the server's too: how many, and the most
            // that waits for one of them
            "pages" => {
                let live = self.feed.listeners();
                let most = live.iter().map(|one| one.waiting()).max().unwrap_or(0);
                Ok(Json::List(vec![Json::Int(live.len() as i64), Json::Int(most as i64)]).packed())
            }
            "listeners" => {
                let live = self.feed.listeners();
                let numbers = (0..self.listeners.len())
                    .filter(|&i| live.iter().any(|one| Arc::ptr_eq(one, &self.listeners[i])))
                    .map(|i| Json::Int(i as i64))
                    .collect();
                Ok(Json::List(numbers).packed())
            }
            "serve" => {
                let Some(port) = word(1).and_then(|word| word.parse().ok()) else {
                    lost(&format!("a port that is none: {:?}", line))
                };
                let server =
                    http::serve(self.feed.clone(), self.desk.clone(), self.library.clone(), port)?;
                let gave = Obj::new()
                    .with("id", Json::Int(self.servers.len() as i64))
                    .with("port", Json::Int(server.port as i64));
                self.servers.push(Some(server));
                Ok(Json::Map(gave).packed())
            }
            "scales" => {
                self.library = Arc::new(match word(1) {
                    Some(_) => Library::of_directory(&text(1))?,
                    None => Library::inside(),
                });
                Ok(Json::Int(self.library.count() as i64).packed())
            }
            "pack" => {
                // kept for as long as this runs, as the pack inside is
                let pack: &'static [u8] = unhex(word(1).unwrap_or("")).leak();
                self.library = Arc::new(Library::of_pack(pack));
                Ok(Json::Int(self.library.count() as i64).packed())
            }
            "unserve" => {
                let server = word(1)
                    .and_then(|word| word.parse::<usize>().ok())
                    .and_then(|i| self.servers.get_mut(i))
                    .and_then(Option::take);
                match server {
                    Some(server) => server.close(),
                    None => lost(&format!("no such server: {:?}", line)),
                }
                none()
            }
            "session" => {
                // The test's port is open, and stays the test's. A session
                // keeps its world and what the tiles had for as long as it
                // lives, and this one lives as long as the program.
                let world: &'static mut Served = Box::leak(Box::new(w.twin()));
                let was = Box::leak(Box::new(BTreeMap::new()));
                let feed: &'static Feed = Box::leak(Box::new(self.feed.clone()));
                let keep = word(1) == Some("1");
                let mut session = Session::new(Hub::new(world, false), feed, keep, was);
                session.sound = word(2) == Some("1");
                self.session = Some(session);
                none()
            }
            // the voice, and the pages that make sound
            "voice" => {
                let args: Vec<String> = text(1).split('\n').map(str::to_string).collect();
                let (patches, opt) = voice_opt(if args == [""] { &[] } else { &args });
                match Voice::new(patches, opt) {
                    Ok(voice) => self.feed.set_voice(voice),
                    Err(e) => lost(e.failure().unwrap_or("?")),
                }
                none()
            }
            "join_sound" => {
                self.listeners.push(self.feed.join_sound());
                Ok((self.listeners.len() - 1).to_string())
            }
            "leave_sound" => {
                self.feed.leave_sound(self.listener(word(1)));
                none()
            }
            "sound_pages" => {
                let live = self.feed.sound_listeners();
                let most = live.iter().map(|one| one.waiting()).max().unwrap_or(0);
                Ok(Json::List(vec![Json::Int(live.len() as i64), Json::Int(most as i64)]).packed())
            }
            "voiced" => {
                let gave = match self.feed.typed(&text(1)) {
                    Ok(said) => Obj::new().with("said", Json::texts(&said)),
                    Err(why) => Obj::new().with("refused", Json::text(&why)),
                };
                Ok(Json::Map(gave).packed())
            }
            // a scale file that a page chose: its name, and what is in it
            "scaled" => {
                let gave = match self.feed.scale(&text(1), &unhex(word(2).unwrap_or(""))) {
                    Ok(said) => Obj::new().with("said", Json::texts(&said)),
                    Err(why) => Obj::new().with("refused", Json::text(&why)),
                };
                Ok(Json::Map(gave).packed())
            }
            // what the voice knows: each tile's `hi`, and how many keys it has down
            "his" => {
                let (hi, held) = self.feed.voice_knows();
                let mut gave = Obj::new();
                for (tile, value) in hi {
                    gave.set(&tile.to_string(), Json::Int(value));
                }
                let both = Obj::new().with("hi", Json::Map(gave)).with("held", Json::Int(held as i64));
                Ok(Json::Map(both).packed())
            }
            "begin" => Ok(Json::text(&self.session().begin()?).packed()),
            "listen" => {
                let Some(seconds) = word(1).and_then(|word| word.parse().ok()) else {
                    lost(&format!("seconds that are none: {:?}", line))
                };
                self.session().listen(seconds)?;
                none()
            }
            "round" => {
                self.session().round(false)?;
                none()
            }
            "end" => {
                self.session().end()?;
                none()
            }
            "ask" => {
                let command = text(1);
                Ok(Json::texts(&self.session().ask(&command, 3.0)?).packed())
            }
            // the desk, as the thread with the hub has it
            "take" => match self.desk.take() {
                Some((_, name)) => Ok(Json::text(&name).packed()),
                None => none(),
            },
            "say" => {
                self.desk.say(&text(1));
                none()
            }
            "progress" => {
                self.desk.progress(&text(1));
                none()
            }
            "question" => {
                self.desk.ask(&text(1));
                none()
            }
            "answered" => match self.desk.answered() {
                Some(answer) => Ok(Json::text(&answer).packed()),
                None => none(),
            },
            "stopped" => Ok(self.desk.stop_asked().to_string()),
            "done" => {
                let Some(code) = word(1).and_then(|word| word.parse().ok()) else {
                    lost(&format!("a code that is none: {:?}", line))
                };
                self.desk.done(code);
                none()
            }
            // a line for the console: the next that waits, and its answer
            "typed" => match self.desk.typed() {
                Some(typed) => {
                    let line = Json::text(&typed.line).packed();
                    self.typed = Some(typed);
                    Ok(line)
                }
                None => none(),
            },
            "reply" | "untyped" => {
                let Some(code) = word(1).and_then(|word| word.parse().ok()) else {
                    lost(&format!("a status that is none: {:?}", line))
                };
                match (words[0], &self.typed) {
                    ("untyped", _) => self.desk.untyped(code, &text(2)),
                    (_, Some(typed)) => typed.answer(code, &text(2)),
                    (_, None) => lost("no line was taken"),
                }
                none()
            }
            "ended" => match self.desk.end() {
                Some(name) => Ok(Json::text(&name).packed()),
                None => none(),
            },
            "patience" => {
                let Some(ms) = word(1).and_then(|word| word.parse().ok()) else {
                    lost(&format!("milliseconds that are none: {:?}", line))
                };
                self.desk.patience.store(ms, std::sync::atomic::Ordering::SeqCst);
                none()
            }
            "was" => {
                let mut gave = Obj::new();
                for (ident, value) in self.session().was() {
                    gave.set(ident, Json::Int(*value));
                }
                Ok(Json::Map(gave).packed())
            }
            _ => {
                // what the voice hears of is the feed's to do, the rest the model's
                if let Some(gave) = feed_call(&self.feed, line) {
                    return Ok(gave.packed());
                }
                let Some(gave) = model_call(&mut self.feed.model(), line) else {
                    lost(&format!("a call that is none: {:?}", line))
                };
                Ok(gave.packed())
            }
        }
    }
}

/// `pianotool --served parts`: the monitor's pieces, for the tests that
/// tools/monitor.py's pieces have (its Feed, its Session, its server). The
/// test calls and this answers, as with `--served model`; but a session
/// needs the test's port and clock for what it is asked, so the calls come
/// as answers to a request of this program's, `next`, and what a call
/// gave goes out as `done JSON`, or as `raise` and what stopped it:
/// `failure TEXT`, `noanswer`, `hub TEXT LINES` (the lines as JSON),
/// `stop`, `eof`, `os TEXT`. Neither has an answer.
///
/// The calls are the model's (see `model`: they go to the feed's model,
/// and the ones that the feed has as well go through the feed, so that the
/// voice hears of them), and
///
///   join (gives the listener's number), leave N, publish JSON, close,
///   get N, waiting N, dead N, listeners,
///   serve PORT (gives its number and its port), unserve N,
///   scales DIRECTORY (the scales a server has that is begun after this:
///   the directory's, or with none named the ones inside; gives how many),
///   pack HEX (likewise, the scales of a pack that is given here),
///   session KEEP SOUND, begin, listen SECONDS, round, end, ask COMMAND, was,
///   voice OPTIONS (another voice: the options of `--served voice`, one a
///   line), join_sound, leave_sound N, sound_pages, voiced TEXT (a line
///   typed for the voice: what it said, or why not), his (the `hi`s the
///   voice has, and how many keys it has down),
///   take (the job that waits: its name), say TEXT, progress TEXT,
///   question TEXT, answered, stopped (asked to, since last), done CODE (the desk, as the thread
///   with the hub has it: what the page asked for comes through the server),
///   typed (the next line for the console: it counts as sent), reply
///   STATUS TEXT (the answer to that one), untyped STATUS TEXT (to all
///   that wait), patience MS (how long a line waits to be sent), ended
///   (the thread with the hub is no more: the job that waited, or null)
fn parts() -> i32 {
    let mut w = Served::new();
    let mut parts = Parts {
        feed: Arc::new(Feed::new(Model::new(monitor::run_name()), monitor::voice(true))),
        desk: Arc::new(Desk::new()),
        library: Arc::new(Library::none()),
        listeners: Vec::new(),
        servers: Vec::new(),
        session: None,
        typed: None,
    };
    loop {
        let Ok(line) = w.call("next") else { lost("a call that is none") };
        let said = match parts.call(&w, &words(&line)) {
            Ok(gave) => format!("done {}", hex(gave.as_bytes())),
            Err(Error::Failure(text)) | Err(Error::Refused(text, _)) => {
                format!("raise failure {}", hex(text.as_bytes()))
            }
            Err(Error::NoAnswer) => "raise noanswer".to_string(),
            Err(Error::Hub(text, lines)) => format!(
                "raise hub {} {}",
                hex(text.as_bytes()),
                hex(Json::texts(&lines).packed().as_bytes())
            ),
            Err(Error::Stop) => "raise stop".to_string(),
            Err(Error::Eof) => "raise eof".to_string(),
            Err(Error::Os(text)) => format!("raise os {}", hex(text.as_bytes())),
        };
        w.send(&said);
    }
}

/// `pianotool --served scale`: a scale file a line on the standard input,
/// its name and its bytes in hex (`-` for none). The answer is a line: what
/// the file says the scale is and its notes, each as `synthsim -t` prints
/// it, or why it is refused.
fn scale() -> i32 {
    let mut out = std::io::stdout().lock();
    for line in std::io::stdin().lock().lines() {
        let Ok(line) = line else { break };
        let Some((name, bytes)) = line.split_once(' ') else {
            lost(&format!("a name and a file's bytes, not {:?}", line))
        };
        let answer = match scale::read(&words(&unhex(name)), &unhex(bytes)) {
            Ok(scl) => {
                let cents: Vec<String> = scl.cents.iter().map(|c| format!("{:.3}", c)).collect();
                Obj::new().with("what", Json::text(&scl.what)).with("cents", Json::texts(&cents))
            }
            Err(why) => Obj::new().with("refused", Json::text(&why)),
        };
        if writeln!(out, "{}", Json::Map(answer).packed()).and_then(|_| out.flush()).is_err() {
            break;
        }
    }
    0
}

/// `pianotool --served TOOL ARGS...`
///
/// `update` takes `--confirm-by SECONDS` in front of its own arguments: a
/// test shortens that wait in the script, and so has to here.
pub fn main(args: &[String]) -> i32 {
    let Some((tool, mut rest)) = args.split_first() else { lost("which tool?") };
    if tool == "find" {
        // No tool, and nothing served: the search for the hub's port, in a
        // directory that a test has made up to be /sys/class/tty.
        let Some(sys_tty) = rest.first() else { lost("find where?") };
        match crate::posix::find_hub(sys_tty) {
            Ok(name) => println!("data {}", hex(name.as_bytes())),
            Err(e) => println!("fail {}", hex(e.failure().unwrap_or("").as_bytes())),
        }
        return 0;
    }
    if tool == "usbfind" {
        // The same for the USB devices, in what a test has made up to be
        // /sys/bus/usb/devices: the devices, and where each one's file is.
        let Some(sys_usb) = rest.first() else { lost("usbfind where?") };
        let devices = crate::posix::usb_list(sys_usb);
        print!("{}", usb_lines(&devices));
        for d in &devices {
            println!("{}", crate::posix::usb_node(d));
        }
        return 0;
    }
    if tool == "usbnumbers" {
        print!("{}", crate::posix::usb_numbers());
        return 0;
    }
    if tool == "model" {
        return model();
    }
    if tool == "parts" {
        return parts();
    }
    if tool == "voice" {
        return voice(rest);
    }
    if tool == "scale" {
        return scale();
    }
    let mut w = Served::new();
    match tool.as_str() {
        "flash" => match flash::parse(rest) {
            Ok((opt, file)) => {
                let code = flash::run(&mut w, &opt, file.as_deref(), inside::TILE_FACTORY);
                w.end("exit", code)
            }
            Err(ArgError::Help) => {
                let text = format!("usage: flash_tile.py {}\n\n{}\n", flash::USAGE, flash::HELP);
                w.call(&format!("help {}", hex(text.as_bytes()))).ok();
                w.end("sysexit", 0)
            }
            Err(ArgError::Bad(text)) => {
                eprintln!("usage: flash_tile.py {}\nflash_tile.py: error: {}", flash::USAGE, text);
                w.end("sysexit", 2)
            }
        },
        "update" => {
            let mut confirm_by = update::CONFIRM_BY;
            if let [flag, seconds, after @ ..] = rest {
                if flag == "--confirm-by" {
                    confirm_by = seconds
                        .parse()
                        .unwrap_or_else(|_| lost(&format!("seconds that are none: {:?}", seconds)));
                    rest = after;
                }
            }
            match update::parse(rest) {
                Ok(mut opt) => {
                    opt.confirm_by = confirm_by;
                    let code = update::run(&mut w, &opt, &inside::UPDATE);
                    w.end("exit", code)
                }
                Err(ArgError::Help) => {
                    let text = format!("usage: update.py {}\n\n{}\n", update::USAGE, update::HELP);
                    w.call(&format!("help {}", hex(text.as_bytes()))).ok();
                    w.end("sysexit", 0)
                }
                Err(ArgError::Bad(text)) => {
                    eprintln!("usage: update.py {}\nupdate.py: error: {}", update::USAGE, text);
                    w.end("sysexit", 2)
                }
            }
        }
        "hub" => match dfu::parse(rest) {
            Ok((opt, file)) => {
                let code = dfu::run(&mut w, &opt, file.as_deref(), inside::HUB_FACTORY);
                w.end("exit", code)
            }
            Err(ArgError::Help) => {
                let text = format!("usage: pianotool hub {}\n\n{}\n", dfu::USAGE, dfu::HELP);
                w.call(&format!("help {}", hex(text.as_bytes()))).ok();
                w.end("sysexit", 0)
            }
            Err(ArgError::Bad(text)) => {
                eprintln!("usage: pianotool hub {}\npianotool hub: error: {}", dfu::USAGE, text);
                w.end("sysexit", 2)
            }
        },
        "monitor" => match monitor::parse(rest, false) {
            Ok(mut opt) => {
                opt.sound = false; // tools/monitor.py has no voice
                let code = monitor::run(&mut w, &opt, Arc::new(Library::none()));
                w.end("exit", code)
            }
            Err(ArgError::Help) => {
                let text = format!("usage: monitor.py {}\n\n{}\n", monitor::USAGE, monitor::HELP);
                w.call(&format!("help {}", hex(text.as_bytes()))).ok();
                w.end("sysexit", 0)
            }
            Err(ArgError::Bad(text)) => {
                eprintln!("usage: monitor.py {}\nmonitor.py: error: {}", monitor::USAGE, text);
                w.end("sysexit", 2)
            }
        },
        other => lost(&format!("no tool called {:?}", other)),
    }
}
