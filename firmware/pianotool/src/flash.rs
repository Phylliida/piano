//! Flash the tile on the hub's cable through the hub, or a whole keyboard
//! of tiles that have no program yet: a port of tools/flash_tile.py, whose
//! top says what is done, step by step, and what has never been tried.
//! The messages are that script's, word for word, and so are the waits.

use std::collections::HashSet;

use crate::args::{unknown, Arg, ArgError, Args};
use crate::hub::{Hub, Tile};
use crate::image::{self, Image};
use crate::world::{failure, io_text, said, Error, Res, Scan, World};

pub const FLASH_BASE: u32 = 0x0800_0000;
pub const SECTOR: usize = 2048; // AT32F405xC: 128 sectors of 2 KB
pub const RECORD_BASE: u32 = 0x0803_F800; // the last sector: settings and calibration
pub const RECORD_SECTOR: usize = (RECORD_BASE - FLASH_BASE) as usize / SECTOR;
pub const RAM_BASE: u32 = 0x2000_0000;
pub const RAM_END: u32 = 0x2001_9800; // 102 KB
pub const BLOCK: usize = 256; // the most one Read or Write Memory carries
pub const PROBE: usize = 16; // read at either end of a sector nothing was written to

/// The chip's ID as the reference manual has it (DEBUG_IDCODE).
pub const CHIPS: [(u32, &str); 2] =
    [(0x7005_3240, "AT32F405RCT7"), (0x7005_3242, "AT32F405RCT7-7")];

pub const HUB_MARK: &[u8] = b"piano hub, firmware"; // text only the hub's program contains

// PM0005: every command is its code and the code's complement; the ROM
// answers ACK or NACK. Its "Set ISP" (0xFA), which six older series want
// first, is not sent: this chip is not one of them.
pub const SYNC: u8 = crate::hub::SYNC;
pub const ACK: u8 = 0x79;
pub const NACK: u8 = 0x1F;
// Its Reset Device (0xD4) is not sent either: a tile that is in its ROM has
// BOOT0 high, and a reset would only start the ROM again.
const GET_VERSION: u8 = 0x01;
const GET_ID: u8 = 0x02;
const READ_MEMORY: u8 = 0x11;
const JUMP: u8 = 0x21;
const WRITE_MEMORY: u8 = 0x31;
const ERASE: u8 = 0x44;

// Times on the hub's side, in seconds (firmware/core/proto.h, hub/main.c).
const ROM_START: f64 = 0.6; // the tile restarts 250 ms after the command; PM0007
                            // asks for 200 ms more before the first byte
const SYNC_WAIT: f64 = 0.3;
const SYNC_TRIES: usize = 3;
const QUIET_LEAD: f64 = 0.05; // the hub itself falls silent 20 ms after it takes `quiet`
const QUIET_MAX: f64 = 67.0; // the longest quiet there is, and a little
const NOBODY_WAIT: f64 = 2.0; // a hub that has only just got its power hears its tile
const BACK_WAIT: f64 = 8.0; // link up, place in the tree, first INFO
const HEARD_SLACK: f64 = 0.1; // a console answer on its way through USB
const INFO_WAIT: f64 = 2.5; // a tile sends an INFO every second; one may get lost

// --blank (firmware/core/hub.h, clone.h, proto.h).
const CYCLE_WAIT: f64 = 12.0; // `power cycle`: up to 2.5 s before, the cut, 3 s for the power to be back
const CALL_WAIT: f64 = 1.5; // a tile that runs answers a call within half a second
const START_WAIT: f64 = 4.0; // ... and one just programmed restarts first: 0.3 s
const CLONE_POLL: f64 = 0.2;
const CLONE_MAX: f64 = 60.0; // a clone takes about 7 s; its longest single wait is 3 s
const ROUNDS_MAX: usize = 32;

pub struct Opt {
    /// The file's name, as the messages have it.
    pub image: String,
    pub port: Option<String>,
    pub check: bool,
    pub blank: bool,
    pub cut_ms: Option<i64>,
    pub rom: bool,
    pub baud: u32,
    pub orientation: String,
    pub quiet_ms: Option<i64>,
    pub go: String,
    pub verify: bool,
    pub any_chip: bool,
    /// The file is a plain program for the start of flash, and no factory file.
    pub raw: bool,
    pub verbose: bool,
}

pub fn xor(data: &[u8]) -> u8 {
    data.iter().fold(0, |x, b| x ^ b)
}

pub fn hex(data: &[u8]) -> String {
    data.iter().map(|b| format!("{:02x}", b)).collect()
}

fn contains(data: &[u8], piece: &[u8]) -> bool {
    data.windows(piece.len()).any(|w| w == piece)
}

// ------------------------------------------------------------ the program ---

pub fn read_file(path: &str) -> Res<Vec<u8>> {
    std::fs::read(path).or_else(|e| failure(format!("cannot read {}: {}", path, io_text(&e))))
}

/// The file to flash, checked: a tile's factory file, all of it. With
/// `raw`, a plain program for the start of flash instead, padded to whole
/// words.
pub fn check_image(path: &str, mut data: Vec<u8>, raw: bool) -> Res<Vec<u8>> {
    let room = (RECORD_BASE - FLASH_BASE) as usize;
    if data.starts_with(b"\x7fELF") {
        return failure(format!("{} is an ELF file; the ROM takes the plain binary (.bin)", path));
    }
    if data.starts_with(b":") {
        return failure(format!(
            "{} looks like an Intel HEX file; the ROM takes the plain binary (.bin)",
            path
        ));
    }
    if data.len() < 8 {
        return failure(format!("{} is too short to be a program", path));
    }
    if data.len() > room {
        return failure(format!(
            "{} is {} bytes; a tile's program has room for {} (the last sector is the tile's \
             settings)",
            path,
            data.len(),
            room
        ));
    }
    if image::header(&data).is_some() {
        return failure(format!(
            "{} is a program for one of the two slots behind the bootloader.\n\
             A running tile gets those through the hub: tools/update.py. What this\n\
             script flashes is the factory file, build/tile/tile_factory.bin",
            path
        ));
    }
    if data.len() == image::FACTORY_LEN {
        let program = match image::parse_factory(&data) {
            Ok(program) => program,
            Err(e) => {
                return failure(format!(
                    "{} has the size of a factory file and is not a whole one: {}",
                    path, e
                ))
            }
        };
        if program.kind != image::KIND_TILE {
            return failure(format!(
                "{} is the {}'s factory file, not a tile's",
                path,
                image::kind_name(program.kind)
            ));
        }
        if raw {
            return failure(format!("{} is a factory file: it is flashed without --raw", path));
        }
        return Ok(data);
    }
    if data.len() > image::BOOT_LEN && image::header(&data[image::BOOT_LEN..]).is_some() {
        if data.len() > image::FACTORY_LEN {
            return failure(format!(
                "{} begins as a factory file does and has {} bytes; a factory file has {}",
                path,
                data.len(),
                image::FACTORY_LEN
            ));
        }
        // A slot's program where a factory file has it, and the file is not
        // as long as one: its bootloader would start a program that ends early.
        return failure(format!(
            "{} is the first {} bytes of a factory file, and a factory file has {}:\n\
             it was cut off on its way here, or its blank end was taken away. All of it is\n\
             what is flashed.",
            path,
            data.len(),
            image::FACTORY_LEN
        ));
    }
    let (stack, start) = (image::le32(&data, 0), image::le32(&data, 4));
    if !(RAM_BASE < stack && stack <= RAM_END && stack % 4 == 0) {
        return failure(format!(
            "{} is not a program for this chip: its first word, the stack pointer, is \
             0x{:08x}, which is not in RAM",
            path, stack
        ));
    }
    let (base, at) = (FLASH_BASE as u64, start as u64);
    if !(start & 1 != 0 && base + 8 <= at - 1 && at - 1 < base + data.len() as u64) {
        return failure(format!(
            "{} is not a program linked for 0x{:08x}: its start address is 0x{:08x}",
            path, FLASH_BASE, start
        ));
    }
    if contains(&data, HUB_MARK) {
        return failure(format!("{} is the hub's program, not a tile's", path));
    }
    if !raw {
        return failure(format!(
            "{} is not a factory file: it has {} bytes, and a factory file has {}.\n\
             A plain program for the start of flash, with no bootloader in front of it, is\n\
             flashed with --raw.",
            path,
            data.len(),
            image::FACTORY_LEN
        ));
    }
    while data.len() % 4 != 0 {
        data.push(0xFF);
    }
    Ok(data)
}

