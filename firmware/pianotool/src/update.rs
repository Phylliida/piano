//! Give every tile and the hub a new program, through the hub: a port of
//! tools/update.py, whose top says what is done, step by step, and what has
//! never been tried. The messages are that script's, word for word, and so
//! are the waits.

use std::iter::once;

use crate::args::{unknown, Arg, ArgError, Args};
use crate::flash;
use crate::hub::Hub;
use crate::image::{self, slot_name, Image};
use crate::world::{failure, io_text, Error, Res, Scan, World};

const CHUNK: usize = 48; // core/fw.h: FW_CHUNK, the most one write carries
const TRIAL: f64 = 60.0; // core/fw.h: FW_TRIAL_MS

// Seconds.
const ASK_WAIT: f64 = 4.0; // the hub gives a tile half a second, and a sector's erase comes on top
const LOOK_WAIT: f64 = 4.0; // a tile that is silent for 3 s leaves the hub's list
const LIST_WAIT: f64 = 6.0; // a hub that has only just got its power is still finding its tiles
const LIST_SAME: f64 = 1.0; // ... and has found them when the list stays as it is for this long
const NOBODY_WAIT: f64 = 2.0;
// a tile restarts 250 ms after the command, which the hub may still be
// repeating 400 ms after it first said it
const RESTART_WAIT: f64 = 1.0;
const BACK_WAIT: f64 = 15.0; // the tiles find the hub again, each ring of them after the one before
const HUB_BACK_WAIT: f64 = TRIAL + 15.0; // a hub program without a console is replaced after TRIAL
const HUB_SLOW: f64 = 8.0; // a restart and USB take two or three
/// After the restart; later, a confirm would race the trial's end.
pub const CONFIRM_BY: f64 = TRIAL - 15.0;

const SILENT_MAX: u32 = 5; // times in a row a node may not answer while it is sent a program
const FAILS_MAX: u32 = 8; // times in a row it may refuse
const BEGIN_MAX: u32 = 3; // times one image is begun
const KICKS: u32 = 2; // times a tile that did not restart is told again

const OLD_HUB: &str = "\
the hub's console has no `fw` command: its program is from before programs
went through the hub. The hub needs build/hub/hub_factory.bin once, over USB
DFU (firmware/README.md). After that this script reaches it and every tile.";

const NO_SLOTS_TILE: &str = "\
its program knows nothing of slots: the chip was flashed without the
    bootloader, and takes no program through the hub. tools/flash_tile.py gives
    it build/tile/tile_factory.bin, with the hub's cable in this tile's W or S port";

const NO_SLOTS_HUB: &str = "\
its program knows nothing of slots: the chip was flashed without the
    bootloader, and takes no program this way. It needs
    build/hub/hub_factory.bin once, over USB DFU (firmware/README.md)";

const NOT_RESTARTED: &str = "\
No node was restarted: each still runs what it ran. What was sent stays where
it is, and the next run goes on from there. (A node that restarts before then
tries its new program for a minute and goes back to the old one.)";

const NOT_CONFIRMED: &str = "\
Nothing was confirmed: every new program that was started goes back to the one
before it by itself, within a minute of its start. After that, run this again;
--check shows who runs what.";

const ON_TRIAL: &str = "\
The nodes that restarted are trying their new programs, and none was confirmed.
Run this again within the minute and it confirms them; if not, each goes back
to its old program by itself.";

const HALF_CONFIRMED: &str = "\
A node that was not confirmed goes back to its old program by itself, within a
minute of its restart; the confirmed ones keep the new one. Run this again: it
confirms a node that is still trying, and sends the others their program again.";

const HUB_NOT_BACK: &str = "\
the hub did not come back after its restart ({why}).
Unplug it and plug it in again: its bootloader does not start a second time a
program that was not confirmed, so the one from before runs then. If the hub
stays away all the same, build/hub/hub_factory.bin over USB DFU is what is left
(firmware/README.md).";

pub struct Opt {
    /// Where `make tile hub` put the images; None: the ones inside this
    /// program.
    pub build: Option<String>,
    /// "tiles" or "hub".
    pub only: Option<String>,
    pub port: Option<String>,
    pub check: bool,
    pub verbose: bool,
    /// CONFIRM_BY, which a test makes shorter.
    pub confirm_by: f64,
}

