//! What each key plays: tools/play.py's `Voice` and the notes it works
//! out. The hub says which keys are down, how hard each was struck and how
//! far down it is; out of this come the lines the instrument takes
//! (sound.js: `on KEY NOTE VELOCITY`, `press KEY PRESSURE`, `off KEY`, ...)
//! and what is said to whoever sits at it.
//!
//! It is the script's voice line for line, and the tests run the two side
//! by side on the same keys and the same typed lines (tests/
//! test_pianotool.py, `TwinVoice`): what they tell the instrument and what
//! they say has to be the same to the letter. So a number is written as
//! Python writes one, and the keys are gone through in the order the
//! script's dicts keep them in.
//!
//! What is not the script's: nothing here writes anywhere. The lines for
//! the instrument collect in `told` and the ones for the person in `said`,
//! and the caller takes both after each call. The script's words `quit`
//! and `scale` are not words here. A page has no end to ask for. And a
//! scale file is on the other side of it, where the browser is: the page
//! sends the file itself, and the voice takes its bytes (`Tuning::scale`,
//! `tuned`).

use std::collections::BTreeMap;

use crate::json::{Json, Obj};
use crate::model::{is_space, Entry, Model, KEYS};
use crate::scale;
use crate::world::{failure, Res};

const COLS: i64 = 8; // core/proto.h: KEYS_COLS, KEYS_ROWS
const ROWS: i64 = 5;
/// Thousandths of a cent, as core/notes.c.
const FIFTH: i64 = 701955;
const THIRD: i64 = 386314;
const OCTAVE: i64 = 1200000;
pub const LAYOUTS: [&str; 4] = ["harmonic", "janko", "wicki", "fifths"];
const FITTED: i64 = 256; // synth/tuning.h: TUNING_MAX, the notes of a tuning it fits to
// Keep the steps exact when the Sound tab reads them as JavaScript numbers.
const STEP_MAX: i64 = (1 << 53) - 1;
const DEPTH_MAX: i64 = 255; // a key at the bottom, in the `depth` stream
const HI: i64 = 600; // core/keys.c: where a tile's notes begin unless it is told
const PATCH: &str = "KEYS"; // the sound unless told, where there is one of that name

pub const HELP: &str = "\
patch NAME | patches    the sound; the sounds there are
match X                 how far its partials are moved onto the tuning, 0 to 1
volume X                how loud: 1 is the synth's own
equal N [CENTS]         N equal steps to a period (1200 cents)
layout NAME             harmonic, janko, wicki or fifths, for the tuning that plays
steps A B               the layout's two steps themselves: to the key up and to the
                        right, and to the key straight up
base NOTE               the note of the first key (60 is middle C)
hub                     tuning, layout and base as the hub has them
pressure on|off|DEPTH   how far down a key is: told to the sound or not, or counted
                        from this depth (0 to 254) and not from each tile's `hi`
panic                   every note off
show                    what plays";

/// To a line that names a scale file.
const NO_SCALE: &str = "scale: a file is not named in a line here: the page's Sound tab has a button \
                        that chooses one";

// ------------------------------------------------------------ the notes ---

/// A number as it is said: no more of it than there is. Python's
/// `("%.6f" % (round(x, 6) + 0.0)).rstrip("0").rstrip(".")`.
pub fn number(x: f64) -> String {
    let mut text = format!("{:.6}", x);
    let kept = text.trim_end_matches('0').trim_end_matches('.').len();
    text.truncate(kept);
    if text == "-0" {
        text.remove(0); // the `+ 0.0`: what rounds to nothing has no sign
    }
    text
}

/// Python's `round(x, 3)`.
fn round3(x: f64) -> f64 {
    format!("{:.3}", x).parse().unwrap_or(x)
}

/// A tuning: how many cents above the first note each step is.
#[derive(Debug, Clone, PartialEq)]
pub enum Tuning {
    /// Equal steps: so many of them to a period of so many cents.
    Equal { n: i64, period: f64 },
    /// A Scala scale.
    Scale(Scale),
}

/// A Scala scale: each note of a period in cents above the first one, and
/// the last of them is the period.
#[derive(Debug, Clone)]
pub struct Scale {
    /// Its file, as whoever chose it named it.
    name: String,
    /// What the file says the scale is, as far as it is said.
    what: String,
    c: Vec<f64>,
    period: f64,
}