/// The program in a factory file; None for a plain program.
pub fn factory_program(image: &[u8]) -> Option<Image> {
    if image.len() != image::FACTORY_LEN {
        return None;
    }
    // check_image has parsed it once already
    image::parse_factory(image).ok()
}

pub struct Plan<'a> {
    pub sectors: usize,
    /// The blocks that are written: where, and the bytes.
    pub writes: Vec<(usize, &'a [u8])>,
    /// The pieces that are read back: where, and how many bytes.
    pub reads: Vec<(usize, usize)>,
}

/// How `image` gets into the flash: how many sectors are erased, the
/// blocks that are written, and the pieces that are read back.
///
/// A factory file is mostly 0xFF: it covers the whole chip so that all of
/// it is erased. A blank block is not written. Of a sector that nothing is
/// written to, the two ends are read back: a program left there begins at
/// a sector's first byte, and a slot's trailer is its last sector's end.
pub fn plan(image: &[u8]) -> Plan<'_> {
    let sectors = image.len().div_ceil(SECTOR);
    let writes: Vec<(usize, &[u8])> = (0..image.len())
        .step_by(BLOCK)
        .map(|at| (at, &image[at..image.len().min(at + BLOCK)]))
        .filter(|(_, data)| !image::is_blank(data))
        .collect();
    let busy: HashSet<usize> = writes.iter().map(|(at, _)| at / SECTOR).collect();
    let mut reads = Vec::new();
    for s in 0..sectors {
        let (a, b) = (s * SECTOR, image.len().min((s + 1) * SECTOR));
        if busy.contains(&s) {
            reads.extend((a..b).step_by(BLOCK).map(|at| (at, BLOCK.min(b - at))));
        } else if b - a <= 2 * PROBE {
            reads.push((a, b - a));
        } else {
            reads.push((a, PROBE));
            reads.push((b - PROBE, PROBE));
        }
    }
    Plan { sectors, writes, reads }
}

/// A sum as Python 3.12 adds floats up (Neumaier's), so that a time worked
/// out here is the script's to the last bit.
fn fsum(items: impl Iterator<Item = f64>) -> f64 {
    let (mut sum, mut c) = (0.0f64, 0.0f64);
    for x in items {
        let t = sum + x;
        if sum.abs() >= x.abs() {
            c += (sum - t) + x;
        } else {
            c += (x - t) + sum;
        }
        sum = t;
    }
    if c != 0.0 && c.is_finite() {
        sum + c
    } else {
        sum
    }
}

/// A guess at how long erasing, writing and reading back take, in
/// seconds: the bytes on the wire, and a few USB round trips per block.
pub fn flash_time(image: &[u8], baud: u32) -> f64 {
    let p = plan(image);
    let wire = |n: usize| (n + 10) as f64 * 11.0 / baud as f64;
    1.0 + p.sectors as f64 * 0.03
        + fsum(p.writes.iter().map(|(_, data)| wire(data.len()) + 0.030))
        + fsum(p.reads.iter().map(|&(_, n)| wire(n) + 0.015))
}

// ----------------------------------------------------- the ROM bootloader ---

/// The chip's ROM bootloader, through the bridge (PM0005).
pub struct Rom {
    pub baud: u32,
}

impl Rom {
    /// How long an answer may take after `sent` bytes went out.
    fn wait(&self, sent: usize) -> f64 {
        1.0 + 2.0 * sent as f64 * 11.0 / self.baud as f64
    }

    fn ack(&self, hub: &mut Hub, what: &str, wait: Option<f64>, first: bool) -> Res<()> {
        let end = hub.now() + wait.unwrap_or_else(|| self.wait(0));
        let b = match hub.take(1, end) {
            Ok(got) => got[0],
            Err(Error::NoAnswer) => {
                return failure(format!("the ROM bootloader stopped answering ({})", what))
            }
            Err(e) => return Err(e),
        };
        if b == NACK {
            return Err(Error::Refused(format!("the ROM bootloader refused: {}", what), first));
        }
        if b != ACK {
            return failure(format!(
                "the ROM bootloader answered 0x{:02x} where 0x{:02x} or 0x{:02x} belongs ({})",
                b, ACK, NACK, what
            ));
        }
        Ok(())
    }

    fn take(&self, hub: &mut Hub, n: usize, what: &str) -> Res<Vec<u8>> {
        let end = hub.now() + self.wait(n);
        match hub.take(n, end) {
            Err(Error::NoAnswer) => {
                failure(format!("the ROM bootloader stopped answering ({})", what))
            }
            other => other,
        }
    }

    fn command(&self, hub: &mut Hub, code: u8, what: &str) -> Res<()> {
        let stale = hub.forget()?;
        if !stale.is_empty() {
            hub.detail(&format!(
                "rom: {} bytes nobody asked for: {}",
                stale.len(),
                hex(&stale[..stale.len().min(16)])
            ));
        }
        hub.detail(&format!("rom: {}", what));
        hub.send(&[code, code ^ 0xFF])?;
        self.ack(hub, what, None, true)
    }

    fn address(&self, hub: &mut Hub, address: u32, what: &str) -> Res<()> {
        let mut raw = address.to_be_bytes().to_vec();
        raw.push(xor(&raw));
        hub.send(&raw)?;
        self.ack(hub, what, None, false)
    }

    /// Send 0x7F until the ROM answers. One ACK: it has measured the
    /// speed. One NACK: it had the speed already and took two 0x7F for a
    /// bad command. Anything else is noise, such as a tile's own program
    /// talking at another speed.
    pub fn sync(&self, hub: &mut Hub) -> Res<bool> {
        for _ in 0..SYNC_TRIES {
            hub.forget()?;
            hub.send(&[SYNC])?;
            let end = hub.now() + SYNC_WAIT;
            let mut got = match hub.take(1, end) {
                Ok(got) => got,
                Err(Error::NoAnswer) => continue,
                Err(e) => return Err(e),
            };
            got.extend(hub.settle(0.03)?);
            if got == [ACK] || got == [NACK] {
                return Ok(true);
            }
            hub.detail(&format!(
                "rom: noise where an answer belongs: {}",
                hex(&got[..got.len().min(16)])
            ));
        }
        Ok(false)
    }

    /// (protocol version, the bootloader's version code).
    pub fn version(&self, hub: &mut Hub) -> Res<(u8, u16)> {
        self.command(hub, GET_VERSION, "Get Version")?;
        let raw = self.take(hub, 3, "Get Version")?;
        self.ack(hub, "Get Version", None, false)?;
        Ok((raw[0], (raw[1] as u16) << 8 | raw[2] as u16))
    }

    /// The five ID bytes as they come.
    pub fn chip(&self, hub: &mut Hub) -> Res<Vec<u8>> {
        self.command(hub, GET_ID, "Get Device ID")?;
        let n = self.take(hub, 1, "Get Device ID")?[0] as usize + 1;
        let raw = self.take(hub, n, "Get Device ID")?;
        self.ack(hub, "Get Device ID", None, false)?;
        Ok(raw)
    }

    pub fn read(&self, hub: &mut Hub, address: u32, n: usize) -> Res<Vec<u8>> {
        let what = format!("reading {} bytes at 0x{:08x}", n, address);
        self.command(hub, READ_MEMORY, &what)?;
        self.address(hub, address, &what)?;
        hub.send(&[(n - 1) as u8, (n - 1) as u8 ^ 0xFF])?;
        self.ack(hub, &what, None, false)?;
        self.take(hub, n, &what)
    }

    pub fn write(&self, hub: &mut Hub, address: u32, data: &[u8]) -> Res<()> {
        assert!(
            (1..=BLOCK).contains(&data.len())
                && FLASH_BASE <= address
                && address as usize + data.len() <= RECORD_BASE as usize,
            "a write of {} bytes at 0x{:08x}",
            data.len(),
            address
        );
        let what = format!("writing {} bytes at 0x{:08x}", data.len(), address);
        self.command(hub, WRITE_MEMORY, &what)?;
        self.address(hub, address, &what)?;
        let mut body = vec![(data.len() - 1) as u8];
        body.extend_from_slice(data);
        body.push(xor(&body));
        hub.send(&body)?;
        self.ack(hub, &what, Some(self.wait(body.len() - 1) + 1.0), false)
    }