/// The images inside this program: a node's for slot A and for slot B.
pub struct BuiltIn<'a> {
    pub tile: [&'a [u8]; 2],
    pub hub: [&'a [u8]; 2],
}

// ------------------------------------------------------------- the images ---

struct Program {
    path: String,
    data: Vec<u8>,
    image: Image,
}

/// A node's program: the image for slot A and the one for slot B.
struct Pair {
    /// The directory, for the person.
    place: String,
    slots: Vec<Program>,
}

/// Python's os.path.join, for a name that is no path of its own.
fn join(dir: &str, name: &str) -> String {
    if dir.is_empty() || dir.ends_with('/') {
        format!("{}{}", dir, name)
    } else {
        format!("{}/{}", dir, name)
    }
}

/// Python's os.path.dirname.
fn dirname(path: &str) -> &str {
    let head = &path[..path.rfind('/').map_or(0, |at| at + 1)];
    if head.bytes().all(|c| c == b'/') {
        head
    } else {
        head.trim_end_matches('/')
    }
}

/// A node's program as the Makefile left it, or as this program holds it.
fn load_pair(build: Option<&str>, kind: &str, inside: [&[u8]; 2]) -> Res<Pair> {
    let mut slots: Vec<Program> = Vec::new();
    for slot in 0..2 {
        let (path, data) = match build {
            Some(build) => {
                let name = format!("{}_{}.img", kind, ['a', 'b'][slot]);
                let path = join(&join(build, kind), &name);
                let data = std::fs::read(&path).or_else(|e| {
                    failure(format!(
                        "cannot read {}: {}. `make {}` builds it; \
                         --build names another build directory",
                        path,
                        io_text(&e),
                        kind
                    ))
                })?;
                (path, data)
            }
            None => (
                format!("the {}'s image for slot {} inside pianotool", kind, slot_name(slot)),
                inside[slot].to_vec(),
            ),
        };
        let image = image::parse_image(&data)
            .or_else(|e| failure(format!("{} is not a program image: {}", path, e)))?;
        let wanted = if kind == "hub" { image::KIND_HUB } else { image::KIND_TILE };
        if image.kind != wanted {
            return failure(format!(
                "{} holds a {} program, not the {}'s",
                path,
                image::kind_name(image.kind),
                kind
            ));
        }
        if image.slot != slot {
            return failure(format!("{} is linked for slot {}", path, slot_name(image.slot)));
        }
        slots.push(Program { path, data, image });
    }
    if slots[0].image.version != slots[1].image.version {
        return failure(format!(
            "{} is version {:04x} and {} is version {:04x}: not one build. `make {}` builds both",
            slots[0].path, slots[0].image.version, slots[1].path, slots[1].image.version, kind
        ));
    }
    let place = match build {
        Some(_) => dirname(&slots[0].path).to_string(),
        None => "pianotool".to_string(),
    };
    Ok(Pair { place, slots })
}

// ------------------------------------------------------------ the console ---

/// What a node says it runs: core/console.c, show_fw().
#[derive(Debug, Clone, PartialEq)]
struct Fw {
    slot: usize,
    state: String,
    version: u16,
    crc: u32,
    other: String,
    other_crc: Option<u32>,
    /// Where it wants a program's next bytes from, while it is sent one.
    at: Option<u64>,
    #[allow(dead_code)] // the script reads it and asks nothing of it either
    staged: bool,
}

struct Answer {
    status: String,
    at: Option<u64>,
    lines: Vec<String>,
}

/// A run of digits as a number; one that is too long is as far as numbers go.
fn big(digits: &str) -> u64 {
    digits.parse().unwrap_or(u64::MAX)
}

/// `(?:tile \d+|hub)`
fn node_word(s: &mut Scan) -> bool {
    if s.lit("tile ") {
        s.digits().is_some()
    } else {
        s.lit("hub")
    }
}

/// The script's FW_LINE, the whole line:
/// `(?:tile \d+|hub): runs ([ab]) (\w+) ([0-9a-f]{4}) ([0-9a-f]{8}), other
/// (\w+) ([0-9a-f]{8}|-)(?:, receiving at (\d+))?(, staged)?`
fn fw_line(text: &str) -> Option<Fw> {
    let mut s = Scan::new(text);
    if !(node_word(&mut s) && s.lit(": runs ")) {
        return None;
    }
    let slot = if s.one("ab")? == 'a' { 0 } else { 1 };
    if !s.lit(" ") {
        return None;
    }
    let state = s.word()?.to_string();
    if !s.lit(" ") {
        return None;
    }
    let version = u16::from_str_radix(s.hex(4)?, 16).ok()?;
    if !s.lit(" ") {
        return None;
    }
    let crc = u32::from_str_radix(s.hex(8)?, 16).ok()?;
    if !s.lit(", other ") {
        return None;
    }
    let other = s.word()?.to_string();
    if !s.lit(" ") {
        return None;
    }
    let other_crc = if s.lit("-") { None } else { Some(u32::from_str_radix(s.hex(8)?, 16).ok()?) };
    let at = if s.lit(", receiving at ") { Some(big(s.digits()?)) } else { None };
    let staged = s.lit(", staged");
    if !s.end() {
        return None;
    }
    Some(Fw { slot, state, version, crc, other, other_crc, at, staged })
}

fn parse_fw(lines: &[String]) -> Option<Fw> {
    lines.iter().find_map(|text| fw_line(text))
}

/// The script's SAID, the whole line: what a node made of a command, and
/// where it is if it says. `(?:tile (?:\d+|[0-9a-f]{8})|hub): (.+?)(?:, at (\d+))?`
fn said_line(text: &str) -> Option<(String, Option<u64>)> {
    let body = match text.strip_prefix("tile ") {
        Some(rest) => {
            let n = rest
                .bytes()
                .take_while(|c| c.is_ascii_digit() || (b'a'..=b'f').contains(c))
                .count();
            let all_digits = rest[..n].bytes().all(|c| c.is_ascii_digit());
            if !(n == 8 || (n >= 1 && all_digits)) {
                return None;
            }
            rest[n..].strip_prefix(": ")?
        }
        None => text.strip_prefix("hub: ")?,
    };
    if body.is_empty() {
        return None;
    }
    if let Some(at) = body.rfind(", at ") {
        let digits = &body[at + 5..];
        if at >= 1 && !digits.is_empty() && digits.bytes().all(|c| c.is_ascii_digit()) {
            return Some((body[..at].to_string(), Some(big(digits))));
        }
    }
    Some((body.to_string(), None))
}

/// The script's AT_LINE, the whole line: `(?:tile \d+|hub): at (\d+)`
fn at_line(text: &str) -> Option<u64> {
    let mut s = Scan::new(text);
    if !(node_word(&mut s) && s.lit(": at ")) {
        return None;
    }
    let at = big(s.digits()?);
    if s.end() {
        Some(at)
    } else {
        None
    }
}

/// The script's TILE_LINE, a line's beginning: `\d+ ([0-9a-f]{8}) `
fn tile_line(text: &str) -> Option<String> {
    let mut s = Scan::new(text);
    s.digits()?;
    if !s.lit(" ") {
        return None;
    }
    let id = s.hex(8)?;
    if s.lit(" ") {
        Some(id.to_string())
    } else {
        None
    }
}

/// `\d+ failed`, the whole text.
fn count_failed(text: &str) -> bool {
    let mut s = Scan::new(text);
    s.digits().is_some() && s.lit(" failed") && s.end()
}

/// One console command, and what the node it is for made of it: `ok`, or
/// the console's words for what went wrong. `at`: where the node wants a
/// program's next bytes from, if it said.
fn tell(hub: &mut Hub, command: &str) -> Res<Answer> {
    let lines = match hub.ask(command, ASK_WAIT) {
        Ok(lines) => lines,
        Err(Error::NoAnswer) => return failure("the hub's console stopped answering"),
        Err(Error::Hub(text, lines)) => {
            if text == "no such tile" {
                return Ok(Answer { status: "gone".to_string(), at: None, lines });
            }
            if text.starts_with("no such command") {
                return failure(OLD_HUB);
            }
            if count_failed(&text) {
                if let Some((status, at)) = lines.iter().find_map(|t| said_line(t)) {
                    return Ok(Answer { status, at, lines });
                }
            }
            let short = if command.chars().count() <= 40 {
                command.to_string()
            } else {
                format!("{}...", command.chars().take(37).collect::<String>())
            };
            let mut all = lines;
            all.push(text);
            return failure(format!("the hub answered `{}` with: {}", short, all.join("; ")));
        }
        Err(e) => return Err(e),
    };
    let at = lines.iter().filter_map(|t| at_line(t)).last();
    Ok(Answer { status: "ok".to_string(), at, lines })
}

/// `fw <node>`: (what it runs, "ok"), or (None, why it does not say).
/// A node that gives no answer is asked again for `wait` seconds.
fn what_runs(hub: &mut Hub, who: &str, wait: f64) -> Res<(Option<Fw>, String)> {
    let end = hub.now() + wait;
    loop {
        let a = tell(hub, &format!("fw {}", who))?;
        if a.status == "ok" {
            let fw = parse_fw(&a.lines);
            let status = if fw.is_some() { "ok" } else { "odd reply" };
            return Ok((fw, status.to_string()));
        }
        if a.status != "no answer" || hub.now() >= end {
            return Ok((None, a.status));
        }
        hub.sleep(0.25)?;
    }
}

/// The IDs of the tiles the hub knows.
fn list_tiles(hub: &mut Hub) -> Res<Vec<String>> {
    let lines = match hub.ask2("tiles") {
        Ok(lines) => lines,
        Err(Error::NoAnswer) => return failure("the hub's console stopped answering"),
        Err(Error::Hub(text, _)) => {
            return failure(format!("the hub answered `tiles` with: {}", text))
        }
        Err(e) => return Err(e),
    };
    Ok(lines.iter().filter_map(|t| tile_line(t)).collect())
}

/// list_tiles, with some patience: a hub that has only just got its power
/// is still finding its tiles, one ring of them after the other. The list
/// counts once it has stayed as it is for a second.
fn settled_tiles(hub: &mut Hub) -> Res<Vec<String>> {
    let began = hub.now();
    let mut same = began;
    let mut before: Option<Vec<String>> = None;
    loop {
        let tiles = list_tiles(hub)?;
        if before.as_ref() != Some(&tiles) {
            before = Some(tiles.clone());
            same = hub.now();
        } else if !tiles.is_empty() && hub.now() - same >= LIST_SAME {
            return Ok(tiles);
        }
        if hub.now() - began >= (if tiles.is_empty() { NOBODY_WAIT } else { LIST_WAIT }) {
            return Ok(tiles);
        }
        hub.sleep(0.25)?;
    }
}

/// The hub's serial port, which is another one once the hub has restarted.
struct Session<'a, 'o> {
    hub: Hub<'a>,
    opt: &'o Opt,
    is_open: bool,
    /// What a stop from here on leaves behind.
    phase: Phase,
}

#[derive(Clone, Copy, PartialEq)]
enum Phase {
    Look,
    Send,
    Restart,
    Confirm,
}

impl Session<'_, '_> {
    /// Open the port; the console's `version` line.
    fn open(&mut self) -> Res<String> {
        let name = match &self.opt.port {
            Some(name) if !name.is_empty() => name.clone(),
            _ => self.hub.w.find_hub()?,
        };
        self.hub.w.open(&name)?;
        self.is_open = true;
        self.hub.renew();
        match self.hub.wake() {
            // setting DTR on a port that went with the hub
            Err(Error::Os(text)) => {
                failure(format!("the hub's serial port has gone ({})", text))
            }
            other => other,
        }
    }

    fn close(&mut self) {
        if self.is_open {
            self.is_open = false;
            self.hub.w.close(); // if it went with the hub, so be it
        }
    }
}

// -------------------------------------------------------------- the nodes ---

#[derive(Clone, Copy, PartialEq)]
enum Todo {
    Unknown,
    Nothing,
    Confirm,
    Withdraw,
    Trial,
    Staged,
    Send,
}

/// What a node said after the restart.
enum Seen {
    Nothing,
    Fw(Fw),
    Word(String),
}

/// A tile or the hub.
struct Node<'p> {
    /// As the console calls it: a tile's ID, or hub.
    who: String,
    name: String,
    /// Its program for slot A and for slot B; None: not this run's
    /// business (--only).
    pair: Option<&'p Pair>,
    /// What it said it runs, before.
    fw: Option<Fw>,
    todo: Todo,
    /// The image it is to run.
    new: Option<&'p Program>,
    seen: Seen,
}

