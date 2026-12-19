//! The keyboard as the console's lines describe it: tools/monitor.py's
//! `Model`. Lines in, and out of it what the page gets: `state()`, the
//! whole of it, and `changes()`, the keys that moved since the last call.
//!
//! It is the script's model line for line, and the tests run the two side
//! by side on the same lines (tests/test_pianotool.py, `Twin`): what they
//! give the page has to be the same to the letter. That is why a dict of
//! the script's is an `Obj` here, with its keys in the script's order, and
//! why a number is read as Python reads one.

use std::collections::{BTreeMap, HashMap, VecDeque};

use crate::json::{Json, Obj};
use crate::world::Scan;

pub const KEYS: i64 = 40; // core/proto.h: KEYS_N
const LOG_KEPT: usize = 60; // key events and log lines the page starts with
const UPTIME_TURNS: f64 = 65536.0; // a tile counts its seconds in 16 bits: 18 hours, then from 0

/// What the tile keeps of itself over a new `tiles`: what `info` said.
const KEPT: [&str; 8] = ["ports", "bad", "dropped", "up", "calibrated", "heard", "down", "way"];

/// A line of the log: a key going down or up, or words.
#[derive(Debug, Clone, PartialEq)]
pub enum Entry {
    Key {
        tile: i64,
        key: i64,
        on: bool,
        speed: i64,
        note: i64,
        vel: Option<i64>,
        /// Where its tile was as the key went down, if it had a place.
        at: Option<(i64, i64)>,
        /// A note in MPE: its channel and that channel's bend.
        mpe: Option<(i64, i64)>,
        seq: u64,
    },
    Said { tile: Option<i64>, log: String, seq: u64 },
}

impl Entry {
    fn numbered(mut self, n: u64) -> Entry {
        match &mut self {
            Entry::Key { seq, .. } | Entry::Said { seq, .. } => *seq = n,
        }
        self
    }

    pub fn json(&self) -> Json {
        let mut o = Obj::new();
        let seq = match self {
            Entry::Key { tile, key, on, speed, note, vel, at, mpe, seq } => {
                o.set("tile", Json::Int(*tile));
                o.set("key", Json::Int(*key));
                o.set("on", Json::Bool(*on));
                o.set("speed", Json::Int(*speed));
                o.set("note", Json::Int(*note));
                if let Some(vel) = vel {
                    o.set("vel", Json::Int(*vel));
                }
                if let Some((u, v)) = at {
                    o.set("at", Json::List(vec![Json::Int(*u), Json::Int(*v)]));
                }
                if let Some((chan, bend)) = mpe {
                    o.set("chan", Json::Int(*chan));
                    o.set("bend", Json::Int(*bend));
                }
                seq
            }
            Entry::Said { tile, log, seq } => {
                if let Some(tile) = tile {
                    o.set("tile", Json::Int(*tile));
                }
                o.set("log", Json::text(log));
                seq
            }
        };
        o.set("seq", Json::Int(*seq as i64));
        Json::Map(o)
    }
}

/// What `tiles` says of a tile, and in `more` what `info` added.
#[derive(Debug, Clone)]
pub struct Tile {
    pub n: i64,
    pub id: String,
    pub placed: bool,
    pub u: i64,
    pub v: i64,
    pub fw: String,
    pub said: String,
    pub more: Obj,
}

impl Tile {
    fn json(&self) -> Json {
        let mut o = Obj::new()
            .with("n", Json::Int(self.n))
            .with("id", Json::text(&self.id))
            .with("placed", Json::Bool(self.placed))
            .with("u", Json::Int(self.u))
            .with("v", Json::Int(self.v))
            .with("fw", Json::text(&self.fw))
            .with("said", Json::text(&self.said));
        o.update(self.more.clone());
        Json::Map(o)
    }
}

pub struct Model {
    /// Tells a page that this is another run.
    pub run: String,
    pub connected: bool,
    pub why: String,
    pub version: String,
    /// What was done about it, for the page.
    pub posmode: String,
    pub settings: Obj,
    pub layout: String,
    pub tiles: BTreeMap<i64, Tile>,
    pub hub_tile: Option<i64>,
    pub width: i64,
    pub height: i64,
    pub problems: Vec<String>,
    pub slow: Vec<String>,
    pub stats: Obj,
    pub power: Vec<String>,
    /// (tile, key): depth, for keys that are not up.
    pub depth: BTreeMap<(i64, i64), i64>,
    /// (tile, key): the `ev ... on` that holds.
    pub on: BTreeMap<(i64, i64), Entry>,
    pub log: VecDeque<Entry>,
    /// What each counter was when first seen.
    first: HashMap<String, i64>,
    /// Tile id: when its uptime was last read.
    up_seen: HashMap<String, f64>,
    /// Goes up with every change of `state()`.
    pub serial: u64,
    /// Numbers the entries of the log.
    pub seq: u64,
    moved: BTreeMap<(i64, i64), i64>,
    events: Vec<Entry>,
}