    /// One 2 KB sector. Never the last one, never all of them.
    pub fn erase(&self, hub: &mut Hub, sector: usize) -> Res<()> {
        assert!(sector < RECORD_SECTOR, "an erase of sector {}", sector);
        let what = format!("erasing sector {}", sector);
        self.command(hub, ERASE, &what)?;
        let mut body = vec![0, 0, (sector >> 8) as u8, sector as u8]; // one sector (count - 1), its index
        body.push(xor(&body));
        hub.send(&body)?;
        self.ack(hub, &what, Some(3.0), false)
    }

    /// Start what is in the flash at `address`. On a tile that is the
    /// bootloader, which finds BOOT0 high, pulls it low and restarts the
    /// chip: the one way out of the ROM that needs no power cut.
    pub fn jump(&self, hub: &mut Hub, address: u32) -> Res<()> {
        let what = format!("jumping to 0x{:08x}", address);
        self.command(hub, JUMP, &what)?;
        self.address(hub, address, &what)
    }
}

// ---------------------------------------------------------------- the hub ---

/// Wait for a `quiet` to end that an earlier command began, a run of this
/// that was cut off for one. While it lasts the hub hears no tile and
/// takes no command for one.
pub fn wait_talking(hub: &mut Hub) -> Res<()> {
    let end = hub.now() + QUIET_MAX;
    let mut waited = false;
    while hub.is_quiet()? {
        if hub.now() >= end {
            return failure(format!(
                "the cables stay quiet: the hub has refused commands for its tiles \
                 for {:.0} s, longer than any `quiet` lasts",
                QUIET_MAX
            ));
        }
        if !waited {
            hub.say(
                "the cables are quiet from an earlier command; waiting for that to end \
                 (a minute at most)",
            );
            waited = true;
        }
        hub.progress("waiting for the quiet to end");
        hub.sleep(0.5)?;
    }
    Ok(())
}

/// find_tile, with some patience: a hub that has only just got its power,
/// or come out of a quiet, has not heard its tile yet; and a tile that has
/// only just appeared has not told the hub about itself.
fn settled_tile(hub: &mut Hub) -> Res<Option<Tile>> {
    let wait = 3.0;
    let began = hub.now();
    loop {
        let tile = hub.find_tile()?;
        if let Some(t) = &tile {
            if t.firmware.is_some() && t.port.is_some() {
                return Ok(tile);
            }
        }
        if hub.now() - began >= (if tile.is_some() { wait } else { NOBODY_WAIT }) {
            return Ok(tile);
        }
        hub.sleep(0.25)?;
    }
}

/// `bootloader`: the tile restarts into its ROM, everybody else is quiet.
fn to_rom(hub: &mut Hub, tile: &Tile, quiet_ms: i64) -> Res<f64> {
    match hub.ask(&format!("bootloader {} {}", tile.id, quiet_ms), 4.0) {
        Ok(_) => {}
        Err(Error::Hub(text, mut lines)) => {
            lines.push(text);
            return failure(format!(
                "the hub could not send the tile into its ROM bootloader: {}\n\
                 Nothing was changed. (--rom is for a tile that has to be put there \
                 by hand.)",
                lines.join("; ")
            ));
        }
        Err(Error::NoAnswer) => return failure("the hub did not answer `bootloader`"),
        Err(e) => return Err(e),
    }
    let quiet_end = hub.now() + quiet_ms as f64 / 1000.0;
    hub.say(&format!(
        "the tile restarts into its ROM bootloader; the cables are quiet for {:.1} s",
        quiet_ms as f64 / 1000.0
    ));
    hub.sleep(ROM_START)?;
    Ok(quiet_end)
}

fn by_hand_text(seconds: f64) -> String {
    format!(
        "\
The tile has to be put into its ROM bootloader by hand: hold its BOOT0 pad
at 3.3 V (the pad beside it) and restart the tile, by touching its reset pad
to ground for a moment or by plugging its cable in again; then let go of
BOOT0. The hub has to be silent while that happens, and it can promise
silence for {:.0} s at a time.
(A tile that is in its ROM bootloader already needs nothing done.)
Press Enter when you are ready to do it: ",
        seconds
    )
}

fn by_hand_now_text(seconds: f64) -> String {
    format!(
        "\
The cables are quiet for {:.0} s. Restart the tile into its ROM bootloader
now, then press Enter: ",
        seconds
    )
}

/// `quiet`: the hub and every tile keep off the cables. When that ends.
fn keep_quiet(hub: &mut Hub, quiet_ms: i64) -> Res<f64> {
    let end = hub.now() + QUIET_MAX;
    loop {
        match hub.ask2(&format!("quiet {}", quiet_ms)) {
            Ok(_) => break,
            Err(Error::Hub(text, _)) => {
                // one quiet has to end before the next can begin
                if text != "the cable is quiet" || hub.now() >= end {
                    return failure(format!("the hub refused `quiet`: {}", text));
                }
            }
            Err(Error::NoAnswer) => return failure("the hub did not answer `quiet`"),
            Err(e) => return Err(e),
        }
        hub.sleep(0.5)?;
    }
    let quiet_end = hub.now() + quiet_ms as f64 / 1000.0;
    hub.sleep(QUIET_LEAD)?; // only now is the hub silent itself
    Ok(quiet_end)
}

/// --rom: silence first, then somebody restarts the tile into its ROM.
/// The ROM takes the first byte it hears for its speed measurement, and
/// the hub's own talk is at another speed.
fn by_hand(hub: &mut Hub, quiet_ms: i64) -> Res<f64> {
    let seconds = quiet_ms as f64 / 1000.0;
    let asked = (|| -> Res<f64> {
        hub.w.prompt(&by_hand_text(seconds))?;
        loop {
            let quiet_end = keep_quiet(hub, quiet_ms)?;
            hub.w.prompt(&by_hand_now_text(seconds))?;
            let left = quiet_end - hub.now();
            if left >= 4.0 {
                return Ok(quiet_end);
            }
            hub.say(
                "That took too long: the quiet is over, or nearly, and the hub speaks \
                 on the cable again. Once more.",
            );
            hub.sleep(left.max(0.0) + 0.3)?;
        }
    })();
    match asked {
        Err(Error::Eof) => failure("--rom needs somebody at the keyboard"),
        other => other,
    }
}

const NO_ROM: &str = "\
the tile's ROM bootloader does not answer{ways}.
What would explain it:
  - the tile did not get into its ROM bootloader (the jump from the tile's program
    has never been tried on hardware; --blank and --rom are the ways round it);
  - the ROM heard something else before the script's first byte, and took it for
    the byte it measures the speed by;
  - the ROM took another of its interfaces for the one in use: a receive pin that
    floats looks like a byte, which Artery's FAQ0122 warns about.";

fn bridge_ways(opt: &Opt) -> Vec<&str> {
    if opt.orientation == "auto" {
        vec!["straight", "swapped"]
    } else {
        vec![opt.orientation.as_str()]
    }
}

/// Bridge, one way round and then the other, until a ROM answers: that
/// ROM, with the bridge left on, or None with the bridge off.
fn find_rom(hub: &mut Hub, opt: &Opt) -> Res<Option<Rom>> {
    for way in bridge_ways(opt) {
        hub.bridge(opt.baud, way)?;
        let rom = Rom { baud: opt.baud };
        if rom.sync(hub)? {
            match rom.version(hub) {
                Ok((protocol, code)) => {
                    hub.say(&format!(
                        "the ROM bootloader answers (bridge {}, {} baud): \
                         protocol 0x{:02x}, version 0x{:04x}",
                        way, opt.baud, protocol, code
                    ));
                    return Ok(Some(rom));
                }
                Err(e) => match e.failure() {
                    Some(text) => hub.detail(&format!("bridge {}: {}", way, text)),
                    None => return Err(e),
                },
            }
        } else {
            hub.detail(&format!("bridge {}: no answer", way));
        }
        hub.unbridge()?;
    }
    Ok(None)
}