impl<'p> Node<'p> {
    fn new(who: String, pair: Option<&'p Pair>) -> Node<'p> {
        let name = if who == "hub" { "the hub".to_string() } else { format!("tile {}", who) };
        Node { who, name, pair, fw: None, todo: Todo::Unknown, new: None, seen: Seen::Nothing }
    }
}

/// What a node needs, from what it said it runs; and the image it is to
/// run, if that is another.
fn plan<'p>(fw: &Fw, pair: &'p Pair) -> (Todo, Option<&'p Program>) {
    let (here, there) = (&pair.slots[fw.slot], &pair.slots[1 - fw.slot]);
    if fw.crc == here.image.crc {
        if fw.state == "tried" {
            return (Todo::Confirm, None);
        }
        if fw.other == "new" {
            return (Todo::Withdraw, None);
        }
        return (Todo::Nothing, None);
    }
    if fw.state == "tried" {
        return (Todo::Trial, None);
    }
    if fw.other == "new" && fw.other_crc == Some(there.image.crc) {
        return (Todo::Staged, Some(there));
    }
    (Todo::Send, Some(there))
}

/// Ask a node what it runs, say it, and plan. False: the tile has gone.
fn look(hub: &mut Hub, node: &mut Node, left_out: &mut Vec<String>) -> Res<bool> {
    let Some(pair) = node.pair else { return Ok(true) };
    let name = node.name.clone();
    let (fw, status) = what_runs(hub, &node.who, LOOK_WAIT)?;
    let Some(fw) = fw else {
        if status == "does not know that" {
            let why = if node.who == "hub" { NO_SLOTS_HUB } else { NO_SLOTS_TILE };
            hub.say(&format!("{}: {}", name, why));
            left_out.push(name);
            return Ok(true);
        }
        if status == "gone" {
            hub.say(&format!("{}: was in the hub's list and has left it", name));
            left_out.push(name);
            return Ok(false);
        }
        return failure(format!(
            "{} does not say what it runs ({}). Nothing was changed.",
            name, status
        ));
    };
    let (todo, new) = plan(&fw, pair);
    node.todo = todo;
    node.new = new;

    let (slot, other) = (slot_name(fw.slot), slot_name(1 - fw.slot));
    let runs = format!("runs version {:04x} in slot {}", fw.version, slot);
    match (todo, new) {
        (Todo::Nothing, _) => hub.say(&format!("{}: {}, which is this build", name, runs)),
        (Todo::Confirm, _) => hub.say(&format!(
            "{}: is trying this build (version {:04x}, slot {}) \
             and was not confirmed yet",
            name, fw.version, slot
        )),
        (Todo::Withdraw, _) => hub.say(&format!(
            "{}: {}, which is this build; holds another program in slot {}\n    \
             that it would start at its next restart",
            name, runs, other
        )),
        (Todo::Trial, _) => hub.say(&format!(
            "{}: is trying a program that is not this build (version \
             {:04x}, slot {})",
            name, fw.version, slot
        )),
        (_, Some(program)) => {
            let new = format!("version {:04x}", program.image.version);
            if todo == Todo::Staged {
                hub.say(&format!(
                    "{}: {}; holds {} for slot {} already, not started yet",
                    name, runs, new, other
                ));
            } else if fw.other == "tried" && fw.other_crc == Some(program.image.crc) {
                hub.say(&format!(
                    "{}: {}; gets {} into slot {} again: it was started \
                     there before\n    and did not stay",
                    name, runs, new, other
                ));
            } else {
                hub.say(&format!("{}: {}; gets {} into slot {}", name, runs, new, other));
            }
        }
        (_, None) => {}
    }
    node.fw = Some(fw);
    Ok(true)
}