impl PartialEq for Scale {
    /// The same file by its name and the same notes: what it says it is
    /// plays nothing.
    fn eq(&self, other: &Scale) -> bool {
        self.name == other.name && self.c == other.c
    }
}

impl Scale {
    fn said(&self) -> String {
        let file = self.name.rsplit('/').next().unwrap_or("");
        let what = if self.what.is_empty() { String::new() } else { format!("{}, ", self.what) };
        format!("{} ({}{} notes to {} cents)", file, what, self.c.len(), number(self.period))
    }

    /// The notes themselves: the instrument in a browser has no files to
    /// open (the script's line is `tuning scale` and the file's name).
    fn line(&self) -> String {
        let notes: Vec<String> = self.c.iter().map(|c| number(*c)).collect();
        format!("tuning notes {}", notes.join(" "))
    }

    fn cents(&self, steps: i128) -> f64 {
        let n = self.c.len() as i128;
        let (turn, note) = (steps.div_euclid(n), steps.rem_euclid(n) as usize);
        turn as f64 * self.period + if note > 0 { self.c[note - 1] } else { 0.0 }
    }

    /// The step that comes nearest to an interval; of two as near, the higher.
    fn interval(&self, millicents: i64) -> i64 {
        let want = millicents as f64 / 1000.0;
        // Of each note of the scale, the steps on both sides of the interval:
        // the nearest of all is one of these. (And not every step of every
        // period that may hold it. A file's notes need not rise, nor stay
        // within the period: they may lie millions of its periods apart.)
        let mut nearest = (f64::INFINITY, 0);
        for note in 0..self.c.len() {
            let above = if note > 0 { self.c[note - 1] } else { 0.0 };
            let turn = ((want - above) / self.period).floor() as i64;
            for more in -1..=2 {
                let step = (turn + more) * self.c.len() as i64 + note as i64;
                let off = (self.cents(step as i128) - want).abs();
                if off < nearest.0 || (off == nearest.0 && step > nearest.1) {
                    nearest = (off, step);
                }
            }
        }
        nearest.1
    }
}

impl Tuning {
    pub fn equal(divisions: i64, period: f64) -> Res<Tuning> {
        if !((1..=1200).contains(&divisions) && (1.0..=12000.0).contains(&period)) {
            return failure("an equal tuning has 1 to 1200 steps to a period of 1 to 12000 cents");
        }
        Ok(Tuning::Equal { n: divisions, period })
    }

    /// A scale file's bytes as a tuning. `name`: the file, as whoever
    /// chose it names it. A failure says what is wrong with the file. (The
    /// script has the synth read the file, and takes the notes it prints:
    /// scale.rs reads the same in a file, and its period is above 0.)
    pub fn scale(name: &str, text: &[u8]) -> Res<Tuning> {
        let scl = match scale::read(name, text) {
            Ok(scl) => scl,
            Err(why) => return failure(why),
        };
        let period = scl.cents[scl.cents.len() - 1];
        // what the file says it is, no further than 60 letters
        let what: String = scl.what.chars().take(60).collect();
        let what = strip(&what).to_string();
        Ok(Tuning::Scale(Scale { name: name.to_string(), what, c: scl.cents, period }))
    }

    /// What it is, in words.
    pub fn said(&self) -> String {
        match self {
            Tuning::Equal { n, period } => {
                let more = if *n > FITTED { " (more than the sound is fitted to)" } else { "" };
                format!("{} equal steps to {} cents{}", n, number(*period), more)
            }
            Tuning::Scale(scale) => scale.said(),
        }
    }

    /// What it is, for the instrument.
    pub fn line(&self) -> String {
        match self {
            Tuning::Equal { n, .. } if *n > FITTED => "tuning none".to_string(),
            Tuning::Equal { n, period } => format!("tuning equal {} {}", n, number(*period)),
            Tuning::Scale(scale) => scale.line(),
        }
    }

    pub fn cents(&self, steps: i128) -> f64 {
        match self {
            Tuning::Equal { n, period } => steps as f64 * period / *n as f64,
            Tuning::Scale(scale) => scale.cents(steps),
        }
    }