/// find_rom, for a tile that was sent into its ROM: it has to answer.
fn connect(hub: &mut Hub, opt: &Opt) -> Res<Rom> {
    if let Some(rom) = find_rom(hub, opt)? {
        return Ok(rom);
    }
    let ways = bridge_ways(opt);
    let tried = if ways.len() > 1 {
        ", with the bridge straight or swapped".to_string()
    } else {
        format!(" (bridge {})", ways[0])
    };
    failure(NO_ROM.replace("{ways}", &tried))
}

/// (ID, name or None, a note) from Get Device ID's bytes. PM0005 has them
/// in the order 15..8, 7..0, 31..24, 23..16, then a project ID.
pub fn which_chip(raw: &[u8]) -> (u32, Option<&'static str>, &'static str) {
    if raw.len() < 4 {
        return (0, None, "");
    }
    let name = |id: u32| CHIPS.iter().find(|(known, _)| *known == id).map(|(_, name)| *name);
    let stated = (raw[2] as u32) << 24 | (raw[3] as u32) << 16 | (raw[0] as u32) << 8 | raw[1] as u32;
    if let Some(n) = name(stated) {
        return (stated, Some(n), "");
    }
    let four = [raw[0], raw[1], raw[2], raw[3]];
    for other in [u32::from_be_bytes(four), u32::from_le_bytes(four)] {
        if let Some(n) = name(other) {
            return (other, Some(n), " (the bytes came in another order than PM0005 says)");
        }
    }
    (stated, None, "")
}

/// Is this the chip the program is for, and may its flash be read?
fn identify(rom: &Rom, hub: &mut Hub, opt: &Opt) -> Res<()> {
    let raw = rom.chip(hub)?;
    let (chip, name, note) = which_chip(&raw);
    if let Some(name) = name {
        hub.say(&format!("chip: {} (0x{:08x}){}", name, chip, note));
    } else if opt.any_chip {
        hub.say(&format!("chip: unknown, ID bytes {}; going on (--any-chip)", hex(&raw)));
    } else {
        let known: Vec<String> =
            CHIPS.iter().map(|(id, name)| format!("{} 0x{:08x}", name, id)).collect();
        return failure(format!(
            "this is not the chip the program is for: Get Device ID gave {}\n\
             (0x{:08x} in PM0005's byte order); a tile's chip is\n{}. \
             --any-chip goes on all the same.",
            hex(&raw),
            chip,
            known.join(", ")
        ));
    }
    match rom.read(hub, FLASH_BASE, 4) {
        Err(Error::Refused(_, true)) => failure(
            "the chip's access protection is on: its ROM bootloader refuses to read the\n\
             flash, and will refuse to erase and write it. Taking the protection off erases\n\
             the whole chip, the tile's settings with it; this script does not do that\n\
             (Artery's ICP and ISP programmers do).",
        ),
        Err(e) => Err(e),
        Ok(_) => Ok(()),
    }
}

/// Erase what the file covers, write it, read it back.
fn write_program(rom: &Rom, hub: &mut Hub, image: &[u8], opt: &Opt) -> Res<()> {
    let p = plan(image);
    let mut began = hub.now();
    for s in 0..p.sectors {
        hub.progress(&format!("erasing sector {} of {}", s + 1, p.sectors));
        rom.erase(hub, s)?;
    }
    let took = hub.now() - began;
    hub.say(&format!(
        "erased {} sectors, 0x{:08x} to 0x{:08x} ({:.1} s)",
        p.sectors,
        FLASH_BASE,
        FLASH_BASE as usize + p.sectors * SECTOR - 1,
        took
    ));

    began = hub.now();
    let total: usize = p.writes.iter().map(|(_, data)| data.len()).sum();
    let mut done = 0;
    for (at, data) in &p.writes {
        hub.progress(&format!("writing {} of {} bytes", done, total));
        rom.write(hub, FLASH_BASE + *at as u32, data)?;
        done += data.len();
    }
    let blank = image.len() - total;
    let took = hub.now() - began;
    hub.say(&format!(
        "wrote {} bytes{} ({:.1} s)",
        total,
        if blank != 0 { format!("; the other {} are blank", blank) } else { String::new() },
        took
    ));

    if !opt.verify {
        hub.say("not read back (--no-verify)");
        return Ok(());
    }
    // Only now, when every block is written: a ROM that erased more than it
    // was asked to would show here and not block by block.
    began = hub.now();
    for (i, &(at, n)) in p.reads.iter().enumerate() {
        hub.progress(&format!("reading back, piece {} of {}", i + 1, p.reads.len()));
        let want = &image[at..at + n];
        let got = rom.read(hub, FLASH_BASE + at as u32, n)?;
        if got != want {
            let i = (0..n).find(|&i| got[i] != want[i]).unwrap();
            return failure(format!(
                "what the flash holds is not what was written: at 0x{:08x} it reads 0x{:02x}, \
                 the program has 0x{:02x}",
                FLASH_BASE as usize + at + i,
                got[i],
                want[i]
            ));
        }
    }
    let looked: usize = p.reads.iter().map(|&(_, n)| n).sum();
    let took = hub.now() - began;
    if looked == image.len() {
        hub.say(&format!("read back {} bytes: the same ({:.1} s)", looked, took));
    } else {
        hub.say(&format!(
            "read back {} bytes, what was written and both ends of every blank \
             sector: the same ({:.1} s)",
            looked, took
        ));
    }
    Ok(())
}

const OUT_OF_ROM: &str = "\
A tile in its ROM bootloader stays there through a restart and through a
short power cut: its BOOT0 pin sits on a capacitor, which is full by now.
To get the tile back, take its power away for fifteen seconds: unplug its
cable, or `power off` on the hub's console and `power auto` fifteen
seconds later.";

/// Start the new program. False if the tile is left in its ROM.
fn restart(rom: &Rom, hub: &mut Hub, how: &str) -> Res<bool> {
    if how == "stay" {
        hub.say("the tile is left in its ROM bootloader (--go stay)");
        hub.say(OUT_OF_ROM);
        return Ok(false);
    }
    if let Err(e) = rom.jump(hub, FLASH_BASE) {
        let Some(text) = e.failure() else { return Err(e) };
        hub.say(&format!(
            "the program is in the flash, but the ROM bootloader did not start it: {}",
            text
        ));
        hub.say(OUT_OF_ROM);
        return Ok(false);
    }
    hub.say("the ROM bootloader starts what was written");
    Ok(true)
}

/// Poll the console until the tile on the hub's cable talks again: the
/// tile as the console shows it then, or None. `before` is the tile as it
/// was shown before the flashing, if it was.
///
/// What the hub remembers from before the restart does not count. The hub
/// must have heard the tile since; and the INFO it shows must be the new
/// program's: one that says the tile has been up for less time than the
/// old program had been, or, where that does not tell them apart, one that
/// is shown when the tile has been back for longer than INFOs are apart.
fn wait_back(hub: &mut Hub, before: Option<&Tile>, since: f64, wait: f64) -> Res<Option<Tile>> {
    let end = hub.now() + wait;
    let mut alive: Option<f64> = None; // when the tile was first seen to be back
    loop {
        let tile = hub.find_tile()?;
        let mut back = false;
        if let Some(t) = &tile {
            if let Some(heard) = t.heard {
                back = (heard as f64 / 1000.0) < hub.now() - since - HEARD_SLACK;
            }
        }
        if back {
            let t = tile.as_ref().unwrap();
            if alive.is_none() {
                alive = Some(hub.now());
            }
            if t.firmware.is_some() && t.up.is_some() {
                let newer = match before {
                    None => true,
                    Some(b) => b.up.is_some() && t.up < b.up,
                };
                if newer || hub.now() - alive.unwrap() >= INFO_WAIT {
                    return Ok(tile);
                }
            }
        } else {
            alive = None;
        }
        if hub.now() >= end {
            return Ok(None);
        }
        hub.progress("waiting for the tile");
        hub.sleep(0.25)?;
    }
}