// ---------------------------------------------------------------- sending ---

/// Put node.new into the slot the node does not run from, and see that
/// the node holds it: whole, checked, and not started.
fn send(hub: &mut Hub, node: &Node) -> Res<()> {
    let Some(new) = node.new else { return Ok(()) };
    let (who, name) = (&node.who, &node.name);
    let (data, image) = (&new.data, &new.image);
    let total = data.len() as u64;
    hub.say(&format!(
        "sending {} version {:04x} for its slot {}: {} bytes",
        name,
        image.version,
        slot_name(image.slot),
        total
    ));

    // where the node wants the next bytes from; None: it must begin
    let mut at: Option<u64> = None;
    let (mut begins, mut silent, mut fails) = (0, 0, 0);
    let mut left = 3 * (total / CHUNK as u64) + 50; // commands: enough for three times over
    loop {
        let command = match at {
            None => {
                if begins == BEGIN_MAX {
                    return failure(format!(
                        "{} did not take its new program, begun {} times",
                        name, BEGIN_MAX
                    ));
                }
                begins += 1;
                format!("fw {} begin {}", who, total)
            }
            Some(at) if at < total => {
                let from = at as usize;
                let chunk = &data[from..(from + CHUNK).min(data.len())];
                format!("fw {} write {} {}", who, at, flash::hex(chunk))
            }
            Some(_) => format!("fw {} commit", who),
        };
        if left == 0 {
            return failure(format!(
                "{} keeps sending its new program back to an earlier place",
                name
            ));
        }
        left -= 1;

        let a = tell(hub, &command)?;
        if a.status == "ok" {
            silent = 0;
            fails = 0;
            match at {
                None => at = Some(0),
                Some(was) if was == total => break,
                Some(was) => match a.at {
                    Some(next) if was < next && next <= total && next % 4 == 0 => {
                        at = Some(next);
                        hub.progress(&format!("{}: {} of {} bytes", name, next, total));
                    }
                    other => {
                        return failure(format!(
                            "{} took the bytes at {} and wants to go on at {}",
                            name,
                            was,
                            other.map_or("None".to_string(), |n| n.to_string())
                        ))
                    }
                },
            }
            continue;
        }

        if a.status == "no answer" {
            // the hub asked five times. If the node did hear, saying it
            // again does no harm: it answers where it is
            silent += 1;
            if silent > SILENT_MAX {
                return failure(format!(
                    "{} stopped answering while it was sent its new program",
                    name
                ));
            }
            continue;
        }
        silent = 0;
        fails += 1;
        if fails > FAILS_MAX {
            return failure(format!(
                "{} does not take its new program: {}, {} times and more",
                name, a.status, FAILS_MAX
            ));
        }
        if a.status == "value not allowed"
            && at.is_some()
            && a.at.is_some_and(|n| n <= total && n % 4 == 0)
        {
            at = a.at; // it is somewhere else: an answer got lost
        } else if a.status == "failed" {
            // Its flash refused something. After an erase that failed the
            // node is where it was; after a write that failed, or an image
            // that did not pass the check at its end, it wants all of it
            // again. It says which.
            let (fw, _) = what_runs(hub, who, 0.0)?;
            at = fw.and_then(|fw| fw.at);
        } else if a.status == "gone" {
            return failure(format!(
                "{} left the hub's list while it was sent its new program",
                name
            ));
        } else {
            return failure(format!("{} refused its new program: {}", name, a.status));
        }
    }

    let (fw, status) = what_runs(hub, who, LOOK_WAIT)?;
    let why = match fw {
        Some(fw) if fw.other == "new" && fw.other_crc == Some(image.crc) => return Ok(()),
        Some(fw) => format!(
            "it runs from slot {}, and its other slot is {}",
            slot_name(fw.slot),
            fw.other
        ),
        None => status,
    };
    failure(format!("{} took its new program and does not hold it afterwards ({})", name, why))
}