/// Where Python's `str.split()` and `str.strip()` cut.
pub(crate) fn is_space(c: char) -> bool {
    c.is_whitespace() || ('\u{1c}'..='\u{1f}').contains(&c)
}

/// Python's `int(text)` for a word of a line.
fn py_int(text: &str) -> Option<i64> {
    let (minus, digits) = match text.as_bytes().first()? {
        b'-' => (true, &text[1..]),
        b'+' => (false, &text[1..]),
        _ => (false, text),
    };
    let mut n: i128 = 0;
    let mut after_digit = false;
    for c in digits.bytes() {
        match c {
            b'0'..=b'9' => {
                n = n * 10 + (c - b'0') as i128;
                if n > i64::MAX as i128 {
                    return None; // Python goes on counting; no line of the hub's gets here
                }
                after_digit = true;
            }
            b'_' if after_digit => after_digit = false,
            _ => return None,
        }
    }
    if !after_digit {
        return None;
    }
    Some(if minus { -n } else { n } as i64)
}

/// `\d+` as a number that fits.
fn num(s: &mut Scan) -> Option<i64> {
    i64::try_from(s.number()?).ok()
}

/// `re.search(r"(\d+) Mbaud", text)`, or 0.
fn mbaud(text: &str) -> i64 {
    let b = text.as_bytes();
    let mut from = 0;
    while let Some(i) = text[from..].find(" Mbaud") {
        let end = from + i;
        let mut start = end;
        while start > 0 && b[start - 1].is_ascii_digit() {
            start -= 1;
        }
        if start < end {
            return text[start..end].parse().unwrap_or(0);
        }
        from = end + 1;
    }
    0
}

/// `re.search(r" fw ([0-9a-f]{4})", rest)`, or nothing.
fn fw_of(rest: &str) -> String {
    let mut from = 0;
    while let Some(i) = rest[from..].find(" fw ") {
        let at = from + i;
        if let Some(fw) = Scan::new(&rest[at + 4..]).hex(4) {
            return fw.to_string();
        }
        from = at + 1;
    }
    String::new()
}

/// A line of `tiles`: `3 9e8d454f at 0,1 parent S ...` or `... unplaced ...`.
fn tile_line(text: &str) -> Option<Tile> {
    let mut s = Scan::new(text);
    let n = num(&mut s)?;
    s.must(" ")?;
    let id = s.hex(8)?;
    s.must(" ")?;
    let (placed, u, v) = if s.lit("at ") {
        let u = s.int()?;
        s.must(",")?;
        (true, u, s.int()?)
    } else {
        s.must("unplaced")?;
        (false, 0, 0)
    };
    let rest = s.rest();
    Some(Tile {
        n,
        id: id.to_string(),
        placed,
        u,
        v,
        fw: fw_of(rest),
        said: rest.trim_matches(is_space).to_string(),
        more: Obj::new(),
    })
}

/// A counter and how far it has gone up since it was first seen.
fn count(first: &mut HashMap<String, i64>, name: &str, value: i64) -> Json {
    let was = first.entry(name.to_string()).or_insert(value);
    if value < *was {
        *was = 0; // its owner started again
    }
    Json::Map(Obj::new().with("n", Json::Int(value)).with("new", Json::Int(value - *was)))
}

fn forget_tile<T>(store: &mut BTreeMap<(i64, i64), T>, n: i64) {
    store.retain(|at, _| at.0 != n);
}

impl Model {
    pub fn new(run: String) -> Model {
        Model {
            run,
            connected: false,
            why: "looking for the hub".to_string(),
            version: String::new(),
            posmode: String::new(),
            settings: Obj::new(),
            layout: String::new(),
            tiles: BTreeMap::new(),
            hub_tile: None,
            width: 0,
            height: 0,
            problems: Vec::new(),
            slow: Vec::new(),
            stats: Obj::new(),
            power: Vec::new(),
            depth: BTreeMap::new(),
            on: BTreeMap::new(),
            log: VecDeque::new(),
            first: HashMap::new(),
            up_seen: HashMap::new(),
            serial: 0,
            seq: 0,
            moved: BTreeMap::new(),
            events: Vec::new(),
        }
    }

    // -- lines nobody asked for