/// After a factory file: the tile says which program it runs, and that
/// has to be the file's. A program left over in the second slot, which the
/// bootloader took for the newer one, would show here.
fn check_runs(hub: &mut Hub, tile: &Tile, program: &Image) -> Res<()> {
    let lines = match hub.ask(&format!("fw {}", tile.id), 4.0) {
        Ok(lines) => lines,
        Err(Error::Hub(text, mut lines)) => {
            lines.push(text);
            hub.say(&format!(
                "which program the tile runs could not be asked: {}",
                lines.join("; ")
            ));
            return Ok(());
        }
        Err(Error::NoAnswer) => return failure("the hub's console stopped answering"),
        Err(e) => return Err(e),
    };
    for text in &lines {
        // tile N: runs a|b KIND VERSION CRC, other ...
        let mut s = Scan::new(text);
        if !(s.lit("tile ") && s.digits().is_some() && s.lit(": runs ")) {
            continue;
        }
        let Some(slot) = s.one("ab") else { continue };
        if !(s.lit(" ") && s.word().is_some() && s.lit(" ")) {
            continue;
        }
        let Some(version) = s.hex(4) else { continue };
        if !s.lit(" ") {
            continue;
        }
        let Some(crc) = s.hex(8) else { continue };
        if !s.lit(", other ") {
            continue;
        }
        let slot = slot.to_ascii_uppercase();
        if slot != 'A' || crc != format!("{:08x}", program.crc) {
            return failure(format!(
                "the tile is back, but it runs another program than the one just \
                 flashed:\nthe one in slot {}, version {}, crc {}. \
                 The file's is for slot A, version\n{:04x}, crc {:08x}.",
                slot, version, crc, program.version, program.crc
            ));
        }
        hub.say(&format!(
            "it runs what was flashed: slot A, version {}, crc {}",
            version, crc
        ));
        return Ok(());
    }
    hub.say("which program the tile runs could not be asked: the hub said nothing of it");
    Ok(())
}

fn in_rom() -> String {
    format!(
        "\
The tile may be in its ROM bootloader now, where the hub does not see it.
Its program was not changed.
{}",
        OUT_OF_ROM
    )
}

const NO_PROGRAM: &str = "\
The tile has no complete program now, and is still in its ROM bootloader.
Run this again with --blank: the hub takes the tiles' power away for a
moment, the tile comes back in its ROM bootloader, and gets the file. (Or
with --rom and the same --baud: press Enter at both of its questions
without touching the tile.)";

const NOT_BACK: &str = "\
the program was written{checked}, but the hub does not see the tile again.
If its BOOT0 pad is held at 3.3 V, the tile's restart ended in the ROM
bootloader again: let go of the pad, and take the tile's power away for
fifteen seconds (unplug its cable, or `power off` on the hub's console and
`power auto` fifteen seconds later).";

/// Say what the file is: the program in it, if it is a factory file.
fn describe(hub: &mut Hub, image: &[u8], opt: &Opt) -> Option<Image> {
    let program = factory_program(image);
    let sectors = image.len().div_ceil(SECTOR);
    hub.say(&format!(
        "program: {}, {} bytes, {} sectors of flash",
        opt.image,
        image.len(),
        sectors
    ));
    match &program {
        Some(p) => hub.say(&format!(
            "a factory file: the bootloader, and in slot A the tile's program, version \
             {:04x}, crc {:08x}",
            p.version, p.crc
        )),
        None => hub.say(&format!(
            "not a factory file: it goes to 0x{:08x} as it is. Without the \
             bootloader there, the\ntile takes no new program through the hub afterwards \
             (tools/update.py)",
            FLASH_BASE
        )),
    }
    program
}

/// What a failure leaves behind, by how far the flashing got.
#[derive(Clone, Copy, PartialEq)]
enum Left {
    Untouched,
    InRom,
    OldProgram,
    NoProgram,
    Programmed,
}

/// From the tile's way into its ROM to the new program's start: when the
/// quiet ends, whether the program was started, and when.
fn flash_steps(
    hub: &mut Hub,
    tile: Option<&Tile>,
    image: &[u8],
    opt: &Opt,
    quiet_ms: i64,
    rom: &Rom,
    state: &mut Left,
) -> Res<(f64, bool, f64)> {
    let quiet_end = if opt.rom {
        by_hand(hub, quiet_ms)?
    } else {
        to_rom(hub, tile.expect("a tile, or --rom"), quiet_ms)?
    };
    *state = Left::InRom;
    connect(hub, opt)?;
    *state = Left::OldProgram;
    identify(rom, hub, opt)?;
    *state = Left::NoProgram;
    write_program(rom, hub, image, opt)?;
    *state = Left::Programmed;
    let going = restart(rom, hub, &opt.go)?;
    let restarted = hub.now();
    Ok((quiet_end, going, restarted))
}

pub fn flash(hub: &mut Hub, image: &[u8], opt: &Opt) -> Res<()> {
    let version = hub.wake()?;
    hub.say(&format!("hub: {}", version));

    wait_talking(hub)?;
    let tile = settled_tile(hub)?;
    if let Some(t) = &tile {
        hub.say(&format!(
            "tile {} is on the hub's cable{}{}",
            t.id,
            t.port.map(|p| format!(", by its {} port", p)).unwrap_or_default(),
            t.firmware.as_ref().map(|f| format!("; firmware {}", f)).unwrap_or_default()
        ));
    } else if opt.rom {
        hub.say(
            "the hub sees no tile on its cable (one without a program, or in its ROM\n\
             bootloader, says nothing)",
        );
    } else {
        return failure(
            "the hub sees no tile on its cable. Tiles that have no program yet get\n\
             theirs with --blank; --rom is for a tile that was put into its ROM\n\
             bootloader by hand.",
        );
    }

    let program = describe(hub, image, opt);
    if opt.check {
        hub.say("--check: nothing was changed");
        return Ok(());
    }

    let guess = flash_time(image, opt.baud);
    let quiet_ms = match opt.quiet_ms {
        Some(ms) if ms != 0 => ms,
        _ if opt.rom => 30000,
        _ => 65535.min(10000.max((4000.0 + 1300.0 * guess) as i64)),
    };

    let rom = Rom { baud: opt.baud };
    let mut state = Left::Untouched; // what a failure from here on leaves behind
    let (quiet_end, going, restarted) =
        match flash_steps(hub, tile.as_ref(), image, opt, quiet_ms, &rom, &mut state) {
            Ok(done) => done,
            Err(e) => {
                let mut hint = String::new();
                if state == Left::InRom {
                    hint = in_rom();
                } else if state == Left::OldProgram {
                    match rom.jump(hub, FLASH_BASE) {
                        Ok(()) => {
                            hint = "The tile's program was not changed; the tile was restarted."
                                .to_string()
                        }
                        Err(again) if again.failure().is_some() => hint = in_rom(),
                        Err(again) => return Err(again),
                    }
                } else if state == Left::NoProgram {
                    hint = NO_PROGRAM.to_string();
                }
                if let Err(again) = hub.unbridge() {
                    let Some(text) = again.failure() else { return Err(again) };
                    hint = format!("{}\n{}", hint, text).trim().to_string();
                }
                if let Some(text) = e.failure() {
                    return failure(format!("{}\n{}", text, hint).trim());
                }
                if !hint.is_empty() {
                    hub.say(&hint);
                }
                return Err(e);
            }
        };

    hub.unbridge()?;
    if !going {
        return Ok(());
    }
    let left = (quiet_end - hub.now()).max(0.0);
    if left > 0.5 {
        hub.say(&format!(
            "waiting for the tile (the cables stay quiet for another {:.0} s)",
            left
        ));
    }
    let back = match wait_back(hub, tile.as_ref(), restarted, left + BACK_WAIT)? {
        Some(back) => back,
        None => {
            return failure(
                NOT_BACK.replace("{checked}", if opt.verify { " and read back" } else { "" }),
            )
        }
    };
    hub.say(&format!(
        "tile {} is back, firmware {}",
        back.id,
        back.firmware.as_deref().unwrap_or("None")
    ));
    if let Some(program) = &program {
        check_runs(hub, &back, program)?;
    }
    Ok(())
}

// ----------------------------------------------- a keyboard of blank tiles ---
//
// firmware/DESIGN.md, "A blank tile's first program".