/// The node holds a program that is not this build's and would start it
/// at its next restart. Beginning another in its place takes that away; a
/// slot with half a program is never started.
fn withdraw(hub: &mut Hub, node: &Node) -> Res<()> {
    let (Some(pair), Some(fw)) = (node.pair, &node.fw) else { return Ok(()) };
    let command = format!("fw {} begin {}", node.who, pair.slots[1 - fw.slot].image.length);
    let mut a = tell(hub, &command)?;
    for _ in 0..SILENT_MAX {
        if a.status != "no answer" {
            break;
        }
        a = tell(hub, &command)?;
    }
    if a.status != "ok" {
        return failure(format!(
            "{} did not give up the other program it holds: {}",
            node.name, a.status
        ));
    }
    hub.say(&format!("{}: the other program it held is gone", node.name));
    Ok(())
}

/// Tell a node on trial that its program stays, and see that it took
/// that. None, or what went wrong.
fn confirm(hub: &mut Hub, node: &Node, crc: u32) -> Res<Option<String>> {
    let mut status = String::new();
    for _ in 0..SILENT_MAX {
        status = tell(hub, &format!("fw {} confirm", node.who))?.status;
        if status != "no answer" {
            break;
        }
    }
    if status != "ok" {
        return Ok(Some(status));
    }
    let (fw, status) = what_runs(hub, &node.who, LOOK_WAIT)?;
    let Some(fw) = fw else {
        return Ok(Some(format!("it does not say what it runs now ({})", status)));
    };
    if fw.crc != crc {
        return Ok(Some("it has gone back to the program before".to_string()));
    }
    if fw.state != "good" {
        return Ok(Some(format!("its program is still marked {}", fw.state)));
    }
    Ok(None)
}