    /// How many steps come nearest to an interval; of two as near, the
    /// higher. The hub's sum in whole numbers (core/notes.c) gives the same
    /// for its tunings: what is not exactly a half there is further from
    /// one than this is wrong.
    pub fn interval(&self, millicents: i64) -> i64 {
        match self {
            Tuning::Equal { n, period } => ((n * millicents) as f64 / (period * 1000.0) + 0.5).floor() as i64,
            Tuning::Scale(scale) => scale.interval(millicents),
        }
    }
}

/// A named layout's two steps in a tuning (core/notes.c: notes_layout).
/// The name is one of `LAYOUTS`: whoever calls has looked.
pub fn layout_steps(tuning: &Tuning, name: &str) -> (i64, i64) {
    let fifth = tuning.interval(FIFTH);
    let third = tuning.interval(THIRD);
    let octave = tuning.interval(OCTAVE);
    let tone = 2 * fifth - octave;
    match name {
        "harmonic" => (third, fifth),
        "janko" => (3 * octave - 5 * fifth, tone),
        "wicki" => (fifth, tone),
        _ => (fifth, octave), // fifths
    }
}

/// Where a key of the tile at u, v is, in the layout's two directions
/// (core/notes.c: notes_lattice).
fn lattice(u: i64, v: i64, key: i64) -> (i128, i128) {
    let a = COLS as i128 * u as i128 + key.div_euclid(ROWS) as i128;
    (a, ROWS as i128 * v as i128 + key.rem_euclid(ROWS) as i128 - a.div_euclid(2))
}

/// A key's number for the instrument.
fn key_id(at: (i64, i64)) -> i128 {
    at.0 as i128 * KEYS as i128 + at.1 as i128
}

fn strip(text: &str) -> &str {
    text.trim_matches(is_space)
}

fn words(text: &str) -> impl Iterator<Item = &str> {
    text.split(is_space).filter(|word| !word.is_empty())
}

/// Which of the patches: by its number, as the synth counts them, or by
/// its name, in letters of any size. None: the one that plays unless told.
pub fn patch_named(name: Option<&str>, patches: &[String]) -> Res<usize> {
    let Some(name) = name else {
        return Ok(patches.iter().position(|patch| patch == PATCH).unwrap_or(0));
    };
    if !name.is_empty() && name.bytes().all(|c| c.is_ascii_digit()) {
        if let Some(n) = name.parse::<usize>().ok().filter(|n| *n < patches.len()) {
            return Ok(n);
        }
    }
    let upper = |text: &str| strip(text).to_uppercase();
    let found = patches
        .iter()
        .position(|patch| patch == name)
        .or_else(|| patches.iter().position(|patch| upper(patch) == upper(name)));
    match found {
        Some(n) => Ok(n),
        None => failure(format!(
            "no patch {}: there is {}",
            if strip(name).is_empty() { "without a name" } else { strip(name) },
            patches.iter().map(|patch| strip(patch)).collect::<Vec<_>>().join(", ")
        )),
    }
}

pub fn a_match(x: f64) -> Res<f64> {
    if !(0.0..=1.0).contains(&x) {
        return failure("match: 0 to 1");
    }
    Ok(x)
}

pub fn a_depth(x: i64) -> Res<i64> {
    if !(0..DEPTH_MAX).contains(&x) {
        return failure(format!("the depth that pressure counts from is 0 to {}", DEPTH_MAX - 1));
    }
    Ok(x)
}

pub fn a_layout(name: &str) -> Res<&str> {
    if !LAYOUTS.contains(&name) {
        return failure(format!("layout: {}", LAYOUTS.join(", ")));
    }
    Ok(name)
}

pub fn a_steps(a: i64, b: i64) -> Res<(i64, i64)> {
    if ![a, b].iter().all(|x| (-STEP_MAX..=STEP_MAX).contains(x)) {
        return failure(format!("steps: -{} to {}", STEP_MAX, STEP_MAX));
    }
    Ok((a, b))
}

pub fn a_base(x: f64) -> Res<f64> {
    if !(-500.0..=500.0).contains(&x) {
        return failure("base: -500 to 500");
    }
    Ok(x)
}

/// Python's `float(text)` for a word of a typed line: Rust's, and a `_`
/// between two digits. (Digits that are not 0 to 9 are numbers there and
/// none here.)
pub fn py_float(text: &str) -> Option<f64> {
    let b = text.as_bytes();
    for (i, c) in b.iter().enumerate() {
        let between = i > 0 && b[i - 1].is_ascii_digit() && b.get(i + 1).is_some_and(u8::is_ascii_digit);
        if *c == b'_' && !between {
            return None;
        }
    }
    text.replace('_', "").parse().ok()
}

