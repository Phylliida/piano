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
//!   sleep SECONDS, out TEXT, prompt TEXT, help TEXT, exit CODE,
//!   sysexit CODE
//!
//!   ok T, data BYTES T, fail TEXT, oserr TEXT, int (Ctrl-C), eof
//!
//! One thing of the real world's is tried from here too, because it wants
//! a directory to look in that only a test would name: `--served find DIR`
//! (see `main`).
//!
//! `--served model` goes the other way: the test calls, and this answers.
//! It is the monitor's model (model.rs) with nothing around it, for the
//! test to give the lines that it gives tools/monitor.py's (see `model`).

use std::io::{BufRead, Write};

use crate::args::ArgError;
use crate::flash;
use crate::inside;
use crate::json::Json;
use crate::model::Model;
use crate::update;
use crate::world::{Error, Res, World};

pub struct Served {
    time: f64,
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
        let mut w = Served { time: 0.0 };
        w.call("now").ok();
        w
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
                self.time = time(t);
                Ok(Vec::new())
            }
            ["data", data, t] => {
                self.time = time(t);
                Ok(unhex(data))
            }
            ["fail", text, t] => {
                self.time = time(t);
                Err(Error::Failure(words(&unhex(text))))
            }
            ["oserr", text, t] => {
                self.time = time(t);
                Err(Error::Os(words(&unhex(text))))
            }
            ["int", t] => {
                self.time = time(t);
                Err(Error::Stop)
            }
            ["eof", t] => {
                self.time = time(t);
                Err(Error::Eof)
            }
            _ => lost(&format!("an answer that is none: {:?}", line)),
        }
    }

    fn end(&mut self, word: &str, code: i32) -> i32 {
        self.send(&format!("{} {}", word, code));
        0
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
        self.time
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
        let parts: Vec<&str> = line.split(' ').collect();
        let text = |i: usize| -> String {
            match parts.get(i) {
                Some(&"-") => String::new(),
                Some(word) => words(&unhex(word)),
                None => lost(&format!("a call that lacks something: {:?}", line)),
            }
        };
        let lines = |from: usize| -> Vec<String> { (from..parts.len()).map(text).collect() };
        let number = |i: usize| -> i64 {
            match parts.get(i).and_then(|word| word.parse().ok()) {
                Some(n) => n,
                None => lost(&format!("a call that lacks a number: {:?}", line)),
            }
        };
        let numbers = |list: Vec<i64>| Json::List(list.into_iter().map(Json::Int).collect());
        let gave = match parts[0] {
            "new" => {
                m = Model::new(text(1));
                Json::Null
            }
            "stream" => {
                m.stream(&text(1));
                Json::Null
            }
            "changes" => m.changes().unwrap_or(Json::Null),
            "offline" => {
                m.offline(&text(1));
                Json::Null
            }
            "online" => {
                m.online(&text(1));
                Json::Null
            }
            "settings" => {
                m.take_settings(&lines(2), &text(1));
                Json::Null
            }
            "tiles" => numbers(m.take_tiles(&lines(1))),
            "grid" => {
                m.take_grid(&lines(1));
                Json::Null
            }
            "stats" => {
                m.take_stats(&lines(1));
                Json::Null
            }
            "power" => {
                m.take_power(&lines(1));
                Json::Null
            }
            "info" => {
                let now: f64 = match parts.get(2).and_then(|word| word.parse().ok()) {
                    Some(now) => now,
                    None => lost(&format!("a call that lacks a time: {:?}", line)),
                };
                Json::Bool(m.take_info(number(1), &lines(3), now))
            }
            "numbers" => numbers(m.numbers()),
            "ident" => m.ident(number(1)).map_or(Json::Null, Json::text),
            "state" => m.state(),
            "spread" => Json::Str(m.state().spread()),
            "posmode" => {
                m.posmode = text(1);
                Json::Null
            }
            _ => lost(&format!("a call that is none: {:?}", line)),
        };
        let answer = format!("{}\t{}", gave.packed(), m.state().packed());
        if writeln!(out, "{}", answer).and_then(|_| out.flush()).is_err() {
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
    if tool == "model" {
        return model();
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
        other => lost(&format!("no tool called {:?}", other)),
    }
}
