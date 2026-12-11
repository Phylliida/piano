//! The hub's console over its serial port, and its bridge to the cable:
//! tools/flash_tile.py's `Wire`, `Out` and `Hub`, in one piece.

use crate::world::{failure, Error, Res, Scan, World};

pub const SYNC: u8 = 0x7F;

// Times on the hub's side, in seconds (firmware/core/proto.h, hub/main.c).
pub const BRIDGE_START: f64 = 0.15; // the hub switches over once its `ok` has left
pub const DTR_LOW: f64 = 0.05;
pub const BRIDGE_END: f64 = 0.15; // the hub drops what was typed while a bridge ends
/// Backspaces: more than the console's longest line (core/hub.h:
/// HUB_LINE_MAX, 159).
pub const RUB_OUT: usize = 176;

/// The tile on the hub's cable, as `grid` and `info` show it.
#[derive(Debug, Clone, PartialEq)]
pub struct Tile {
    pub number: u64,
    pub id: String,
    pub firmware: Option<String>,
    pub port: Option<char>,
    pub heard: Option<u64>,
    pub up: Option<u64>,
}

pub struct Hub<'a> {
    pub w: &'a mut dyn World,
    pub verbose: bool,
    held: Vec<u8>,
    /// How many bytes went out.
    pub sent: usize,
    pub bridged: bool,
    mark: usize, // `sent` when the bridge began
}