/// Where a port leads on the grid the hub places its tiles on (u to the
/// right, v upwards).
fn step(port: char) -> (i64, i64) {
    match port {
        'W' => (-1, 0),
        'N' => (0, 1),
        'E' => (1, 0),
        _ => (0, -1),
    }
}

/// A line of the hub's table (`tiles`). `at` is None for a tile the hub
/// has not placed, `parent` for one that has not told the hub about
/// itself yet.
#[derive(Debug, Clone, PartialEq)]
pub struct Known {
    pub number: u64,
    pub id: String,
    pub at: Option<(i64, i64)>,
    pub parent: Option<char>,
    pub firmware: Option<String>,
}

/// One line of `tiles`: NUMBER ID at U,V|unplaced, and what follows.
pub fn tiles_line(text: &str) -> Option<Known> {
    let mut s = Scan::new(text);
    let number = s.number()?;
    if !s.lit(" ") {
        return None;
    }
    let id = s.hex(8)?.to_string();
    if !s.lit(" ") {
        return None;
    }
    let mut at = None;
    if s.lit("at ") {
        let u = s.int()?;
        if !s.lit(",") {
            return None;
        }
        at = Some((u, s.int()?));
    } else if !s.lit("unplaced") {
        return None;
    }
    let rest = s.rest();
    let parent = rest
        .match_indices(" parent ")
        .filter_map(|(i, m)| rest[i + m.len()..].chars().next())
        .find(|c| "WNES-".contains(*c));
    let firmware = rest
        .match_indices(" fw ")
        .filter_map(|(i, m)| Scan::new(&rest[i + m.len()..]).hex(4))
        .next()
        .map(str::to_string);
    Some(Known { number, id, at, parent, firmware })
}

pub fn known_tiles(hub: &mut Hub) -> Res<Vec<Known>> {
    Ok(hub.say_to("tiles", 3.0)?.iter().filter_map(|text| tiles_line(text)).collect())
}

fn beside(at: (i64, i64), port: char) -> (i64, i64) {
    (at.0 + step(port).0, at.1 + step(port).1)
}

/// The tile and its port to try next, or None: a port with no known tile
/// behind it, of a tile the hub has placed, that was not tried yet.
///
/// The first there is, in the order of the hub's table. No order is
/// better than another: the ROM behind a port answers on the port it was
/// asked on alone, so nobody else's ROM hears of it. The positions the
/// console gives are the hub's own guess from the cables it knows, and
/// they shift when a tile is added on the left or below: this takes a
/// fresh list every time.
pub fn next_port<'a>(
    tiles: &'a [Known],
    tried: &HashSet<(String, char)>,
) -> Option<(&'a Known, char)> {
    let taken: HashSet<(i64, i64)> = tiles.iter().filter_map(|t| t.at).collect();
    for t in tiles {
        let (Some(at), Some(parent)) = (t.at, t.parent) else { continue };
        for port in "WNES".chars() {
            if port != parent
                && !tried.contains(&(t.id.clone(), port))
                && !taken.contains(&beside(at, port))
            {
                return Some((t, port));
            }
        }
    }
    None
}

/// tile N: clone STATE port P step STEP error ERROR DONE TOTAL
fn clone_line(text: &str) -> Option<(&str, &str, &str, &str, &str)> {
    let mut s = Scan::new(text);
    if !(s.lit("tile ") && s.digits().is_some() && s.lit(": clone ")) {
        return None;
    }
    let state = s.word()?;
    if !(s.lit(" port ") && s.one("WNES-").is_some() && s.lit(" step ")) {
        return None;
    }
    let step = s.word()?;
    if !s.lit(" error ") {
        return None;
    }
    let error = s.word()?;
    if !s.lit(" ") {
        return None;
    }
    let done = s.digits()?;
    if !s.lit(" ") {
        return None;
    }
    let total = s.digits()?;
    if !s.end() {
        return None;
    }
    Some((state, step, error, done, total))
}

/// `clone <tile> <port>`, and how it ended: (state, in words). The state
/// is the tile's own word for it, `done` or `nobody` or `failed`; or
/// `refused` if the tile did not start, `lost` if it stopped telling.
fn clone(hub: &mut Hub, tile: &Known, port: char) -> Res<(String, String)> {
    let lower = port.to_ascii_lowercase();
    match hub.say_to(&format!("clone {} {}", tile.id, lower), 3.0) {
        Ok(_) => {}
        Err(Error::Hub(text, lines)) => return Ok(("refused".to_string(), said(&text, &lines))),
        Err(e) => return Err(e),
    }
    let end = hub.now() + CLONE_MAX;
    loop {
        hub.sleep(CLONE_POLL)?;
        let lines = match hub.say_to(&format!("clone {}", tile.id), 3.0) {
            Ok(lines) => lines,
            Err(Error::Hub(text, lines)) => {
                return Ok((
                    "lost".to_string(),
                    format!(
                        "tile {} stopped telling how far it is ({})",
                        tile.id,
                        said(&text, &lines)
                    ),
                ))
            }
            Err(e) => return Err(e),
        };
        let Some((state, step, error, done, total)) = lines.iter().find_map(|t| clone_line(t))
        else {
            return Ok((
                "lost".to_string(),
                format!("tile {} stopped telling how far it is", tile.id),
            ));
        };
        if state == "failed" {
            return Ok((
                state.to_string(),
                format!(
                    "the copy failed at step `{}` with error `{}`, {} of {} bytes on",
                    step, error, done, total
                ),
            ));
        }
        if state != "running" {
            return Ok((
                state.to_string(),
                format!("tile {} says `{}` of the copy", tile.id, state),
            ));
        }
        if hub.now() >= end {
            return Ok((
                "lost".to_string(),
                format!("the copy does not come to an end (step `{}`)", step),
            ));
        }
        hub.progress(&format!(
            "tile {}, port {}: {}, {} of {} bytes",
            tile.id, port, step, done, total
        ));
    }
}

/// The tile the hub has placed behind that port of the tile, once it has
/// told the hub about itself; None if `wait` seconds bring none.
fn tile_behind(hub: &mut Hub, tile_id: &str, port: char, wait: f64) -> Res<Option<Known>> {
    let end = hub.now() + wait;
    loop {
        let tiles = known_tiles(hub)?;
        if let Some(at) = tiles.iter().find(|t| t.id == tile_id && t.at.is_some()).and_then(|t| t.at)
        {
            let there = beside(at, port);
            if let Some(t) = tiles.iter().find(|t| t.at == Some(there) && t.parent.is_some()) {
                return Ok(Some(t.clone()));
            }
        }
        if hub.now() >= end {
            return Ok(None);
        }
        hub.sleep(0.2)?;
    }
}

const NO_POWER: &str = "\
the hub does not feed the tiles at the moment, and --blank works by taking
their power away and giving it back. `power` on the hub's console says what
the hub sees; `power auto` switches the tiles on after a `power off`,
`power retry` after a fault.";

/// `power cycle`: every tile without a program comes back in its ROM.
fn cycle(hub: &mut Hub, opt: &Opt) -> Res<()> {
    let cut = opt.cut_ms.unwrap_or(0);
    let command =
        if cut != 0 { format!("power cycle {}", cut) } else { "power cycle".to_string() };
    match hub.say_to(&command, CYCLE_WAIT + cut as f64 / 1000.0) {
        Ok(_) => Ok(()),
        Err(Error::Hub(text, lines)) => {
            if text == "the tiles have no power" {
                return failure(NO_POWER);
            }
            failure(format!(
                "the hub could not take the tiles' power away and give it back: {}",
                said(&text, &lines)
            ))
        }
        Err(e) => Err(e),
    }
}

const FIRST_UNTOUCHED: &str = "That is the tile on the hub's cable. Nothing in it was changed.";

const FIRST_HALF: &str = "\
That was the tile on the hub's cable, which has no complete program now.
Running this again starts it afresh.";

const NOBODY: &str = "\
nothing answers on the hub's cable: no ROM bootloader, with the bridge
straight or swapped, and no tile's program. Is the cable in, at both ends?
A tile whose chip is blank comes back in its ROM bootloader only if the
hub's short power cut restarts it: `--cut-ms` makes the cut longer (300 ms
as it is; much over a second and the capacitor on BOOT0 runs empty).";

const NOBODY_FLASHED: &str = "\
the tile on the hub's cable was written and read back, but the hub does not
see it. If its BOOT0 pad is held at 3.3 V, let go.";