// ------------------------------------------------------------ the restart ---

/// The hub's serial port again after the hub restarted; its `version`
/// line. A new program that does not get as far as its console is replaced
/// by the old one after TRIAL, or after four seconds if it hangs: that long
/// is waited.
fn reopen(s: &mut Session, said: f64) -> Res<String> {
    let mut told = false;
    loop {
        let why = match s.open() {
            Ok(version) => return Ok(version),
            Err(e) => match e.failure() {
                Some(text) => text.split('\n').next().unwrap_or("").to_string(),
                None => return Err(e),
            },
        };
        s.close();
        if s.hub.now() - said >= HUB_BACK_WAIT {
            return failure(HUB_NOT_BACK.replace("{why}", &why));
        }
        if !told && s.hub.now() - said >= HUB_SLOW {
            s.hub.say(
                "the hub is not back yet. If its new program does not get as far as its\n\
                 console, the old one is started again within a minute: waiting for that",
            );
            told = true;
        }
        s.hub.progress("waiting for the hub");
        s.hub.sleep(0.5)?;
    }
}

/// Restart the hub, which holds a new program. When it was told.
///
/// The tiles restart with it, and nobody has to tell them: their power
/// comes through the hub's two switches, and those are off while the hub's
/// chip starts. A tile that holds a new program starts it then. (And one
/// that was on trial would be back in its old program: so the hub goes
/// first, never after the tiles.)
fn restart_hub(s: &mut Session, tiles: usize) -> Res<f64> {
    let with_it = match tiles {
        0 => "",
        1 => ", and the tile with it: its power comes through the hub",
        _ => ", and the tiles with it: their power comes through the hub",
    };
    s.hub.say(&format!("restarting the hub{}", with_it));
    let a = tell(&mut s.hub, "reboot hub")?;
    if a.status != "ok" {
        return failure(format!("the hub refused `reboot hub`: {}", a.status));
    }
    let said = s.hub.now();
    s.close(); // at once: held open, the port would keep its name,
    s.hub.sleep(RESTART_WAIT)?; // and the hub would come back under another
    let version = reopen(s, said)?;
    s.hub.say(&format!("the hub is back: {}", version));
    Ok(said)
}

/// Ask every tile what it runs, until each has said or BACK_WAIT is over.
fn poll(hub: &mut Hub, tiles: &mut [Node]) -> Res<()> {
    let end = hub.now() + BACK_WAIT;
    for t in tiles.iter_mut() {
        t.seen = Seen::Nothing;
    }
    let mut left: Vec<usize> = (0..tiles.len()).collect();
    loop {
        let mut still = Vec::new();
        for i in left {
            let a = tell(hub, &format!("fw {}", tiles[i].who))?;
            if a.status == "ok" {
                tiles[i].seen = match parse_fw(&a.lines) {
                    Some(fw) => Seen::Fw(fw),
                    None => Seen::Word("odd reply".to_string()),
                };
            } else if a.status == "does not know that" {
                tiles[i].seen = Seen::Word(a.status);
            } else {
                still.push(i); // not there yet
            }
        }
        left = still;
        if left.is_empty() || hub.now() >= end {
            return Ok(());
        }
        hub.progress(&format!(
            "waiting for {} tile{}",
            left.len(),
            if left.len() == 1 { "" } else { "s" }
        ));
        hub.sleep(0.25)?;
    }
}

const SAME_AS_BEFORE: &str = "still runs its old program: it did not restart";

/// What is wrong with a node after the restart, or None.
fn verdict(node: &Node) -> Option<String> {
    let seen = match &node.seen {
        Seen::Nothing => return Some("did not come back".to_string()),
        _ if node.new.is_none() => return None, // it got nothing; it only has to be there
        Seen::Word(word) => return Some(format!("does not say what it runs ({})", word)),
        Seen::Fw(fw) => fw,
    };
    if seen.crc == node.new?.image.crc {
        return None;
    }
    if seen.other == "new" {
        return Some(SAME_AS_BEFORE.to_string());
    }
    if seen.other == "tried" {
        return Some("started its new program and is back in the old one".to_string());
    }
    Some(format!(
        "runs neither its old program nor the new one (slot {}, version {:04x})",
        slot_name(seen.slot),
        seen.version
    ))
}

fn on_trial(node: &Node) -> bool {
    matches!(&node.seen, Seen::Fw(fw) if fw.state == "tried")
}

/// Every tile's verdict, once each has started what it holds. A tile
/// that still runs its old program with the new one waiting is told to
/// restart, and KICKS times again if it does not. Without a hub restart
/// before, that is every tile that got a program; after one, a tile that
/// kept its power when the hub's went.
fn settle(hub: &mut Hub, tiles: &mut [Node]) -> Res<()> {
    let mut wave = 0;
    loop {
        poll(hub, tiles)?;
        let late: Vec<&Node> = tiles
            .iter()
            .filter(|t| verdict(t).as_deref() == Some(SAME_AS_BEFORE))
            .collect();
        if late.is_empty() || wave > KICKS {
            return Ok(()); // told once, and KICKS times again
        }
        if wave == 0 && late.len() > 1 && !tiles.iter().any(on_trial) {
            hub.say("restarting the tiles");
            tell(hub, "reboot all")?; // not heard: told again, by name
        } else {
            // By name, also the first time, while some tile is on trial:
            // `reboot all` would restart that one too, and a program on
            // trial is not started twice.
            for t in late {
                hub.say(&if wave == 0 {
                    format!("restarting {}", t.name)
                } else {
                    format!("{} did not restart; telling it again", t.name)
                });
                // `busy`: a tile on trial takes no restart in its first
                // second, so it has just restarted after all
                tell(hub, &format!("reboot {}", t.who))?;
            }
        }
        hub.sleep(RESTART_WAIT)?;
        wave += 1;
    }
}