impl<'a> Hub<'a> {
    pub fn new(w: &'a mut dyn World, verbose: bool) -> Hub<'a> {
        Hub { w, verbose, held: Vec::new(), sent: 0, bridged: false, mark: 0 }
    }

    /// The port is another one: nothing is held over from the one before.
    pub fn renew(&mut self) {
        self.held.clear();
        self.sent = 0;
        self.bridged = false;
        self.mark = 0;
    }

    // ------------------------------------------------- what the person reads

    pub fn say(&mut self, text: &str) {
        self.w.say(text);
    }

    pub fn detail(&mut self, text: &str) {
        if self.verbose {
            self.w.say(&format!("    {}", text));
        }
    }

    pub fn progress(&mut self, text: &str) {
        self.w.progress(text);
    }

    pub fn now(&mut self) -> f64 {
        self.w.now()
    }

    pub fn sleep(&mut self, seconds: f64) -> Res<()> {
        self.w.sleep(seconds)
    }

    // ------------------------------- bytes, with an end to every wait

    pub fn send(&mut self, data: &[u8]) -> Res<()> {
        self.w.write(data)?;
        self.sent += data.len();
        Ok(())
    }

    /// Drop what has arrived: it answers nothing that is asked from now on.
    pub fn forget(&mut self) -> Res<Vec<u8>> {
        let mut dropped = std::mem::take(&mut self.held);
        for _ in 0..64 {
            let more = self.w.read(0.0)?;
            if more.is_empty() {
                break;
            }
            dropped.extend(more);
        }
        Ok(dropped)
    }

    /// Drop what arrives until nothing has for `gap` seconds (or 2 s are over).
    pub fn settle(&mut self, gap: f64) -> Res<Vec<u8>> {
        let mut dropped = self.forget()?;
        let end = self.w.now() + 2.0;
        while self.w.now() < end {
            let more = self.w.read(gap)?;
            if more.is_empty() {
                break;
            }
            dropped.extend(more);
        }
        Ok(dropped)
    }

    fn more(&mut self, end: f64) -> Res<()> {
        let left = end - self.w.now();
        if left <= 0.0 {
            return Err(Error::NoAnswer);
        }
        let got = self.w.read(left)?;
        self.held.extend(got);
        Ok(())
    }

    pub fn take(&mut self, n: usize, end: f64) -> Res<Vec<u8>> {
        while self.held.len() < n {
            self.more(end)?;
        }
        Ok(self.held.drain(..n).collect())
    }

    pub fn line(&mut self, end: f64) -> Res<String> {
        let at = loop {
            if let Some(at) = self.held.iter().position(|&b| b == b'\n') {
                break at;
            }
            self.more(end)?;
        };
        let raw: Vec<u8> = self.held.drain(..=at).collect();
        let mut text: String =
            raw[..at].iter().map(|&b| if b < 128 { b as char } else { '\u{fffd}' }).collect();
        while text.ends_with('\r') {
            text.pop();
        }
        Ok(text)
    }

    // ------------------------------------------------------- the console

    /// Send one command; give the lines it answers before its `ok`.
    pub fn ask(&mut self, command: &str, wait: f64) -> Res<Vec<String>> {
        self.forget()?;
        self.detail(&format!("> {}", command));
        let mut data = command.as_bytes().to_vec();
        data.push(b'\r');
        self.send(&data)?;
        let end = self.w.now() + wait;
        let mut lines = Vec::new();
        loop {
            let text = self.line(end)?;
            self.detail(&format!("< {}", text));
            if text == "ok" {
                return Ok(lines);
            }
            if let Some(why) = text.strip_prefix("error: ") {
                return Err(Error::Hub(why.to_string(), lines));
            }
            lines.push(text);
        }
    }

    /// `ask`, with the two seconds most commands get.
    pub fn ask2(&mut self, command: &str) -> Res<Vec<String>> {
        self.ask(command, 2.0)
    }

    /// `ask`, for a command the console has an answer to.
    pub fn say_to(&mut self, command: &str, wait: f64) -> Res<Vec<String>> {
        match self.ask(command, wait) {
            Err(Error::NoAnswer) => {
                failure(format!("the hub's console did not answer `{}`", command))
            }
            other => other,
        }
    }

    /// The console's `version` line, or None if it does not answer.
    pub fn hello(&mut self, wait: f64) -> Res<Option<String>> {
        for _ in 0..2 {
            let lines = match self.ask("version", wait) {
                Ok(lines) => lines,
                Err(Error::NoAnswer) => return Ok(None),
                Err(Error::Hub(..)) => continue, // the tail of something else was in its line
                Err(e) => return Err(e),
            };
            if let Some(text) = lines.into_iter().find(|t| t.starts_with("piano hub")) {
                return Ok(Some(text));
            }
        }
        Ok(None)
    }

    /// Let go of DTR for a moment: to the hub, the end of a bridge.
    pub fn pulse_dtr(&mut self) -> Res<()> {
        self.w.set_dtr(false)?;
        self.w.sleep(DTR_LOW)?;
        self.w.set_dtr(true)?;
        self.w.sleep(BRIDGE_END)?;
        self.forget()?;
        Ok(())
    }

    /// Get the console's attention, whatever the last program left behind.
    pub fn wake(&mut self) -> Res<String> {
        for _ in 0..3 {
            // Rub out a line somebody left half typed, so that the Enter
            // after it runs nothing. 0x7F is the console's backspace; and
            // if a bridge is still on, it is the byte that does a ROM
            // bootloader at the far end the least harm.
            let mut data = vec![SYNC; RUB_OUT];
            data.push(b'\r');
            self.send(&data)?;
            self.settle(0.2)?;
            if let Some(text) = self.hello(1.0)? {
                return Ok(text);
            }
            // A bridge may still be on from a run that was cut off. What was
            // just sent has gone through it, so letting go of DTR ends it.
            self.pulse_dtr()?;
        }
        failure(
            "the serial port does not answer like the hub's console \
             (`version` got no `piano hub ...`). Is another program using the port?",
        )
    }

    /// Is a `quiet` on? The console refuses `ping` for that reason before
    /// it looks who the ping is for, and no tile is called nobody: so the
    /// question does nothing, whatever the answer.
    pub fn is_quiet(&mut self) -> Res<bool> {
        match self.ask2("ping nobody") {
            Ok(_) => Ok(false),
            Err(Error::Hub(text, _)) => Ok(text == "the cable is quiet"),
            Err(Error::NoAnswer) => failure("the hub's console stopped answering"),
            Err(e) => Err(e),
        }
    }

    pub fn bridge(&mut self, baud: u32, way: &str) -> Res<()> {
        match self.ask2(&format!("bridge {} e {}", baud, way)) {
            Ok(_) => {}
            Err(Error::Hub(text, _)) => {
                return failure(format!("the hub refused `bridge`: {}", text))
            }
            Err(Error::NoAnswer) => return failure("the hub did not answer `bridge`"),
            Err(e) => return Err(e),
        }
        self.bridged = true;
        self.mark = self.sent;
        self.w.sleep(BRIDGE_START)?;
        self.forget()?;
        Ok(())
    }

    /// End the bridge and see that the console is back.
    pub fn unbridge(&mut self) -> Res<()> {
        if !self.bridged {
            return Ok(());
        }
        if self.sent == self.mark {
            // The hub ends a bridge only after a byte has gone through it.
            self.send(&[SYNC])?;
            self.w.sleep(DTR_LOW)?;
        }
        for _ in 0..3 {
            self.pulse_dtr()?;
            if self.hello(0.7)?.is_some() {
                self.bridged = false;
                return Ok(());
            }
        }
        failure(
            "the hub does not come out of its bridge. Its USER button ends one; \
             so does unplugging it.",
        )
    }

    /// The tile on the hub's cable, as the console tells it; None without one.
    pub fn find_tile(&mut self) -> Res<Option<Tile>> {
        let asked = (|| -> Res<Option<(u64, Vec<String>)>> {
            let mut number = None;
            for text in self.ask2("grid")? {
                let mut s = Scan::new(&text);
                if s.lit("hub on tile ") {
                    if let Some(n) = s.number() {
                        if s.end() {
                            number = Some(n);
                        }
                    }
                }
            }
            match number {
                None => Ok(None),
                Some(n) => Ok(Some((n, self.ask2(&format!("info {}", n))?))),
            }
        })();
        let (number, lines) = match asked {
            Ok(Some(found)) => found,
            Ok(None) => return Ok(None),
            Err(Error::Hub(..)) => return Ok(None), // it went between the two commands
            Err(Error::NoAnswer) => return failure("the hub's console stopped answering"),
            Err(e) => return Err(e),
        };
        let mut tile =
            Tile { number, id: String::new(), firmware: None, port: None, heard: None, up: None };
        let mut id = None;
        for text in &lines {
            let mut s = Scan::new(text);
            if s.lit("tile ") && s.digits().is_some() && s.lit(" id ") {
                if let Some(hex) = s.hex(8) {
                    if s.lit(" ") {
                        id = Some(hex.to_string());
                    }
                }
            }
            let mut s = Scan::new(text);
            if s.lit("heard ") {
                if let Some(n) = s.number() {
                    if s.lit(" ms ago") {
                        tile.heard = Some(n);
                    }
                }
            }
            let mut s = Scan::new(text);
            if s.lit("firmware ") {
                if let Some(hex) = s.hex(4) {
                    if s.lit(",") {
                        tile.firmware = Some(hex.to_string());
                    }
                }
            }
            // "E: the hub, 4 Mbaud"; before 0002 no rate
            let mut s = Scan::new(text);
            if let Some(port) = s.one("WNES") {
                if s.lit(": the hub") && (s.end() || s.lit(",")) {
                    tile.port = Some(port);
                }
            }
            let mut s = Scan::new(text);
            if s.lit("up ") {
                if let Some(n) = s.number() {
                    if s.lit(" s,") {
                        tile.up = Some(n);
                    }
                }
            }
        }
        match id {
            None => Ok(None),
            Some(id) => {
                tile.id = id;
                Ok(Some(tile))
            }
        }
    }
}