const NOBODY_AGAIN: &str = "\
the tile on the hub's cable did not come back after the tiles' power was
off for a moment.";

/// The tile on the hub's cable gets the file, if its ROM bootloader
/// answers there. True if it did.
fn first_tile(hub: &mut Hub, image: &[u8], opt: &Opt) -> Res<bool> {
    let Some(rom) = find_rom(hub, opt)? else { return Ok(false) };
    let mut hint = FIRST_UNTOUCHED.to_string();
    let steps = (|| -> Res<()> {
        identify(&rom, hub, opt)?;
        hint = FIRST_HALF.to_string();
        write_program(&rom, hub, image, opt)?;
        rom.jump(hub, FLASH_BASE)
    })();
    if let Err(e) = steps {
        if let Err(again) = hub.unbridge() {
            let Some(text) = again.failure() else { return Err(again) };
            hint = format!("{}\n{}", hint, text);
        }
        if let Some(text) = e.failure() {
            return failure(format!("{}\n{}", text, hint));
        }
        hub.say(&hint);
        return Err(e);
    }
    hub.unbridge()?;
    Ok(true)
}

/// A power cycle, and every port of every tile after it. What comes of
/// it: the IDs of the tiles that got a program, and what failed, in words.
fn one_round(
    hub: &mut Hub,
    image: &[u8],
    opt: &Opt,
    first: bool,
) -> Res<(Vec<String>, Vec<String>)> {
    let mut made = Vec::new();
    let mut failed = Vec::new();
    cycle(hub, opt)?;

    // The hub says nothing on its cable until it is told to: a ROM there
    // must hear 0x7F first.
    let flashed = first && first_tile(hub, image, opt)?;
    hub.say_to("call hub", 3.0)?;
    let end = hub.now() + if flashed { START_WAIT } else { NOBODY_WAIT };
    let root = loop {
        let root: Vec<Known> = known_tiles(hub)?
            .into_iter()
            .filter(|t| t.at.is_some() && t.parent.is_some())
            .collect();
        if !root.is_empty() {
            break root;
        }
        if hub.now() >= end {
            return failure(if flashed {
                NOBODY_FLASHED
            } else if first {
                NOBODY
            } else {
                NOBODY_AGAIN
            });
        }
        hub.sleep(0.2)?;
    };
    if flashed {
        made.push(root[0].id.clone());
        hub.say(&format!("tile {}, on the hub's cable, has its program: the file's", root[0].id));
    } else if first {
        hub.say(&format!(
            "tile {} is on the hub's cable{}",
            root[0].id,
            root[0].firmware.as_ref().map(|f| format!("; firmware {}", f)).unwrap_or_default()
        ));
    }

    let mut tried: HashSet<(String, char)> = HashSet::new();
    let mut seen: HashSet<String> = HashSet::new();
    let mut last = hub.now(); // when a tile was last called for, or appeared
    loop {
        let tiles = known_tiles(hub)?;
        for t in &tiles {
            if seen.insert(t.id.clone()) {
                last = hub.now();
            }
        }
        let Some((tile, port)) = next_port(&tiles, &tried) else {
            // A call into a port where no ROM answered may still bring a
            // tile that has had its program all along.
            let late = tiles.iter().any(|t| t.at.is_none() || t.parent.is_none());
            if hub.now() - last >= (if late { INFO_WAIT } else { CALL_WAIT }) {
                break;
            }
            hub.progress("waiting for the tiles that were called");
            hub.sleep(0.2)?;
            continue;
        };
        tried.insert((tile.id.clone(), port));
        let whose = format!("tile {}'s {} port", tile.id, port);
        hub.progress(&format!("{}: is a ROM bootloader there?", whose));
        let (state, how) = clone(hub, tile, port)?;
        if state == "refused" {
            // busy: the port is in use after all, by a tile the hub has
            // put somewhere else
            if !how.ends_with(": busy") {
                hub.say(&format!("{}: the tile does not take `clone` ({})", whose, how));
            }
            continue;
        }
        if state != "done" && state != "nobody" {
            failed.push(format!("the tile behind {}: {}", whose, how));
            hub.say(&format!("{}: the tile behind it was not programmed: {}", whose, how));
            continue;
        }
        match hub.say_to(&format!("call {} {}", tile.id, port.to_ascii_lowercase()), 3.0) {
            Ok(_) => {}
            Err(Error::Hub(text, lines)) => {
                hub.say(&format!(
                    "{}: the tile does not take `call` ({})",
                    whose,
                    said(&text, &lines)
                ));
                continue;
            }
            Err(e) => return Err(e),
        }
        last = hub.now();
        if state == "done" {
            match tile_behind(hub, &tile.id, port, START_WAIT)? {
                None => {
                    failed.push(format!(
                        "the tile behind {} (it was written and read back, and does not answer)",
                        whose
                    ));
                    hub.say(&format!(
                        "{}: the tile behind it was programmed, and does not answer",
                        whose
                    ));
                }
                Some(new) => {
                    hub.say(&format!(
                        "tile {} has its program, from tile {} through its {} port",
                        new.id, tile.id, port
                    ));
                    made.push(new.id);
                }
            }
        }
    }
    Ok((made, failed))
}

const WHAT_HELPS: &str = "\
What can help: running this again; another cable to the tile that fails;
or the hub's cable on another tile, so that the keyboard grows from there
and reaches that tile from another side.";

fn plural(n: usize) -> &'static str {
    if n != 1 {
        "s"
    } else {
        ""
    }
}

pub fn blank(hub: &mut Hub, image: &[u8], opt: &Opt) -> Res<()> {
    // (parse() and check_image() let none through)
    let Some(program) = factory_program(image) else {
        return failure(format!("--blank needs a factory file, and {} is none", opt.image));
    };
    let version = hub.wake()?;
    hub.say(&format!("hub: {}", version));
    wait_talking(hub)?;
    describe(hub, image, opt);
    if opt.check {
        let tiles = known_tiles(hub)?;
        for t in &tiles {
            hub.say(&format!(
                "tile {}{}{}",
                t.id,
                t.at.map(|(u, v)| format!(" at {},{}", u, v)).unwrap_or_default(),
                t.firmware.as_ref().map(|f| format!("; firmware {}", f)).unwrap_or_default()
            ));
        }
        hub.say(&format!(
            "the hub sees {} tile{} now; what a tile without a program is, only a round can tell",
            tiles.len(),
            plural(tiles.len())
        ));
        hub.say("--check: nothing was changed");
        return Ok(());
    }

    match hub.say_to("hold on", 3.0) {
        Ok(_) => {}
        Err(Error::Hub(text, lines)) => {
            return failure(format!(
                "the hub does not take `hold` ({}): its program is from before tiles could\n\
                 program each other. Give the hub a new one first (tools/update.py).",
                said(&text, &lines)
            ))
        }
        Err(e) => return Err(e),
    }
    let mut programmed: Vec<String> = Vec::new();
    let mut failed: Vec<String> = Vec::new();
    let rounds = (|| -> Res<()> {
        for number in 1..=ROUNDS_MAX {
            hub.say(&format!(
                "round {}: the tiles' power goes off and on; tiles without a program come \
                 back in their ROM bootloader",
                number
            ));
            let (made, left_out) = one_round(hub, image, opt, number == 1)?;
            failed = left_out;
            let none = made.is_empty();
            programmed.extend(made);
            if failed.is_empty() || (number > 1 && none) {
                break;
            }
            if number == ROUNDS_MAX {
                hub.say(&format!("that was round {}, and the last", ROUNDS_MAX));
                break;
            }
            hub.say("one more round: not everything went well");
        }
        Ok(())
    })();
    // Whatever happened: the bridge off, and the tiles free to speak again.
    let freed = (|| -> Res<()> {
        hub.unbridge()?;
        hub.say_to("hold off", 3.0)?;
        Ok(())
    })();
    if let Err(e) = freed {
        let text = match &e {
            Error::Hub(text, _) => text.clone(),
            other => match other.failure() {
                Some(text) => text.to_string(),
                None => return Err(e),
            },
        };
        hub.say(&format!(
            "`hold off` did not reach the hub ({}). Until it does, or the hub restarts, tiles\n\
             speak only on the ports they were told to: type it on the hub's console.",
            text
        ));
    }
    rounds?;

    hub.sleep(CALL_WAIT)?; // the ports nobody called speak up now
    let tiles = known_tiles(hub)?;
    hub.say(&format!(
        "{} tile{} got a program; the hub sees {}:",
        programmed.len(),
        plural(programmed.len()),
        tiles.len()
    ));
    for text in hub.say_to("grid", 3.0)? {
        hub.say(&format!("    {}", text));
    }
    let mut versions: Vec<&str> =
        tiles.iter().filter_map(|t| t.firmware.as_deref()).filter(|f| !f.is_empty()).collect();
    versions.sort();
    versions.dedup();
    if versions.len() > 1 {
        hub.say(&format!(
            "the tiles do not all run the same program (versions {}): a tile gives its\n\
             neighbour its own, not the file's. tools/update.py brings them level.",
            versions.join(", ")
        ));
    } else if !versions.is_empty() && versions[0] != format!("{:04x}", program.version) {
        hub.say(&format!(
            "the tiles run version {}, the file is {:04x}: a tile that has a program keeps it,\n\
             and gives its neighbours that one. tools/update.py brings them up to date.",
            versions[0], program.version
        ));
    }
    if !failed.is_empty() {
        return failure(format!(
            "not every tile has a program. Left out:\n  {}\n{}",
            failed.join("\n  "),
            WHAT_HELPS
        ));
    }
    Ok(())
}