// ---------------------------------------------------------------- the run ---

fn count(n: usize, what: &str) -> String {
    format!("{} {}{}", n, what, if n == 1 { "" } else { "s" })
}

/// A Failure with more to say after it; anything else as it is.
fn with(e: Error, more: &str) -> Error {
    match e.failure() {
        Some(text) => Error::Failure(format!("{}\n{}", text, more)),
        None => e,
    }
}

/// The last line of a run that got to its end.
fn done(hub: &mut Hub, text: &str, left_out: &[String]) -> Res<()> {
    hub.say(text);
    if !left_out.is_empty() {
        return failure(format!(
            "not updated, for what it says above: {}",
            left_out.join(", ")
        ));
    }
    Ok(())
}

fn update(s: &mut Session, inside: &BuiltIn) -> Res<()> {
    let opt = s.opt;
    let build = opt.build.as_deref();
    let tile_pair = match opt.only.as_deref() {
        Some("hub") => None,
        _ => Some(load_pair(build, "tile", inside.tile)?),
    };
    let hub_pair = match opt.only.as_deref() {
        Some("tiles") => None,
        _ => Some(load_pair(build, "hub", inside.hub)?),
    };

    let version = s.open()?;
    s.hub.say(&format!("hub: {}", version));
    flash::wait_talking(&mut s.hub)?;
    for (kind, pair) in [("tile", &tile_pair), ("hub", &hub_pair)] {
        if let Some(pair) = pair {
            s.hub.say(&format!(
                "the {}'s program in {}: version {:04x}, {} bytes",
                kind, pair.place, pair.slots[0].image.version, pair.slots[0].image.length
            ));
        }
    }

    // -- who runs what
    let mut left_out: Vec<String> = Vec::new();
    let mut tiles: Vec<Node> = Vec::new();
    let ids = settled_tiles(&mut s.hub)?;
    if ids.is_empty() {
        s.hub.say("the hub sees no tiles");
    } else if tile_pair.is_none() {
        s.hub.say(&format!("the hub sees {}", count(ids.len(), "tile")));
    }
    for id in ids {
        let mut tile = Node::new(id, tile_pair.as_ref());
        if look(&mut s.hub, &mut tile, &mut left_out)? {
            tiles.push(tile);
        }
    }
    let mut hub = Node::new("hub".to_string(), hub_pair.as_ref());
    look(&mut s.hub, &mut hub, &mut left_out)?;

    if opt.check {
        return done(&mut s.hub, "--check: nothing was changed", &left_out);
    }
    let trying: Vec<&str> = tiles
        .iter()
        .chain(once(&hub))
        .filter(|n| n.todo == Todo::Trial)
        .map(|n| n.name.as_str())
        .collect();
    if !trying.is_empty() {
        return failure(format!(
            "{}{} trying a program that is not this build, and nobody confirmed it.\n\
             It goes back to the program before within a minute; run this again \
             then.\n(`fw <tile> confirm` on the hub's console would keep the program \
             on trial.)\nNothing was changed.",
            trying.join(", "),
            if trying.len() == 1 { " is" } else { " are" }
        ));
    }

    // -- what an earlier run left behind
    s.phase = Phase::Send;
    for node in tiles.iter().chain(once(&hub)) {
        match (node.todo, &node.fw) {
            (Todo::Confirm, Some(fw)) => {
                if let Some(why) = confirm(&mut s.hub, node, fw.crc)? {
                    return failure(format!(
                        "{} was trying this build and could not be \
                         confirmed: {}.\nRun this again.",
                        node.name, why
                    ));
                }
                s.hub.say(&format!("{}: confirmed", node.name));
            }
            (Todo::Withdraw, _) => withdraw(&mut s.hub, node)?,
            _ => {}
        }
    }

    // -- the new programs, into the slots that do not run
    if !tiles.iter().chain(once(&hub)).any(|n| n.new.is_some()) {
        let asked = tiles.iter().chain(once(&hub)).filter(|n| n.fw.is_some()).count();
        let who = match asked {
            0 => "",
            1 => ": it runs this build",
            _ => ": they all run this build",
        };
        return done(&mut s.hub, &format!("nothing to send{}", who), &left_out);
    }
    let sent = (|| -> Res<()> {
        for node in tiles.iter().chain(once(&hub)) {
            if node.new.is_some() && node.todo == Todo::Send {
                send(&mut s.hub, node)?;
            }
        }
        Ok(())
    })();
    sent.map_err(|e| with(e, NOT_RESTARTED))?;

    // -- the restart, and whether the new programs do
    s.phase = Phase::Restart;
    let restarted = (|| -> Res<()> {
        let mut said = s.hub.now(); // no trial began before this
        if hub.new.is_some() {
            said = restart_hub(s, tiles.len())?;
            let (fw, status) = what_runs(&mut s.hub, &hub.who, LOOK_WAIT)?;
            hub.seen = match fw {
                Some(fw) => Seen::Fw(fw),
                None => Seen::Word(status),
            };
            if let Some(why) = verdict(&hub) {
                return failure(format!("the hub {}", why));
            }
        }
        settle(&mut s.hub, &mut tiles)?;
        let wrong: Vec<String> = tiles
            .iter()
            .filter_map(|t| verdict(t).map(|why| format!("{} {}", t.name, why)))
            .collect();
        if !wrong.is_empty() {
            return failure(wrong.join("\n"));
        }
        if s.hub.now() - said > opt.confirm_by {
            return failure(format!(
                "the new programs run, but it took {:.0} s to see \
                 that: too close to the\nend of their trial to confirm them all in \
                 time",
                s.hub.now() - said
            ));
        }
        Ok(())
    })();
    restarted.map_err(|e| with(e, NOT_CONFIRMED))?;

    // -- they stay
    s.phase = Phase::Confirm;
    let mut wrong: Vec<String> = Vec::new();
    let confirmed = (|| -> Res<()> {
        for node in tiles.iter().chain(once(&hub)) {
            let Some(new) = node.new else { continue };
            if let Some(why) = confirm(&mut s.hub, node, new.image.crc)? {
                wrong.push(format!("{} could not be confirmed: {}", node.name, why));
            }
        }
        Ok(())
    })();
    if let Err(e) = confirmed {
        match e.failure() {
            Some(text) => wrong.push(text.to_string()),
            None => return Err(e),
        }
    }
    if !wrong.is_empty() {
        return failure(format!("{}\n{}", wrong.join("\n"), HALF_CONFIRMED));
    }
    s.phase = Phase::Look;
    let new_tiles = tiles.iter().filter(|t| t.new.is_some()).count();
    let mut parts = Vec::new();
    if let (true, Some(pair)) = (new_tiles > 0, &tile_pair) {
        parts.push(format!(
            "{} now run{} version {:04x}",
            count(new_tiles, "tile"),
            if new_tiles == 1 { "s" } else { "" },
            pair.slots[0].image.version
        ));
    }
    if let (true, Some(pair)) = (hub.new.is_some(), &hub_pair) {
        parts.push(format!("the hub now runs version {:04x}", pair.slots[0].image.version));
    }
    done(&mut s.hub, &format!("done: {}", parts.join(" and ")), &left_out)
}