    pub fn stream(&mut self, text: &str) {
        // None: half a line, from before the port was ours
        let _ = self.streamed(text);
    }

    fn streamed(&mut self, text: &str) -> Option<()> {
        let w: Vec<&str> = text.split(is_space).filter(|word| !word.is_empty()).collect();
        match *w.first()? {
            "depth" => {
                let tile = py_int(w.get(1)?)?;
                let mut pairs = Vec::new();
                for pair in w[2..].chunks_exact(2) {
                    pairs.push((py_int(pair[0])?, py_int(pair[1])?));
                }
                for (key, d) in pairs {
                    if !(0..KEYS).contains(&key) {
                        continue;
                    }
                    if d != 0 {
                        self.depth.insert((tile, key), d);
                    } else {
                        self.depth.remove(&(tile, key));
                    }
                    self.moved.insert((tile, key), d);
                }
            }
            "ev" => {
                let (tile, key) = (py_int(w.get(1)?)?, py_int(w.get(2)?)?);
                let word = *w.get(3)?;
                let (speed, note) = (py_int(w.get(4)?)?, py_int(w.get(5)?)?);
                let on = word == "on";
                if !(on || word == "off") || !(0..KEYS).contains(&key) {
                    return None;
                }
                let (mut vel, mut at, mut mpe) = (None, None, None);
                if on {
                    vel = Some(py_int(w.get(6)?)?);
                    let mut more = &w[7..];
                    if more.len() >= 2 && more[more.len() - 2] == "at" {
                        let place: Vec<&str> = more[more.len() - 1].split(',').collect();
                        let [u, v] = place.as_slice() else { return None };
                        at = Some((py_int(u)?, py_int(v)?));
                        more = &more[..more.len() - 2];
                    }
                    if more.len() >= 2 {
                        mpe = Some((py_int(more[0])?, py_int(more[1])?));
                    }
                }
                let e =
                    self.logged(Entry::Key { tile, key, on, speed, note, vel, at, mpe, seq: 0 });
                if on {
                    self.on.insert((tile, key), e);
                } else {
                    self.on.remove(&(tile, key));
                }
            }
            "log" => {
                let tile = py_int(w.get(1)?)?;
                let log = if w.len() > 2 { text.splitn(3, ' ').nth(2)? } else { "" };
                self.logged(Entry::Said { tile: Some(tile), log: log.to_string(), seq: 0 });
            }
            "power:" => {
                self.logged(Entry::Said { tile: None, log: text.to_string(), seq: 0 });
            }
            _ => {}
        }
        Some(())
    }

    fn logged(&mut self, e: Entry) -> Entry {
        self.seq += 1;
        let e = e.numbered(self.seq);
        if self.log.len() == LOG_KEPT {
            self.log.pop_front();
        }
        self.log.push_back(e.clone());
        self.events.push(e.clone());
        e
    }

    /// What moved since the last call, or None.
    pub fn changes(&mut self) -> Option<Json> {
        if self.moved.is_empty() && self.events.is_empty() {
            return None;
        }
        let m = Obj::new()
            .with("kind", Json::text("keys"))
            .with("depth", triples(&self.moved))
            .with("events", Json::List(self.events.iter().map(Entry::json).collect()));
        self.moved.clear();
        self.events.clear();
        Some(Json::Map(m))
    }

    // -- answers

    pub fn offline(&mut self, why: &str) {
        self.connected = false;
        self.why = why.to_string();
        self.depth.clear();
        self.on.clear();
        self.moved.clear();
        self.serial += 1;
    }

    pub fn online(&mut self, version: &str) {
        self.connected = true;
        self.why = String::new();
        self.version = version.to_string();
        self.first.clear();
        self.up_seen.clear();
        self.serial += 1;
    }

    pub fn take_settings(&mut self, lines: &[String], layout: &str) {
        let mut got = Obj::new();
        for text in lines {
            let mut s = Scan::new(text);
            let setting = (|| {
                let name = s.word()?;
                s.must(" = ")?;
                let value = s.int()?;
                s.end().then_some((name, value))
            })();
            if let Some((name, value)) = setting {
                got.set(name, Json::Int(value));
            }
        }
        if !got.same(&self.settings) || layout != self.layout {
            self.settings = got;
            self.layout = layout.to_string();
            self.serial += 1;
        }
    }