// ------------------------------------------------------------ the command ---

pub const USAGE: &str = "\
[-h] [--port PORT] [--check] [--blank] [--cut-ms MS]
       [--rom] [--baud BAUD] [--orientation {auto,straight,swapped}]
       [--quiet-ms MS] [--go {jump,stay}] [--no-verify] [--any-chip] [--raw]
       [-v] [image]";

pub const HELP: &str = "\
Flash the tile on the hub's cable through the hub, or (--blank) a whole
keyboard of tiles that have no program yet.

positional arguments:
  image                 the tile's factory file: bootloader and program
                        (default: the one inside this program)

options:
  -h, --help            show this help message and exit
  --port PORT           the hub's serial port (default: found by its USB ID)
  --check               look at the hub, the tile and the file, and change
                        nothing
  --blank               tiles that have no program yet, all that are cabled
                        up: the hub takes their power away for a moment, the
                        tile on its cable gets the file, and every tile
                        programs its neighbours
  --cut-ms MS           with --blank: how long the tiles' power is off
                        (default: the hub's, 300; 50 to 5000)
  --rom                 the tile is put into its ROM bootloader by hand
                        (BOOT0 pad): for one whose program does not get there
  --baud BAUD           speed on the cable while flashing (default 115200;
                        Artery tried the ROM from 1200 to 256000)
  --orientation {auto,straight,swapped}
                        which way round the bridge uses the cable's two wires
                        (default: straight, then swapped)
  --quiet-ms MS         how long the hub and the other tiles keep off the
                        cables (default: long enough for the flashing; 30000
                        with --rom)
  --go {jump,stay}      afterwards: have the ROM start what was written
                        (default), or leave the tile in its ROM bootloader
  --no-verify           do not read the program back
  --any-chip            go on although the ROM does not name an AT32F405RC
  --raw                 the file is no factory file: a plain program for the
                        start of flash, with no bootloader. Without this only
                        a whole factory file is taken
  -v, --verbose         show every console line and ROM command

firmware/tools/flash_tile.py, which this is a port of, says at its top what
is done, step by step, and what has not been tried.";

/// What the messages call the file when none was named.
pub const BUILT_IN: &str = "the tile's factory file inside this program";

/// The options, and the file's path if one was named.
pub fn parse(argv: &[String]) -> Result<(Opt, Option<String>), ArgError> {
    let mut opt = Opt {
        image: BUILT_IN.to_string(),
        port: None,
        check: false,
        blank: false,
        cut_ms: None,
        rom: false,
        baud: 115200,
        orientation: "auto".to_string(),
        quiet_ms: None,
        go: "jump".to_string(),
        verify: true,
        any_chip: false,
        raw: false,
        verbose: false,
    };
    let mut file = None;
    let mut baud: i64 = 115200;
    let mut args = Args::new(argv);
    while let Some(arg) = args.next()? {
        match arg {
            Arg::Positional(path) => {
                if file.is_some() {
                    return Err(unknown(&path));
                }
                file = Some(path);
            }
            Arg::Option(name) => match name.as_str() {
                "--port" => opt.port = Some(args.value("--port")?),
                "--check" => opt.check = true,
                "--blank" => opt.blank = true,
                "--cut-ms" => opt.cut_ms = Some(args.int("--cut-ms")?),
                "--rom" => opt.rom = true,
                "--baud" => baud = args.int("--baud")?,
                "--orientation" => {
                    opt.orientation =
                        args.choice("--orientation", &["auto", "straight", "swapped"])?
                }
                "--quiet-ms" => opt.quiet_ms = Some(args.int("--quiet-ms")?),
                "--go" => opt.go = args.choice("--go", &["jump", "stay"])?,
                "--no-verify" => opt.verify = false,
                "--any-chip" => opt.any_chip = true,
                "--raw" => opt.raw = true,
                "-v" | "--verbose" => opt.verbose = true,
                _ => return Err(unknown(&name)),
            },
        }
    }
    let bad = |text: &str| Err(ArgError::Bad(text.to_string()));
    if !(1200..=1000000).contains(&baud) {
        return bad("--baud: 1200 to 1000000 (what the hub's bridge takes)");
    }
    opt.baud = baud as u32;
    if opt.quiet_ms.is_some_and(|ms| !(1..=65535).contains(&ms)) {
        return bad("--quiet-ms: 1 to 65535");
    }
    if opt.cut_ms.is_some_and(|ms| !(50..=5000).contains(&ms)) {
        return bad("--cut-ms: 50 to 5000 (what the hub's `power cycle` takes)");
    }
    if opt.blank && opt.rom {
        return bad("--blank and --rom are two ways; take one");
    }
    if opt.cut_ms.is_some() && !opt.blank {
        return bad("--cut-ms goes with --blank");
    }
    if opt.raw && file.is_none() {
        return bad("--raw goes with a file");
    }
    if opt.raw && opt.blank {
        return bad(
            "--blank needs a factory file, with the bootloader in it: --raw does not go with it",
        );
    }
    if let Some(path) = &file {
        opt.image = path.clone();
    }
    Ok((opt, file))
}

/// What a run that stopped says, and the number the program ends with.
pub fn ending(w: &mut dyn World, result: Res<()>) -> i32 {
    match result {
        Ok(()) => 0,
        Err(Error::Failure(text)) | Err(Error::Refused(text, _)) => {
            w.say(&format!("error: {}", text));
            1
        }
        Err(Error::Hub(text, lines)) => {
            w.say(&format!("error: the hub's console refused a command: {}", said(&text, &lines)));
            1
        }
        Err(Error::Stop) => {
            w.say("stopped");
            130
        }
        // The script has no words for these three: it shows where it was.
        Err(Error::Os(text)) => {
            w.say(&format!("error: the hub's serial port has gone ({})", text));
            1
        }
        Err(Error::NoAnswer) => {
            w.say("error: the hub stopped answering");
            1
        }
        Err(Error::Eof) => {
            w.say("error: a question was asked, and nobody is at the keyboard");
            1
        }
    }
}

/// `file`: the path that was named, or None for the file inside this program.
pub fn run(w: &mut dyn World, opt: &Opt, file: Option<&str>, built_in: &[u8]) -> i32 {
    let result = (|| -> Res<()> {
        let data = match file {
            Some(path) => read_file(path)?,
            None => built_in.to_vec(),
        };
        let image = check_image(&opt.image, data, opt.raw)?;
        let name = match &opt.port {
            Some(name) => name.clone(),
            None => w.find_hub()?,
        };
        w.open(&name)?;
        let done = {
            let mut hub = Hub::new(w, opt.verbose);
            if opt.blank {
                blank(&mut hub, &image, opt)
            } else {
                flash(&mut hub, &image, opt)
            }
        };
        w.close();
        done
    })();
    ending(w, result)
}