pub const USAGE: &str = "\
[-h] [--build DIR] [--only {tiles,hub}] [--port PORT]
       [--check] [-v]";

pub const HELP: &str = "\
Give every tile and the hub a new program, through the hub.

options:
  -h, --help          show this help message and exit
  --build DIR         the images from files, not the ones inside this
                      program: DIR/tile/tile_a.img and tile_b.img,
                      DIR/hub/hub_a.img and hub_b.img, where `make tile hub`
                      puts them (firmware/build)
  --only {tiles,hub}  update the tiles and not the hub, or the hub and not the
                      tiles
  --port PORT         the hub's serial port (default: found by its USB ID)
  --check             say what every node runs and what it would get, and
                      change nothing
  -v, --verbose       show every console line

firmware/tools/update.py, which this is a port of, says at its top what is
done, step by step, and what has not been tried.";

pub fn parse(argv: &[String]) -> Result<Opt, ArgError> {
    let mut opt = Opt {
        build: None,
        only: None,
        port: None,
        check: false,
        verbose: false,
        confirm_by: CONFIRM_BY,
    };
    let mut args = Args::new(argv);
    while let Some(arg) = args.next()? {
        match arg {
            Arg::Positional(word) => return Err(unknown(&word)),
            Arg::Option(name) => match name.as_str() {
                "--build" => opt.build = Some(args.value("--build")?),
                "--only" => opt.only = Some(args.choice("--only", &["tiles", "hub"])?),
                "--port" => opt.port = Some(args.value("--port")?),
                "--check" => opt.check = true,
                "-v" | "--verbose" => opt.verbose = true,
                _ => return Err(unknown(&name)),
            },
        }
    }
    Ok(opt)
}

/// The whole run; the exit code.
pub fn run(w: &mut dyn World, opt: &Opt, inside: &BuiltIn) -> i32 {
    let mut s = Session { hub: Hub::new(w, opt.verbose), opt, is_open: false, phase: Phase::Look };
    let result = update(&mut s, inside);
    s.close();
    let phase = s.phase;
    match result {
        Ok(()) => 0,
        Err(Error::Stop) => {
            w.say(&match phase {
                Phase::Look => "stopped".to_string(),
                Phase::Send => format!("stopped\n{}", NOT_RESTARTED),
                Phase::Restart => format!("stopped\n{}", ON_TRIAL),
                Phase::Confirm => format!("stopped\n{}", HALF_CONFIRMED),
            });
            130
        }
        // a port that went, and the like: the script has no words for
        // these, flash.rs has
        other => flash::ending(w, other),
    }
}