/// Python's `int(text)` for a word of a typed line. A number too long to
/// count here is the longest that is not: it is too large for whatever it
/// was typed for, and that is then what is said of it.
pub fn py_whole(text: &str) -> Option<i64> {
    let (minus, digits) = match text.as_bytes().first()? {
        b'-' => (true, &text[1..]),
        b'+' => (false, &text[1..]),
        _ => (false, text),
    };
    let mut n: i64 = 0;
    let mut after_digit = false;
    for c in digits.bytes() {
        match c {
            b'0'..=b'9' => {
                n = n.saturating_mul(10).saturating_add((c - b'0') as i64);
                after_digit = true;
            }
            b'_' if after_digit => after_digit = false,
            _ => return None,
        }
    }
    if !after_digit {
        return None;
    }
    Some(if minus { -n } else { n })
}

/// What the voice says, as this program says it: the script's option that
/// leaves the tiles alone has another name here.
pub fn ours(text: &str) -> String {
    text.replace("(--no-pressure)", "(--keep-posmode)")
}

// ------------------------------------------------------------ the voice ---

/// What is chosen here and not taken from the hub. None is the hub's.
#[derive(Debug, Clone, Default)]
pub struct Own {
    pub tuning: Option<Tuning>,
    pub layout: Option<String>,
    pub steps: Option<(i64, i64)>,
    pub base: Option<f64>,
}

/// How a voice begins.
#[derive(Debug, Clone)]
pub struct Opt {
    /// None: the one that plays unless told.
    pub patch: Option<String>,
    pub match_: f64,
    pub volume: Option<f64>,
    /// Is the instrument told how far down a key is?
    pub pressing: bool,
    /// Do the tiles say how far down a key is?
    pub can_press: bool,
    /// None: each tile's `hi`.
    pub press_from: Option<i64>,
    pub own: Own,
}

impl Default for Opt {
    fn default() -> Opt {
        Opt {
            patch: None,
            match_: 1.0,
            volume: None,
            pressing: true,
            can_press: true,
            press_from: None,
            own: Own::default(),
        }
    }
}

/// What a key plays: the tuning, two steps, the base.
#[derive(Debug, Clone)]
struct Plan {
    tuning: Tuning,
    a: i64,
    b: i64,
    cents: f64,
    said: String,
}

impl Plan {
    fn what(plan: &Option<Plan>) -> Option<(&Tuning, i64, i64, f64)> {
        plan.as_ref().map(|p| (&p.tuning, p.a, p.b, p.cents))
    }
}

/// A key that is down.
struct Held {
    at: (i64, i64),
    /// Of its `on`.
    seq: u64,
    sounds: bool,
    /// The pressure the instrument was told.
    told: f64,
}

/// What a key plays, from the hub's settings and what is chosen here.
fn worked_out(own: &Own, set: &Obj, layout: &str) -> Res<Plan> {
    let get = |name: &str, unless: i64| set.get(name).and_then(Json::int).unwrap_or(unless);
    let tuning = match &own.tuning {
        Some(tuning) => tuning.clone(),
        None => Tuning::equal(get("divisions", 12), get("period", 1200) as f64)?,
    };
    let mut name = words(layout).next().unwrap_or("custom");
    let (mut a, mut b) = (get("stepa", 4), get("stepb", 7));
    let mut as_they_are = false;
    if let Some(steps) = own.steps {
        name = "custom";
        (a, b) = steps;
    } else if own.layout.is_some() || (own.tuning.is_some() && LAYOUTS.contains(&name)) {
        name = own.layout.as_deref().unwrap_or(name);
        (a, b) = layout_steps(&tuning, name);
    } else if own.tuning.is_some() {
        as_they_are = true;
    }
    // The base in cents, and whole where the hub's is: a key that is
    // exactly between two notes is then as near to 0 and to 127 here as
    // it is there.
    let cents = match own.base {
        Some(base) => base * 100.0,
        None => (get("base", 48) as i128 * 100 + get("tune", 0) as i128) as f64,
    };
    let here: Vec<&str> = [
        ("the tuning", own.tuning.is_some()),
        ("the layout", own.steps.is_some() || own.layout.is_some()),
        ("the base", own.base.is_some()),
    ]
    .iter()
    .filter(|(_, chosen)| *chosen)
    .map(|(what, _)| *what)
    .collect();
    let mut said = format!(
        "plays {}, {} {} {}, from note {} ({})",
        tuning.said(),
        name,
        a,
        b,
        number(cents / 100.0),
        if here.is_empty() { "as the hub has it".to_string() } else { here.join(", ") + " chosen here" }
    );
    if as_they_are {
        said += ": the hub's custom steps, taken as they are";
    }
    Ok(Plan { tuning, a, b, cents, said })
}