    /// `tiles`: who is there. Gives the numbers that are new.
    pub fn take_tiles(&mut self, lines: &[String]) -> Vec<i64> {
        let mut seen = BTreeMap::new();
        for text in lines {
            if let Some(t) = tile_line(text) {
                seen.insert(t.n, t);
            }
        }
        let new: Vec<i64> = seen
            .values()
            .filter(|t| self.tiles.get(&t.n).map_or(true, |old| old.id != t.id))
            .map(|t| t.n)
            .collect();
        let gone: Vec<i64> = self
            .tiles
            .keys()
            .filter(|n| !seen.contains_key(n) || new.contains(n))
            .copied()
            .collect();
        for n in gone {
            self.tiles.remove(&n);
            forget_tile(&mut self.depth, n);
            // A replacement may already have sent a key-down in this slot.
            // Its next `info` can reconcile the held keys.
            if !seen.contains_key(&n) {
                forget_tile(&mut self.on, n);
            }
        }
        for (n, mut t) in seen {
            if let Some(old) = self.tiles.get(&n) {
                for name in KEPT {
                    if let Some(value) = old.more.get(name) {
                        t.more.set(name, value.clone());
                    }
                }
            }
            self.tiles.insert(n, t);
        }
        self.serial += 1;
        new
    }

    pub fn take_grid(&mut self, lines: &[String]) {
        let (mut hub, mut size) = (None, (0, 0));
        let (mut problems, mut slow) = (Vec::new(), Vec::new());
        for text in lines {
            let mut s = Scan::new(text);
            if let Some(n) = s.must("hub on tile ").and_then(|_| num(&mut s)) {
                if s.end() {
                    hub = Some(n);
                }
            }
            let mut s = Scan::new(text);
            let both = (|| {
                let width = num(&mut s)?;
                s.must(" x ")?;
                let height = num(&mut s)?;
                s.end().then_some((width, height))
            })();
            if let Some(both) = both {
                size = both;
            }
            if let Some(problem) = text.strip_prefix("problem: ") {
                problems.push(problem.to_string());
            }
            if let Some(cable) = text.strip_prefix("slow: ") {
                slow.push(cable.to_string());
            }
        }
        self.hub_tile = hub;
        (self.width, self.height) = size;
        self.problems = problems;
        self.slow = slow;
        self.serial += 1;
    }

    /// `info <tile>`, read at `now`. True if the tile has started again
    /// since the last one.
    pub fn take_info(&mut self, n: i64, lines: &[String], now: f64) -> bool {
        let (mut ports, mut got, mut again) = (Obj::new(), Obj::new(), false);
        let mut keys_down = None;
        for text in lines {
            let mut s = Scan::new(text);
            if let Some(port) = s.one("WNES") {
                if s.lit(": ") {
                    let said = s.rest();
                    let port_is = Obj::new()
                        .with("text", Json::text(said))
                        .with("nobody", Json::Bool(said == "nobody"))
                        .with("hub", Json::Bool(said.starts_with("the hub")))
                        .with("rate", Json::Int(mbaud(said)));
                    ports.set(&port.to_string(), Json::Map(port_is));
                }
            }
            let mut s = Scan::new(text);
            let counted = (|| {
                s.must("up ")?;
                let up = num(&mut s)?;
                s.must(" s, ")?;
                let bad = num(&mut s)?;
                s.must(" bad frames, ")?;
                let dropped = num(&mut s)?;
                s.must(" frames dropped from a full queue")?;
                s.end().then_some((up, bad, dropped))
            })();
            if let Some((up, bad, dropped)) = counted {
                got.set("up", Json::Int(up));
                got.set("bad", Json::Int(bad));
                got.set("dropped", Json::Int(dropped));
            }
            let mut s = Scan::new(text);
            let heard = (|| {
                s.must("heard ")?;
                let heard = num(&mut s)?;
                s.must(" ms ago, ")?;
                let down = num(&mut s)?;
                s.must(" keys down")?;
                Some((heard, down))
            })();
            if let Some((heard, down)) = heard {
                got.set("heard", Json::Int(heard));
                got.set("down", Json::Int(down));
            }
            let mut s = Scan::new(text);
            if let Some(mask) = s.must("keys down: ").and_then(|_| s.hex(KEYS as usize / 4)) {
                if s.end() {
                    keys_down = u64::from_str_radix(mask, 16).ok();
                }
            }
            if text.starts_with("firmware ") {
                got.set("calibrated", Json::Bool(!text.contains("not calibrated")));
            }
            if text.starts_with("to the hub") || text == "no way to the hub" {
                got.set("way", Json::text(text));
            }
        }
        let Some(t) = self.tiles.get_mut(&n) else { return false };
        if !ports.0.is_empty() {
            t.more.set("ports", Json::Map(ports));
        }
        if let (Some(up), Some(bad), Some(dropped)) = (
            got.get("up").and_then(Json::int),
            got.get("bad").and_then(Json::int),
            got.get("dropped").and_then(Json::int),
        ) {
            let who = format!("tile {} ", t.id);
            let seen = self.up_seen.insert(t.id.clone(), now);
            let before = t.more.get("up").and_then(Json::int).unwrap_or(0);
            if let Some(seen) = seen {
                if up < before && before as f64 + (now - seen) < UPTIME_TURNS - 5.0 {
                    again = true; // it started again, and counts from 0
                    self.first.insert(format!("{}bad", who), 0);
                    self.first.insert(format!("{}dropped", who), 0);
                    forget_tile(&mut self.depth, n);
                }
            }
            got.set("bad", count(&mut self.first, &format!("{}bad", who), bad));
            got.set("dropped", count(&mut self.first, &format!("{}dropped", who), dropped));
        }
        // The snapshot follows the hub's key events on the wire. Its mask
        // can repair a dropped key-up. An older hub only says how many.
        if got.get("down") == Some(&Json::Int(0)) {
            keys_down = Some(0);
        }
        if let Some(mask) = keys_down {
            self.on.retain(|&(tile, key), _| tile != n || mask & (1 << key) != 0);
        }
        t.more.update(got);
        self.serial += 1;
        again
    }