/// The keys that are down as notes of the instrument, and the talk about
/// what they play.
pub struct Voice {
    patches: Vec<String>,
    own: Own,
    /// The hub's settings and layout, once they are known.
    hub: Option<(Obj, String)>,
    plan: Option<Plan>,
    why_not: String,
    /// The keys that are down, in the order the script's `held` has them:
    /// one that is struck again goes to the end.
    held: Vec<Held>,
    /// And in the order the script's model has them: there one that is
    /// struck again stays where it is.
    order: Vec<(i64, i64)>,
    patch: usize,
    match_: f64,
    volume: Option<f64>,
    pressing: bool,
    can_press: bool,
    press_from: Option<i64>,
    /// Tile: where its notes begin, thousandths of travel.
    hi: BTreeMap<i64, i64>,
    /// Lines for the instrument that nobody has taken yet.
    pub told: Vec<String>,
    /// And what is to be said to the person.
    pub said: Vec<String>,
}

impl Voice {
    pub fn new(patches: Vec<String>, opt: Opt) -> Res<Voice> {
        let patch = patch_named(opt.patch.as_deref(), &patches)?;
        let mut voice = Voice {
            patches,
            own: opt.own,
            hub: None,
            plan: None,
            why_not: "the hub has not said its settings yet".to_string(),
            held: Vec::new(),
            order: Vec::new(),
            patch,
            match_: opt.match_,
            volume: opt.volume,
            pressing: opt.pressing,
            can_press: opt.can_press,
            press_from: opt.press_from,
            hi: BTreeMap::new(),
            told: Vec::new(),
            said: Vec::new(),
        };
        voice.told = voice.state();
        Ok(voice)
    }

    /// The lines and the words since they were last taken.
    pub fn take(&mut self) -> (Vec<String>, Vec<String>) {
        (std::mem::take(&mut self.told), std::mem::take(&mut self.said))
    }

    // -- to the instrument

    fn tell(&mut self, line: String) {
        self.told.push(line);
    }

    fn say(&mut self, text: impl Into<String>) {
        self.said.push(text.into());
    }

    /// Everything the instrument is to know that is not a key: what one
    /// that has just begun is told first.
    pub fn state(&self) -> Vec<String> {
        let mut lines = vec![format!("patch {}", self.patch)];
        if let Some(volume) = self.volume {
            lines.push(format!("volume {}", number(volume)));
        }
        lines.push(format!("match {}", number(self.match_)));
        if let Some(plan) = &self.plan {
            lines.push(plan.tuning.line());
            lines.push(format!("base {}", number(plan.cents / 100.0)));
        }
        lines
    }

    /// Every note off. The keys that are down stay silent until they are
    /// struck again.
    fn silence(&mut self) {
        self.tell("alloff".to_string());
        for k in &mut self.held {
            k.sounds = false;
        }
    }

    // -- from the hub

    /// The hub's settings, as it has just said them.
    pub fn settings(&mut self, settings: &Obj, layout: &str) {
        let same = self.hub.as_ref().is_some_and(|(set, name)| set.same(settings) && name == layout);
        if !same {
            self.hub = Some((settings.clone(), layout.to_string()));
            self.replan();
        }
    }

    /// Where each tile's notes begin.
    pub fn his(&mut self, hi: BTreeMap<i64, i64>) {
        self.hi = hi;
    }

    pub fn wants_hi(&self) -> bool {
        self.pressing && self.press_from.is_none()
    }

    /// For a test: each tile's `hi`, and how many keys are down.
    pub fn knows(&self) -> (BTreeMap<i64, i64>, usize) {
        (self.hi.clone(), self.held.len())
    }

    /// Is there a tile among these whose `hi` is not known?
    pub fn lacks_hi(&self, tiles: &[i64]) -> bool {
        tiles.iter().any(|n| !self.hi.contains_key(n))
    }

    /// Work out again what a key plays. If that is new, the instrument is
    /// told and the keys that are down fall silent. True if something was
    /// said about it.
    fn replan(&mut self) -> bool {
        let Some((set, layout)) = &self.hub else {
            return false;
        };
        let plan = match worked_out(&self.own, set, layout) {
            Ok(plan) => Some(plan),
            Err(e) => {
                // settings no hub of ours gives
                self.why_not = e.failure().unwrap_or("the hub's settings are not ones to play by").to_string();
                self.say(format!("nothing plays: {}", self.why_not));
                None
            }
        };
        let was = std::mem::replace(&mut self.plan, plan);
        if Plan::what(&self.plan) != Plan::what(&was) {
            self.silence();
            if let Some(plan) = &self.plan {
                let lines = [plan.tuning.line(), format!("base {}", number(plan.cents / 100.0))];
                self.told.extend(lines);
            }
        }
        if let Some(plan) = &self.plan {
            if was.as_ref().is_none_or(|was| was.said != plan.said) {
                let said = plan.said.clone();
                self.say(said);
                return true;
            }
        }
        self.plan.is_none()
    }

    /// The note of a key of the tile at u, v: MIDI's numbers, and not
    /// whole. None: so far from the first key that it is no note at all.
    fn note(plan: &Plan, u: i64, v: i64, key: i64) -> Option<f64> {
        let (a, b) = lattice(u, v, key);
        let steps = a.checked_mul(plan.a as i128)?.checked_add(b.checked_mul(plan.b as i128)?)?;
        Some((plan.cents + plan.tuning.cents(steps)) / 100.0)
    }

    /// A key has gone down, so hard. True if it sounds. `place`: where its
    /// tile is, as the hub's line of the key says, and not where `tiles`
    /// last had it: a tile that joins in the west or the south moves all
    /// the others, and then the two differ until the next `tiles`. None: it
    /// has no place.
    fn strike(&mut self, place: Option<(i64, i64)>, at: (i64, i64), vel: i64) -> bool {
        let (Some(plan), Some((u, v))) = (&self.plan, place) else {
            return false;
        };
        let Some(note) = Voice::note(plan, u, v, at.1) else {
            return false;
        };
        if !(0.0..=127.0).contains(&(note + 0.5).floor()) {
            return false;
        }
        self.tell(format!("on {} {:.4} {}", key_id(at), note, vel));
        true
    }

    /// How far down a key is, for the instrument: 0 where its note begins,
    /// 1 at the bottom.
    fn pressure(&self, tile: i64, depth: i64) -> f64 {
        let most = DEPTH_MAX as f64;
        let start = match self.press_from {
            Some(depth) => depth as f64,
            None => {
                let hi = self.hi.get(&tile).copied().unwrap_or(HI);
                let start = (hi as i128 * DEPTH_MAX as i128) as f64 / 1000.0;
                if start < most - 1.0 { start } else { most - 1.0 }
            }
        };
        let down = (depth as f64 - start) / (most - start);
        let down = if down > 0.0 { down } else { 0.0 };
        round3(if down < 1.0 { down } else { 1.0 })
    }

    /// Tell the instrument what has changed of the keys.
    pub fn keys(&mut self, model: &Model) {
        let on = &model.on;
        // The keys that are down, as the script's model has them: in the
        // order they went down.
        self.order.retain(|at| on.contains_key(at));
        let mut new: Vec<(u64, (i64, i64))> = on
            .iter()
            .filter(|(at, _)| !self.order.contains(at))
            .map(|(at, e)| (if let Entry::Key { seq, .. } = e { *seq } else { 0 }, *at))
            .collect();
        new.sort();
        self.order.extend(new.iter().map(|(_, at)| *at));

        let mut i = 0;
        while i < self.held.len() {
            let k = &self.held[i];
            if matches!(on.get(&k.at), Some(Entry::Key { seq, .. }) if *seq == k.seq) {
                i += 1;
                continue;
            }
            let k = self.held.remove(i);
            if k.sounds {
                self.tell(format!("off {}", key_id(k.at)));
            }
        }
        for at in self.order.clone() {
            let Some(Entry::Key { seq, vel: Some(vel), at: place, .. }) = on.get(&at) else {
                continue;
            };
            let i = match self.held.iter().position(|k| k.at == at) {
                Some(i) => i,
                None => {
                    let sounds = self.strike(*place, at, *vel);
                    self.held.push(Held { at, seq: *seq, sounds, told: 0.0 });
                    self.held.len() - 1
                }
            };
            if self.held[i].sounds && self.pressing {
                let p = self.pressure(at.0, model.depth.get(&at).copied().unwrap_or(0));
                if p != self.held[i].told {
                    self.held[i].told = p;
                    self.tell(format!("press {} {}", key_id(at), number(p)));
                }
            }
        }
    }