    pub fn take_stats(&mut self, lines: &[String]) {
        let mut got = Obj::new().with("lines", Json::texts(lines));
        for text in lines {
            let mut s = Scan::new(text);
            let cable = (|| {
                s.must("cable: ")?;
                let bad = num(&mut s)?;
                s.must(" bad frames, ")?;
                let dropped = num(&mut s)?;
                s.must(" dropped from a full queue")?;
                Some((bad, dropped, mbaud(s.rest())))
            })();
            if let Some((bad, dropped, rate)) = cable {
                got.set("bad", count(&mut self.first, "hub bad", bad));
                got.set("dropped", count(&mut self.first, "hub dropped", dropped));
                got.set("rate", Json::Int(rate));
            }
            let mut s = Scan::new(text);
            let usb = (|| {
                s.must("usb: ")?;
                let midi = num(&mut s)?;
                s.must(" midi messages and ")?;
                let text = num(&mut s)?;
                s.must(" characters dropped")?;
                Some((midi, text))
            })();
            if let Some((midi, text)) = usb {
                got.set("midi_lost", count(&mut self.first, "midi lost", midi));
                got.set("text_lost", count(&mut self.first, "text lost", text));
            }
        }
        self.stats = got;
        self.serial += 1;
    }

    pub fn take_power(&mut self, lines: &[String]) {
        if lines != self.power.as_slice() {
            self.power = lines.to_vec();
            self.serial += 1;
        }
    }

    pub fn numbers(&self) -> Vec<i64> {
        self.tiles.keys().copied().collect()
    }

    pub fn ident(&self, n: i64) -> Option<&str> {
        self.tiles.get(&n).map(|t| t.id.as_str())
    }

    pub fn state(&self) -> Json {
        let hub_tile = self.hub_tile.map_or(Json::Null, Json::Int);
        Json::Map(
            Obj::new()
                .with("kind", Json::text("state"))
                .with("run", Json::text(&self.run))
                .with("serial", Json::Int(self.serial as i64))
                .with("connected", Json::Bool(self.connected))
                .with("why", Json::text(&self.why))
                .with("version", Json::text(&self.version))
                .with("posmode", Json::text(&self.posmode))
                .with("settings", Json::Map(self.settings.clone()))
                .with("layout", Json::text(&self.layout))
                .with("hub_tile", hub_tile)
                .with("width", Json::Int(self.width))
                .with("height", Json::Int(self.height))
                .with("problems", Json::texts(&self.problems))
                .with("slow", Json::texts(&self.slow))
                .with("tiles", Json::List(self.tiles.values().map(Tile::json).collect()))
                .with("stats", Json::Map(self.stats.clone()))
                .with("power", Json::texts(&self.power))
                .with("depth", triples(&self.depth))
                .with("on", Json::List(self.on.values().map(Entry::json).collect()))
                .with("log", Json::List(self.log.iter().map(Entry::json).collect())),
        )
    }
}

/// `[[tile, key, depth], ...]`, by tile and key.
fn triples(store: &BTreeMap<(i64, i64), i64>) -> Json {
    let triple = |(&(tile, key), &d): (&(i64, i64), &i64)| {
        Json::List(vec![Json::Int(tile), Json::Int(key), Json::Int(d)])
    };
    Json::List(store.iter().map(triple).collect())
}