    // -- from whoever sits at it

    /// What a key plays, in words.
    fn plays(&self) -> String {
        match &self.plan {
            Some(plan) => plan.said.clone(),
            None => format!("nothing plays: {}", self.why_not),
        }
    }

    fn show(&mut self) {
        let said = self.plays();
        self.say(said);
    }

    /// What a page shows of it, and sets its controls by. (The script has
    /// no page for this: it is the program's alone.) A number that may not
    /// be whole is a text, as it is said.
    pub fn shown(&self) -> Json {
        let pressure = match (self.pressing, self.press_from) {
            (false, _) => Json::text("off"),
            (true, None) => Json::text("on"),
            (true, Some(depth)) => Json::Int(depth),
        };
        // what plays: the tuning, the layout's two steps, the first key's note
        let plan = match &self.plan {
            Some(Plan { tuning, a, b, cents, .. }) => {
                let (equal, period, scale) = match tuning {
                    Tuning::Equal { n, period } => (Json::Int(*n), *period, Json::Null),
                    Tuning::Scale(scale) => (Json::Null, scale.period, Json::Str(scale.said())),
                };
                let mut shown = Obj::new()
                    .with("equal", equal)
                    .with("period", Json::text(&number(period)))
                    .with("scale", scale)
                    .with("steps", Json::List(vec![Json::Int(*a), Json::Int(*b)]))
                    .with("base", Json::text(&number(cents / 100.0)));
                if let Tuning::Scale(scale) = tuning {
                    // The period is separate. Degree zero begins at the base.
                    let mut notes = vec![Json::Int(0)];
                    notes.extend(scale.c[..scale.c.len() - 1].iter()
                        .map(|c| Json::Int((c * 1000.0).round() as i64)));
                    shown.set("notes", Json::List(notes));
                }
                Json::Map(shown)
            }
            None => Json::Null,
        };
        // and what of it is chosen here: the rest is the hub's
        let layout = match (&self.own.steps, &self.own.layout) {
            (Some(_), _) => Json::text("steps"),
            (None, Some(name)) => Json::text(name),
            (None, None) => Json::Null,
        };
        let own = Obj::new()
            .with("tuning", Json::Bool(self.own.tuning.is_some()))
            .with("layout", layout)
            .with("base", Json::Bool(self.own.base.is_some()));
        let patches = self.patches.iter().map(|patch| Json::text(strip(patch))).collect();
        Json::Map(
            Obj::new()
                .with("patches", Json::List(patches))
                .with("patch", Json::Int(self.patch as i64))
                .with("match", Json::text(&number(self.match_)))
                .with("volume", self.volume.map_or(Json::Null, |v| Json::text(&number(v))))
                .with("pressure", pressure)
                .with("can_press", Json::Bool(self.can_press))
                .with("plays", Json::Str(self.plays()))
                .with("plan", plan)
                .with("own", Json::Map(own)),
        )
    }

    fn show_sound(&mut self) {
        let how = match (self.pressing, self.press_from) {
            (false, _) => "not told".to_string(),
            (true, None) => "from each tile's `hi`".to_string(),
            (true, Some(depth)) => format!("from depth {}", depth),
        };
        let volume = self.volume.map_or(String::new(), |v| format!(", volume {}", number(v)));
        let said = format!(
            "the sound: {}, match {}{}, pressure {}",
            strip(&self.patches[self.patch]),
            number(self.match_),
            volume,
            how
        );
        self.say(said);
    }

    /// What is chosen here has changed.
    fn chosen(&mut self, own: Own) {
        self.own = own;
        if !self.replan() {
            self.show();
        }
    }

    /// A tuning is chosen here: a scale file's, which no typed line holds
    /// (the script's `scale FILE`).
    pub fn tuned(&mut self, tuning: Tuning) {
        self.chosen(Own { tuning: Some(tuning), ..self.own.clone() });
    }

    /// A line typed while it plays. A failure says what is wrong with it,
    /// and then nothing has changed.
    pub fn typed(&mut self, text: &str) -> Res<()> {
        let text = strip(text);
        let (word, rest) = match text.split_once(' ') {
            Some((word, rest)) => (word, strip(rest)),
            None => (text, ""),
        };
        // So many numbers, or what is said of the line.
        fn numbers<T>(got: Option<Vec<T>>, count: &[usize], usage: &str) -> Res<Vec<T>> {
            match got {
                Some(got) if count.contains(&got.len()) => Ok(got),
                _ => failure(usage),
            }
        }
        let floats = |count: &[usize], usage: &str| {
            let got: Option<Vec<f64>> = words(rest).map(|w| py_float(w).filter(|x| x.is_finite())).collect();
            numbers(got, count, usage)
        };
        let wholes = |count: &[usize], usage: &str| numbers(words(rest).map(py_whole).collect(), count, usage);

        match word {
            "" => {}
            "help" => self.say(HELP),
            "patches" => {
                let all: Vec<String> =
                    self.patches.iter().enumerate().map(|(i, patch)| format!("{} {}", i, strip(patch))).collect();
                self.say(all.join("  "));
            }
            "patch" => {
                self.patch = patch_named(Some(rest), &self.patches)?;
                self.tell(format!("patch {}", self.patch));
                self.show_sound();
            }
            "match" => {
                self.match_ = a_match(floats(&[1], "match: 0 to 1")?[0])?;
                self.tell(format!("match {}", number(self.match_)));
                self.show_sound();
            }
            "volume" => {
                let volume = floats(&[1], "volume: a number")?[0];
                self.volume = Some(volume);
                self.tell(format!("volume {}", number(volume)));
                self.show_sound();
            }
            "pressure" => {
                let from = match rest {
                    "on" | "off" => None,
                    _ => {
                        let usage = format!(
                            "pressure: on, off, or the depth it counts from, 0 to {}",
                            DEPTH_MAX - 1
                        );
                        Some(a_depth(wholes(&[1], &usage)?[0])?)
                    }
                };
                if rest != "off" && !self.can_press {
                    return failure(
                        "the tiles were left alone (--no-pressure), so they do not say \
                         how far down a key is: start again without it",
                    );
                }
                self.press_from = from;
                self.pressing = rest != "off";
                if !self.pressing {
                    let mut lines = Vec::new();
                    for k in &mut self.held {
                        if k.sounds && k.told != 0.0 {
                            k.told = 0.0;
                            lines.push(format!("press {} 0", key_id(k.at)));
                        }
                    }
                    self.told.extend(lines);
                }
                self.show_sound();
            }
            "panic" => self.silence(),
            "show" => {
                self.show();
                self.show_sound();
            }
            "equal" => {
                let got = floats(&[1, 2], "equal: how many steps, and perhaps the period in cents")?;
                if got[0].fract() != 0.0 {
                    return failure("equal: a whole number of steps");
                }
                let tuning = Tuning::equal(got[0] as i64, got.get(1).copied().unwrap_or(1200.0))?;
                self.chosen(Own { tuning: Some(tuning), ..self.own.clone() });
            }
            "layout" => {
                let layout = Some(a_layout(rest)?.to_string());
                self.chosen(Own { layout, steps: None, ..self.own.clone() });
            }
            "steps" => {
                let got = wholes(&[2], "steps: two whole numbers")?;
                // they are the layout until one is named
                let steps = Some(a_steps(got[0], got[1])?);
                self.chosen(Own { steps, ..self.own.clone() });
            }
            "base" => {
                let base = Some(a_base(floats(&[1], "base: a note (60 is middle C)")?[0])?);
                self.chosen(Own { base, ..self.own.clone() });
            }
            "hub" => self.chosen(Own::default()), // nothing is chosen here
            "scale" => return failure(NO_SCALE),
            _ => return failure(format!("{}: not a word here (`help` lists them)", word)),
        }
        Ok(())
    }
}
