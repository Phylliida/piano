//! The hub's first program, over USB: `pianotool hub`.
//!
//! A new hub has nothing in its flash, and so no console to ask. What it
//! has is its chip's ROM: with BOOT held down while the power comes, the
//! chip is a USB device that takes a program (the DFU class, with ST's
//! additions to it, which Artery's ROMs speak as well). This does what
//!
//!   dfu-util -a 0 -d 2e3c:df11 -s 0x08000000:leave -D hub_factory.bin
//!
//! does, with the file that is inside this program and nothing to install:
//! every sector the file covers is erased, the file is written, read back
//! and compared, and the ROM is told to start it. The chip's last sector,
//! the hub's settings and calibration, is not touched.
//!
//! Written from what two documents say of such a device: the USB DFU
//! specification 1.1 (its requests, states and status codes) and ST's
//! AN3156 (a download with block number 0 is a command: set the address,
//! erase; a download with no bytes ends it all). In the order dfu-util
//! does things, since that is what is known to work on such ROMs.
//!
//! Not tried on a chip: no board has been here. tests/test_dfu.py has an
//! imitation of such a ROM, made from the same two documents. So the tests
//! show that this does what the documents say, and nothing of what
//! Artery's ROM does where it differs from them.

use crate::args::{unknown, Arg, ArgError, Args};
use crate::flash;
use crate::image::{self, Image};
use crate::world::{failure, Error, Res, Setup, UsbDevice, UsbFail, World};

/// Artery's USB vendor ID. Its ROMs are 2e3c:df11 there, by what is
/// reported of this chip; any of Artery's that takes programs is taken.
const ARTERY: u16 = 0x2e3c;
/// The hub when its program runs (hub/usb.c).
const HUB_RUNS: (u16, u16) = (0x1209, 0x0001);
/// The computer's own end of a USB bus, as Linux lists it.
const ROOT_HUB: u16 = 0x1d6b;

const FLASH_BASE: u32 = image::FLASH_BASE;
/// The AT32F405RC's flash, as its data sheet has it: for a ROM that does
/// not say, when somebody says that this is the chip (--assume-layout).
const SECTORS: u32 = 128;
const SECTOR: u32 = image::SECTOR as u32;

// The class's requests (DFU 1.1, section 3) ...
const DNLOAD: u8 = 1;
const UPLOAD: u8 = 2;
const GETSTATUS: u8 = 3;
const CLRSTATUS: u8 = 4;
const ABORT: u8 = 6;
/// ... which are a class's, for an interface: to it, and from it.
const TO_INTERFACE: u8 = 0x21;
const FROM_INTERFACE: u8 = 0xA1;

// ... and the states a device is in (DFU 1.1, section 6.1.2).
const APP_IDLE: u8 = 0;
const APP_DETACH: u8 = 1;
const IDLE: u8 = 2;
const DNLOAD_SYNC: u8 = 3;
const DNBUSY: u8 = 4;
const DNLOAD_IDLE: u8 = 5;
const MANIFEST_SYNC: u8 = 6;
const MANIFEST: u8 = 7;
const MANIFEST_WAIT_RESET: u8 = 8;
const UPLOAD_IDLE: u8 = 9;
const ERROR: u8 = 10;

// ST's commands, the first byte of a download with block number 0 (AN3156).
const SET_ADDRESS: u8 = 0x21;
const ERASE: u8 = 0x41;
/// Data has block numbers from here: block n is for the address that was
/// set, and (n - 2) transfers on.
const FIRST_BLOCK: u16 = 2;

/// The standard request for a descriptor, and the kinds asked for here.
const GET_DESCRIPTOR: u8 = 6;
const FROM_DEVICE: u8 = 0x80;
const DEVICE_DESCRIPTOR: u16 = 0x0100;
const STRING_DESCRIPTOR: u16 = 0x0300;

const MOST_AT_ONCE: usize = 4096; // what Linux lets a control transfer carry
const BUSY_MAX: f64 = 30.0; // a ROM that is busy for longer than this is not coming back
const POLL_MAX: u32 = 10_000; // ms: the longest single wait a ROM is given
const BACK_WAIT: f64 = 8.0; // the hub's program: USB, and its serial port listed
const BACK_POLL: f64 = 0.25;

pub struct Opt {
    /// What the messages call the file.
    pub image: String,
    pub check: bool,
    /// The USB ID the ROM has, if it is not one of Artery's.
    pub device: Option<(u16, u16)>,
    /// "jump" or "stay".
    pub go: String,
    pub verify: bool,
    /// A ROM that does not say how its flash is laid out has the
    /// AT32F405RC's. Without this, it is left alone.
    pub assume_layout: bool,
    pub verbose: bool,
}

// ------------------------------------------------------------ descriptors ---

/// What a device's descriptors say of its DFU interface.
#[derive(Debug, Clone, PartialEq)]
pub struct Shape {
    pub interface: u8,
    /// 2 from a device that is there to take a program; 1 from one that
    /// runs its own and would have to be sent to its bootloader first.
    pub protocol: u8,
    /// Its alternate settings: each one's number, and where among the
    /// device's strings its name is (0: it has none).
    pub alts: Vec<(u8, u8)>,
    /// bmAttributes, wTransferSize and bcdDFUVersion of its functional
    /// descriptor, if it has one.
    pub functional: Option<(u8, usize, u16)>,
}

/// The DFU interface in a device's descriptors, as the system keeps them:
/// the device's, then the first configuration's with all that is in it.
pub fn shape(descriptors: &[u8]) -> Option<Shape> {
    if descriptors.len() < 18 || descriptors[0] != 18 || descriptors[1] != 1 {
        return None;
    }
    let mut found: Option<Shape> = None;
    let mut inside = false; // the last interface seen is the one found
    let mut configurations = 0;
    let mut at = 18;
    while at + 2 <= descriptors.len() {
        let length = descriptors[at] as usize;
        if length < 2 || at + length > descriptors.len() {
            break;
        }
        let d = &descriptors[at..at + length];
        at += length;
        match d[1] {
            2 => {
                configurations += 1;
                if configurations > 1 {
                    break; // a device is in its first, unless somebody chose
                }
            }
            4 if length >= 9 => {
                let dfu = d[5] == 0xFE && d[6] == 0x01;
                inside = match &mut found {
                    None if dfu => {
                        found = Some(Shape {
                            interface: d[2],
                            protocol: d[7],
                            alts: vec![(d[3], d[8])],
                            functional: None,
                        });
                        true
                    }
                    Some(shape) if dfu && d[2] == shape.interface => {
                        shape.alts.push((d[3], d[8]));
                        true
                    }
                    _ => false,
                };
            }
            // (0x21 is also what a keyboard's descriptor is numbered: only
            // behind a DFU interface is it this)
            0x21 if inside && length >= 7 => {
                let transfer = u16::from_le_bytes([d[5], d[6]]) as usize;
                let version = if length >= 9 { u16::from_le_bytes([d[7], d[8]]) } else { 0x0100 };
                if let Some(shape) = &mut found {
                    shape.functional = Some((d[2], transfer, version));
                }
            }
            _ => {}
        }
    }
    found
}

/// A stretch of a device's memory, in sectors of one size.
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Region {
    pub start: u32,
    pub sectors: u32,
    pub sector: u32,
    pub erasable: bool,
    pub writable: bool,
}

impl Region {
    fn end(&self) -> u64 {
        self.start as u64 + self.sectors as u64 * self.sector as u64
    }
}

/// What the name of an alternate setting says of the memory behind it, in
/// ST's way of writing it:
///
///   @Internal Flash  /0x08000000/128*002Kg
///
/// a name, and then for each address the stretches from there on: how many
/// sectors, of what size (in bytes, or K or M of them), and a letter whose
/// three low bits say readable, erasable, writable. Blanks around an
/// address or a stretch are nothing. None: it is not written that way.
pub fn layout(name: &str) -> Option<Vec<Region>> {
    let mut parts = name.strip_prefix('@')?.split('/');
    parts.next()?; // what the memory is called
    let mut regions = Vec::new();
    loop {
        let Some(address) = parts.next() else { break };
        let address = address.trim();
        let digits = address.strip_prefix("0x").or_else(|| address.strip_prefix("0X"))?;
        let mut at = u32::from_str_radix(digits, 16).ok()? as u64;
        for stretch in parts.next()?.split(',') {
            let (count, rest) = stretch.trim().split_once('*')?;
            let digits = rest.chars().take_while(char::is_ascii_digit).count();
            let (size, tail) = rest.split_at(digits);
            let (count, size): (u32, u32) = (count.parse().ok()?, size.parse().ok()?);
            let mut tail = tail.chars();
            let (unit, kind) = match (tail.next()?, tail.next()) {
                (unit, Some(kind)) => (unit, kind),
                (kind, None) => (' ', kind),
            };
            let scale: u32 = match unit {
                ' ' | 'B' => 1,
                'K' => 1024,
                'M' => 1024 * 1024,
                _ => return None,
            };
            if !kind.is_ascii_lowercase() || tail.next().is_some() {
                return None;
            }
            let sector = size.checked_mul(scale)?;
            if count == 0 || sector == 0 {
                return None;
            }
            let region = Region {
                start: u32::try_from(at).ok()?,
                sectors: count,
                sector,
                erasable: kind as u8 & 2 != 0,
                writable: kind as u8 & 4 != 0,
            };
            at = region.end();
            if at > 1 << 32 {
                return None;
            }
            regions.push(region);
        }
    }
    if regions.is_empty() {
        return None;
    }
    Some(regions)
}

/// The sectors that hold `length` bytes from `start` on: where each one
/// begins. Or why this memory does not take them.
pub fn sectors_for(regions: &[Region], start: u32, length: usize) -> Result<Vec<u32>, String> {
    let (start, end) = (start as u64, start as u64 + length as u64);
    let mut sectors = Vec::new();
    let mut at = start;
    while at < end {
        let Some(region) = regions.iter().find(|r| (r.start as u64) <= at && at < r.end()) else {
            return Err(format!("it has no flash at 0x{:08x}", at));
        };
        if !(region.erasable && region.writable) {
            return Err(format!("its flash at 0x{:08x} cannot be erased and written", at));
        }
        let size = region.sector as u64;
        let begins = at - (at - region.start as u64) % size;
        if begins != at || at + size > end {
            return Err(format!(
                "its sector at 0x{:08x} has {} bytes, and the file does not fill it: erasing it \
                 would take what the file does not give back",
                begins, size
            ));
        }
        sectors.push(at as u32);
        at += size;
    }
    Ok(sectors)
}

fn state_name(state: u8) -> String {
    let name = match state {
        APP_IDLE => "appIDLE",
        APP_DETACH => "appDETACH",
        IDLE => "dfuIDLE",
        DNLOAD_SYNC => "dfuDNLOAD-SYNC",
        DNBUSY => "dfuDNBUSY",
        DNLOAD_IDLE => "dfuDNLOAD-IDLE",
        MANIFEST_SYNC => "dfuMANIFEST-SYNC",
        MANIFEST => "dfuMANIFEST",
        MANIFEST_WAIT_RESET => "dfuMANIFEST-WAIT-RESET",
        UPLOAD_IDLE => "dfuUPLOAD-IDLE",
        ERROR => "dfuERROR",
        _ => return format!("state {}", state),
    };
    name.to_string()
}

/// A status code in the specification's name for it, and in words.
fn status_text(status: u8) -> String {
    let (name, words) = match status {
        0x00 => ("OK", "no error"),
        0x01 => ("errTARGET", "the file is not for this device"),
        0x02 => ("errFILE", "the file fails a check of the vendor's"),
        0x03 => ("errWRITE", "the memory cannot be written"),
        0x04 => ("errERASE", "erasing failed"),
        0x05 => ("errCHECK_ERASED", "the memory was not blank after erasing"),
        0x06 => ("errPROG", "writing failed"),
        0x07 => ("errVERIFY", "what was written does not read back the same"),
        0x08 => ("errADDRESS", "the address is out of range"),
        0x09 => ("errNOTDONE", "the download ended before the device had all of it"),
        0x0A => ("errFIRMWARE", "the program in the device is broken"),
        0x0B => ("errVENDOR", "an error of the vendor's own"),
        0x0C => ("errUSBR", "an unexpected USB reset"),
        0x0D => ("errPOR", "an unexpected power-on reset"),
        0x0E => ("errUNKNOWN", "something went wrong, and the device does not know what"),
        0x0F => ("errSTALLEDPKT", "a request it did not expect"),
        _ => return format!("status {}", status),
    };
    format!("{}: {}", name, words)
}

fn ids(device: &UsbDevice) -> String {
    format!("{:04x}:{:04x}", device.vendor, device.product)
}

// ----------------------------------------------------------------- the file ---

/// The file that is written, checked: the hub's factory file, and no other.
pub fn check_file(path: &str, data: &[u8]) -> Res<Image> {
    if data.starts_with(b"\x7fELF") {
        return failure(format!("{} is an ELF file; the ROM takes the plain binary (.bin)", path));
    }
    if data.starts_with(b":") {
        return failure(format!(
            "{} looks like an Intel HEX file; the ROM takes the plain binary (.bin)",
            path
        ));
    }
    if image::header(data).is_some() {
        return failure(format!(
            "{} is a program for one of the two slots behind the bootloader.\n\
             A hub that runs gets those through itself: pianotool update. What this\n\
             writes is the hub's factory file, build/hub/hub_factory.bin",
            path
        ));
    }
    if data.len() != image::FACTORY_LEN {
        return failure(format!(
            "{} is {} bytes; the hub's factory file, build/hub/hub_factory.bin, has {}",
            path,
            data.len(),
            image::FACTORY_LEN
        ));
    }
    let program = match image::parse_factory(data) {
        Ok(program) => program,
        Err(e) => {
            return failure(format!(
                "{} has the size of a factory file and is not a whole one: {}",
                path, e
            ))
        }
    };
    if program.kind != image::KIND_HUB {
        return failure(format!(
            "{} is the {}'s factory file, not the hub's",
            path,
            image::kind_name(program.kind)
        ));
    }
    Ok(program)
}

// ------------------------------------------------------------------ the ROM ---

/// What the ROM says of itself when it is asked (DFU_GETSTATUS).
struct Status {
    status: u8,
    /// How long it asks to be left alone before the next question.
    poll_ms: u32,
    state: u8,
}

fn hex(data: &[u8]) -> String {
    data.iter().map(|b| format!("{:02x}", b)).collect::<Vec<_>>().join(" ")
}

fn request_name(request: u8) -> &'static str {
    match request {
        DNLOAD => "DNLOAD",
        UPLOAD => "UPLOAD",
        GETSTATUS => "GETSTATUS",
        CLRSTATUS => "CLRSTATUS",
        _ => "ABORT",
    }
}

fn fail_word(why: &UsbFail) -> String {
    match why {
        UsbFail::Stall => "refused (a stall)".to_string(),
        UsbFail::Gone => "the device has gone".to_string(),
        UsbFail::Slow => "no answer in time".to_string(),
        UsbFail::Other(text) => text.clone(),
    }
}

/// A transfer that came to nothing, as the end of the run.
fn lost(what: &str, why: UsbFail) -> Error {
    Error::Failure(match why {
        UsbFail::Stall => format!("{}: the ROM refused the request", what),
        UsbFail::Gone => {
            format!("{}: the hub is not on USB any more (its plug? its power?)", what)
        }
        UsbFail::Slow => format!("{}: the ROM did not answer in time", what),
        UsbFail::Other(text) => format!("{}: {}", what, text),
    })
}

/// A status that says no, as the end of the run.
fn told(what: &str, s: &Status) -> Error {
    let (status, state) = (status_text(s.status), state_name(s.state));
    let mut text = format!("{}: the ROM says {} (it is in {})", what, status, state);
    if s.status == 0x0B {
        text += "\nST's ROMs say that of a flash that is protected against reading and writing.\n\
                 If this one means the same: this program takes no protection off. Artery's\n\
                 ICP/ISP programmer does, and the chip is erased by it.";
    }
    Error::Failure(text)
}

/// A state in which nothing can be begun.
fn unfit(s: &Status) -> Error {
    let name = state_name(s.state);
    Error::Failure(match s.state {
        APP_IDLE | APP_DETACH => format!(
            "the device runs a program of its own (it is in {}) and is not in its ROM: this \
             program does not send it there",
            name
        ),
        MANIFEST_SYNC | MANIFEST | MANIFEST_WAIT_RESET => format!(
            "the ROM is about to start a program (it is in {}): unplug the hub, hold BOOT, and \
             plug it in again",
            name
        ),
        _ => format!("the ROM is in a state this program does not know ({})", name),
    })
}

/// The ROM of the device that is open, through its DFU interface.
struct Rom<'a> {
    w: &'a mut dyn World,
    interface: u8,
    verbose: bool,
    /// What went wrong last left the flash as it was: a command that did
    /// not get to the ROM (it does what it is sent when it is next asked
    /// for its status, and was not asked), or an error that is about what
    /// was asked (not this memory, not this address, the vendor's own: a
    /// protected flash) and not about how it went.
    not_begun: bool,
    /// Reading back found the flash to hold something else than the program.
    differs: bool,
}

impl Rom<'_> {
    fn send(&mut self, request: u8, block: u16, data: &[u8]) -> Result<(), UsbFail> {
        let setup =
            Setup { kind: TO_INTERFACE, request, value: block, index: self.interface as u16 };
        let done = self.w.usb_out(setup, data);
        if self.verbose {
            let shown = match data.len() {
                0 => "no bytes".to_string(),
                1..=16 => hex(data),
                n => format!("{} bytes", n),
            };
            let ending = match &done {
                Ok(()) => String::new(),
                Err(e) => format!(" -> {}", fail_word(e)),
            };
            self.w.say(&format!("  > {} {}: {}{}", request_name(request), block, shown, ending));
        }
        done
    }

    fn ask(&mut self, request: u8, block: u16, length: usize) -> Result<Vec<u8>, UsbFail> {
        let setup =
            Setup { kind: FROM_INTERFACE, request, value: block, index: self.interface as u16 };
        let got = self.w.usb_in(setup, length);
        if self.verbose {
            let shown = match &got {
                Ok(data) if data.len() > 16 => format!("{} bytes", data.len()),
                Ok(data) => hex(data),
                Err(e) => format!("-> {}", fail_word(e)),
            };
            self.w.say(&format!("  < {} {}: {}", request_name(request), block, shown));
        }
        got
    }

    fn status(&mut self) -> Result<Status, UsbFail> {
        let d = self.ask(GETSTATUS, 0, 6)?;
        if d.len() < 6 {
            return Err(UsbFail::Other(format!("its status has {} bytes, not 6", d.len())));
        }
        Ok(Status { status: d[0], poll_ms: u32::from_le_bytes([d[1], d[2], d[3], 0]), state: d[4] })
    }

    /// The ROM is left alone for as long as it asked: within reason, and
    /// not for no time at all while it is busy. Every status is followed by
    /// this, which is also where a run is stopped.
    fn rest(&mut self, s: &Status) -> Res<()> {
        let busy = matches!(s.state, DNLOAD_SYNC | DNBUSY);
        let ms = s.poll_ms.min(POLL_MAX).max(busy as u32);
        self.w.sleep(ms as f64 / 1000.0)
    }

    /// After a download. The ROM does what it was sent when it is asked for
    /// its status: the answer is that it is busy and for how long, and the
    /// answer after that is how it went.
    fn done(&mut self, what: &str) -> Res<()> {
        let began = self.w.now();
        loop {
            let s = self.status().map_err(|e| lost(what, e))?;
            self.rest(&s)?;
            match s.state {
                DNLOAD_IDLE if s.status == 0 => return Ok(()),
                DNLOAD_SYNC | DNBUSY if s.status == 0 => {
                    if self.w.now() - began > BUSY_MAX {
                        return failure(format!(
                            "{}: the ROM is still busy after {:.0} s",
                            what, BUSY_MAX
                        ));
                    }
                }
                _ => {
                    // errTARGET, errADDRESS, errVENDOR
                    self.not_begun = matches!(s.status, 0x01 | 0x08 | 0x0B);
                    return Err(told(what, &s));
                }
            }
        }
    }

    /// One of ST's commands: a download with block number 0.
    fn command(&mut self, command: u8, address: u32, what: &str) -> Res<()> {
        let mut bytes = vec![command];
        bytes.extend(address.to_le_bytes());
        if let Err(e) = self.send(DNLOAD, 0, &bytes) {
            self.not_begun = true;
            return Err(lost(what, e));
        }
        self.done(what)
    }

    fn write(&mut self, address: u32, data: &[u8]) -> Res<()> {
        let what = format!("writing at 0x{:08x}", address);
        self.command(SET_ADDRESS, address, &what)?;
        self.send(DNLOAD, FIRST_BLOCK, data).map_err(|e| lost(&what, e))?;
        self.done(&what)
    }

    /// The ROM brought to where a download or an upload begins (dfuIDLE),
    /// whatever somebody left it in.
    fn idle(&mut self) -> Res<()> {
        let what = "bringing the ROM to rest";
        let mut state = IDLE;
        for _ in 0..8 {
            let s = self.status().map_err(|e| lost(what, e))?;
            self.rest(&s)?;
            state = s.state;
            match s.state {
                IDLE if s.status == 0 => return Ok(()),
                // an error that somebody left: taken back
                ERROR => self.send(CLRSTATUS, 0, &[]).map_err(|e| lost(what, e))?,
                // a download or an upload that somebody left: given up
                DNLOAD_IDLE | UPLOAD_IDLE => {
                    self.send(ABORT, 0, &[]).map_err(|e| lost(what, e))?
                }
                DNLOAD_SYNC | DNBUSY => {}
                IDLE => return Err(told(what, &s)),
                _ => return Err(unfit(&s)),
            }
        }
        failure(format!("{}: it stays in {}", what, state_name(state)))
    }

    /// The flash read and compared with what was written. Only when every
    /// piece is written: a ROM that erased more than it was asked to would
    /// show here, and not piece by piece.
    fn compare(&mut self, image: &[u8], chunk: usize) -> Res<()> {
        let what = "reading the flash back";
        self.command(SET_ADDRESS, FLASH_BASE, what)?;
        // (the address was a download; a read begins where none is under way)
        self.send(ABORT, 0, &[]).map_err(|e| lost(what, e))?;
        let pieces = image.len().div_ceil(chunk);
        for (i, want) in image.chunks(chunk).enumerate() {
            self.w.progress(&format!("reading back, piece {} of {}", i + 1, pieces));
            let at = FLASH_BASE as usize + i * chunk;
            let got = self
                .ask(UPLOAD, FIRST_BLOCK + i as u16, want.len())
                .map_err(|e| lost(&format!("reading back at 0x{:08x}", at), e))?;
            if got.len() != want.len() {
                return failure(format!(
                    "reading back at 0x{:08x}: the ROM gave {} bytes of the {} it was asked for",
                    at,
                    got.len(),
                    want.len()
                ));
            }
            if let Some(n) = (0..want.len()).find(|&n| got[n] != want[n]) {
                self.differs = true;
                return failure(format!(
                    "what the flash holds is not what was written: at 0x{:08x} it reads 0x{:02x}, \
                     the program has 0x{:02x}",
                    at + n,
                    got[n],
                    want[n]
                ));
            }
            self.w.sleep(0.0)?;
        }
        // (all of it was read and is the same: whatever becomes of this
        // request, that stands, and starting the program finds out the rest)
        let _ = self.send(ABORT, 0, &[]);
        Ok(())
    }

    /// The ROM told to start what is in the flash: a download of nothing.
    /// It goes when it is next asked for its status, and the answer to
    /// that is dfuMANIFEST, or none from a chip that has gone already.
    fn leave(&mut self) -> Res<()> {
        let what = "starting the program";
        self.command(SET_ADDRESS, FLASH_BASE, what)?;
        self.send(DNLOAD, FIRST_BLOCK, &[]).map_err(|e| lost(what, e))?;
        match self.status() {
            Ok(s) if s.status != 0 || s.state == ERROR => Err(told(what, &s)),
            _ => Ok(()),
        }
    }
}

// ------------------------------------------------------------ what it says ---

/// One of the device's descriptors of text. None: it has none there, or
/// does not give it. A device that has gone is an error, and not one that
/// has nothing to say.
fn text_descriptor(w: &mut dyn World, index: u8, language: u16) -> Res<Option<Vec<u8>>> {
    let setup = Setup {
        kind: FROM_DEVICE,
        request: GET_DESCRIPTOR,
        value: STRING_DESCRIPTOR | index as u16,
        index: language,
    };
    match w.usb_in(setup, 255) {
        Ok(d) if d.len() >= 2 && d[1] == 3 => Ok(Some(d)),
        Err(UsbFail::Gone) => Err(lost("asking it what it is", UsbFail::Gone)),
        _ => Ok(None),
    }
}

/// The language the device's strings are asked for in: its first, or
/// American English from one that does not say.
fn language(w: &mut dyn World) -> Res<u16> {
    Ok(match text_descriptor(w, 0, 0)? {
        Some(d) if d.len() >= 4 => u16::from_le_bytes([d[2], d[3]]),
        _ => 0x0409,
    })
}

/// One of the device's strings, if it has it.
fn string(w: &mut dyn World, language: u16, index: u8) -> Res<Option<String>> {
    if index == 0 {
        return Ok(None);
    }
    let Some(d) = text_descriptor(w, index, language)? else { return Ok(None) };
    let end = (d[0] as usize).clamp(2, d.len());
    let units: Vec<u16> =
        d[2..end].chunks_exact(2).map(|pair| u16::from_le_bytes([pair[0], pair[1]])).collect();
    let text = String::from_utf16_lossy(&units);
    // (a string that C code made may count its end in: that is no part of it)
    let text = text.trim_end_matches('\0');
    Ok(Some(text.chars().map(|c| if c.is_control() { '?' } else { c }).collect()))
}

const HOW_THERE: &str = "\
To get it there: unplug the hub, hold its BOOT button down, and plug its socket
marked USB into the computer. The button can be let go then.";

/// The one device that is the hub in its ROM, and its DFU interface.
fn find(w: &mut dyn World, opt: &Opt, all: &[UsbDevice]) -> Res<(UsbDevice, Shape)> {
    let wanted = |d: &UsbDevice| match opt.device {
        Some(named) => (d.vendor, d.product) == named,
        None => d.vendor == ARTERY,
    };
    let mut found = Vec::new();
    let mut plain = Vec::new(); // what was named, and takes no programs
    let mut others = Vec::new(); // what takes programs, and was not named
    for d in all {
        match (wanted(d), shape(&d.descriptors)) {
            (true, Some(shape)) => found.push((d.clone(), shape)),
            (true, None) => plain.push(d),
            (false, Some(shape)) if shape.protocol == 2 => others.push(d),
            _ => {}
        }
    }
    let list = |devices: &[&UsbDevice]| {
        let each: Vec<String> =
            devices.iter().map(|d| format!("{} at {}", ids(d), d.place)).collect();
        each.join(", ")
    };
    if found.len() > 1 {
        let devices: Vec<&UsbDevice> = found.iter().map(|(d, _)| d).collect();
        return failure(format!(
            "more than one device could be the hub in its ROM: {}. Unplug all but one",
            list(&devices)
        ));
    }
    if let Some(one) = found.pop() {
        return Ok(one);
    }
    if opt.check {
        ask_any(w, all);
    }
    let mut text = match opt.device {
        Some((vendor, product)) if !plain.is_empty() => format!(
            "the device {:04x}:{:04x} at {} does not take programs over USB: it has no DFU \
             interface",
            vendor, product, plain[0].place
        ),
        Some((vendor, product)) => format!("no device {:04x}:{:04x} is on USB.", vendor, product),
        None => format!(
            "no hub in its ROM is on USB: no device of Artery's ({:04x}:...) that takes programs.",
            ARTERY
        ),
    };
    if opt.device.is_none() || plain.is_empty() {
        text = format!("{}\n{}", text, HOW_THERE);
    }
    if all.iter().any(|d| (d.vendor, d.product) == HUB_RUNS) {
        text += "\nThe hub that is plugged in runs its program. `bootloader hub` on its console\n\
                 puts it into its ROM without the button; and a newer program for a hub that\n\
                 runs goes through itself: pianotool update.";
    }
    if !others.is_empty() && opt.device.is_none() {
        text += &format!(
            "\nWhat else here takes programs over USB: {}.\n\
             If that is the hub's chip under another name, --device says so.",
            list(&others)
        );
    }
    failure(text)
}

/// With no ROM to look at: is this computer's USB this program's to use?
/// A device is asked what it is, by the call a ROM is asked with, and the
/// answer is held against what the system has of it.
fn ask_any(w: &mut dyn World, all: &[UsbDevice]) {
    let Some(d) = all.iter().find(|d| d.vendor == ROOT_HUB).or(all.first()) else {
        w.say("this computer lists no USB devices at all");
        return;
    };
    let name = format!("{} at {}", ids(d), d.place);
    if let Err(e) = w.usb_open(d) {
        let why = match e {
            Error::Failure(text) => text,
            _ => "it cannot be opened".to_string(),
        };
        w.say(&format!("this computer's USB is not this program's to use: {}", why));
        return;
    }
    let setup =
        Setup { kind: FROM_DEVICE, request: GET_DESCRIPTOR, value: DEVICE_DESCRIPTOR, index: 0 };
    let got = w.usb_in(setup, 18);
    w.usb_close();
    w.say(&match got {
        Ok(bytes) if d.descriptors.starts_with(&bytes) && bytes.len() == 18 => format!(
            "this computer's USB answers this program: its device {} says what it is, and that \
             is what the system has of it",
            name
        ),
        Ok(bytes) => format!(
            "this computer's device {} was asked what it is, and said something else than the \
             system has of it: {}",
            name,
            hex(&bytes)
        ),
        Err(e) => format!(
            "this computer's device {} was asked what it is: {}",
            name,
            fail_word(&e)
        ),
    });
}

// ----------------------------------------------------------------- the work ---

/// What a run that ended early has made of the flash.
#[derive(Clone, Copy, PartialEq)]
enum Flash {
    /// Nothing: it is as it was.
    AsItWas,
    /// Erased, in part at least, and not written to the end.
    Torn,
    /// Written to the end, and not read back to the end.
    Unread,
}

enum Outcome {
    Looked,
    Stays,
    Started,
    /// The ROM would not start the program, and why.
    NotStarted(String),
}

/// With the device open: all that is done to it.
fn with_rom(
    w: &mut dyn World,
    opt: &Opt,
    device: &UsbDevice,
    shape: &Shape,
    image: &[u8],
    made: &mut Flash,
) -> Res<Outcome> {
    let language = language(w)?;
    let product = string(w, language, device.descriptors[15])?;
    w.say(&format!(
        "the hub's chip in its ROM: USB {} at {}{}",
        ids(device),
        device.place,
        product.map(|p| format!(", \"{}\"", p)).unwrap_or_default()
    ));
    if opt.verbose {
        // all it says of itself, for somebody who has to find out why not
        w.say(&format!("  its descriptors: {}", hex(&device.descriptors)));
        for &(alt, index) in &shape.alts {
            let name = string(w, language, index)?;
            w.say(&format!("  its memory {}: {}", alt, name.as_deref().unwrap_or("(no name)")));
        }
    }

    let Some((attributes, transfer, version)) = shape.functional else {
        return failure(
            "it does not say how it takes a program (no DFU functional descriptor), and this \
             program does not guess",
        );
    };
    if version != 0x011a {
        return failure(format!(
            "it speaks DFU {:x}.{:02x}, which has no addresses and no erasing. This program \
             speaks ST's kind, 1.1a, as the ROMs of such chips do",
            version >> 8,
            version & 0xff
        ));
    }
    if attributes & 1 == 0 {
        return failure("it says of itself that it takes no programs");
    }
    if transfer < 64 {
        return failure(format!(
            "it says that it takes {} bytes at once, which cannot be right",
            transfer
        ));
    }
    let chunk = transfer.min(MOST_AT_ONCE);
    let reads = if attributes & 2 == 0 {
        Err("this ROM does not give its flash to read; it says so of itself".to_string())
    } else if transfer > MOST_AT_ONCE {
        Err(format!(
            "the ROM reads in pieces of {} bytes, and Linux lets this program ask for {} at once",
            transfer, MOST_AT_ONCE
        ))
    } else {
        Ok(())
    };

    // Which of its memories is the flash: each has a name that says where it is.
    let mut chosen = None;
    let mut named = Vec::new();
    // (those that begin as such a name does, and are none that can be read)
    let mut unread: Vec<(u8, String)> = Vec::new();
    for &(alt, index) in &shape.alts {
        let Some(name) = string(w, language, index)? else { continue };
        let name = name.trim().to_string();
        match layout(&name) {
            Some(regions) => {
                let base = FLASH_BASE as u64;
                let here = regions.iter().any(|r| r.start as u64 <= base && base < r.end());
                if chosen.is_none() && here {
                    chosen = Some((alt, regions));
                    w.say(&format!("its flash, in its own words: {}", name));
                }
                named.push(name);
            }
            None if name.starts_with('@') => unread.push((alt, name)),
            None => {}
        }
    }
    let (alt, regions) = match chosen {
        Some(chosen) => chosen,
        None if unread.is_empty() && !named.is_empty() => {
            return failure(format!(
                "none of its memories is at 0x{:08x}: {}",
                FLASH_BASE,
                named.join("; ")
            ))
        }
        // It does not say, or not so that it can be read here. What is
        // erased is not guessed at: somebody has to say that this is the
        // chip whose flash is known.
        None => {
            let names: Vec<&str> = unread.iter().map(|(_, name)| name.as_str()).collect();
            let what = if names.is_empty() {
                "it does not say how its flash is laid out".to_string()
            } else {
                format!(
                    "what it says of its flash is not written as this program can read it: {}",
                    names.join("; ")
                )
            };
            let ours = format!(
                "the AT32F405RC's, {} sectors of {} bytes from 0x{:08x}",
                SECTORS, SECTOR, FLASH_BASE
            );
            if !opt.assume_layout {
                return failure(format!(
                    "{}.\nNothing is erased on a guess. If this is the hub's chip, \
                     --assume-layout takes\nits flash to be {}.",
                    what, ours
                ));
            }
            w.say(&what);
            w.say(&format!("taken to be {} (--assume-layout)", ours));
            let all = Region {
                start: FLASH_BASE,
                sectors: SECTORS,
                sector: SECTOR,
                erasable: true,
                writable: true,
            };
            (unread.first().map_or(shape.alts[0].0, |&(alt, _)| alt), vec![all])
        }
    };
    let sectors = match sectors_for(&regions, FLASH_BASE, image.len()) {
        Ok(sectors) => sectors,
        Err(why) => return failure(format!("the file does not go into this chip: {}", why)),
    };
    let last = FLASH_BASE as usize + image.len() - 1;
    w.say(&format!(
        "the file's part of it: {} sectors, 0x{:08x} to 0x{:08x}, in pieces of {} bytes{}",
        sectors.len(),
        FLASH_BASE,
        last,
        chunk,
        if reads.is_ok() { ", and read back" } else { "" }
    ));

    w.usb_claim(shape.interface)?;
    w.usb_alt(shape.interface, alt)?;
    let interface = shape.interface;
    let mut rom = Rom { w, interface, verbose: opt.verbose, not_begun: false, differs: false };
    let first = rom.status().map_err(|e| lost("asking the ROM how it is", e))?;
    if matches!(first.state, APP_IDLE | APP_DETACH) {
        return Err(unfit(&first));
    }
    rom.w.say(&format!(
        "the ROM answers: it is in {}, {}",
        state_name(first.state),
        status_text(first.status)
    ));
    if opt.check {
        rom.w.say("--check: nothing was changed");
        return Ok(Outcome::Looked);
    }
    rom.rest(&first)?;
    rom.idle()?;

    let mut began = rom.w.now();
    for (i, &at) in sectors.iter().enumerate() {
        rom.w.progress(&format!("erasing sector {} of {}", i + 1, sectors.len()));
        *made = Flash::Torn;
        let erased = rom.command(ERASE, at, &format!("erasing the sector at 0x{:08x}", at));
        if i == 0 && erased.is_err() && rom.not_begun {
            *made = Flash::AsItWas;
        }
        erased?;
    }
    let took = rom.w.now() - began;
    rom.w.say(&format!(
        "erased {} sectors, 0x{:08x} to 0x{:08x} ({:.1} s)",
        sectors.len(),
        FLASH_BASE,
        last,
        took
    ));

    began = rom.w.now();
    let mut done = 0;
    for piece in image.chunks(chunk) {
        rom.w.progress(&format!("writing {} of {} bytes", done, image.len()));
        rom.write(FLASH_BASE + done as u32, piece)?;
        done += piece.len();
    }
    let took = rom.w.now() - began;
    rom.w.say(&format!("wrote {} bytes ({:.1} s)", done, took));

    if !opt.verify {
        rom.w.say("not read back (--no-verify)");
    } else if let Err(why) = reads {
        rom.w.say(&format!("not read back: {}", why));
    } else {
        began = rom.w.now();
        *made = Flash::Unread;
        let compared = rom.compare(image, chunk);
        if rom.differs {
            *made = Flash::Torn;
        }
        compared?;
        let took = rom.w.now() - began;
        rom.w.say(&format!("read back {} bytes: the same ({:.1} s)", image.len(), took));
    }
    *made = Flash::AsItWas; // (as it is to be, now: nothing is left to say of it)

    if opt.go == "stay" {
        return Ok(Outcome::Stays);
    }
    match rom.leave() {
        Ok(()) => Ok(Outcome::Started),
        Err(Error::Failure(why)) => Ok(Outcome::NotStarted(why)),
        Err(other) => Err(other),
    }
}

const REPLUG: &str = "unplug the hub and plug it in again, without the button";

fn work(w: &mut dyn World, opt: &Opt, image: &[u8], made: &mut Flash) -> Res<()> {
    let all = w.usb_list()?;
    let (device, shape) = find(w, opt, &all)?;
    w.usb_open(&device)?;
    let outcome = with_rom(w, opt, &device, &shape, image, made);
    w.usb_close();
    match outcome? {
        Outcome::Looked => {}
        Outcome::Stays => w.say(&format!(
            "the hub stays in its ROM (--go stay). To start its program: {}",
            REPLUG
        )),
        Outcome::NotStarted(why) => w.say(&format!(
            "The program is in the flash. The ROM did not start it ({}): {}.",
            why, REPLUG
        )),
        Outcome::Started => {
            w.say("the ROM starts the program");
            w.progress("waiting for the hub");
            let until = w.now() + BACK_WAIT;
            loop {
                if let Ok(port) = w.find_hub() {
                    w.say(&format!("the hub runs its program: its serial port is {}", port));
                    break;
                }
                if w.now() >= until {
                    w.say(&format!(
                        "The program is in the flash, and no hub has shown up within {:.0} s: {}.",
                        BACK_WAIT, REPLUG
                    ));
                    break;
                }
                w.sleep(BACK_POLL)?;
            }
        }
    }
    Ok(())
}

// ------------------------------------------------------------ the command ---

pub const USAGE: &str = "\
[-h] [--check] [--device VVVV:PPPP] [--go {jump,stay}]
       [--no-verify] [--assume-layout] [-v] [image]";

pub const HELP: &str = "\
The hub's first program, over USB: for a hub whose chip is in its ROM
bootloader. It is there when the hub's BOOT button is held down while its
socket marked USB is plugged into the computer. (A hub that runs a program
gets a newer one through itself: pianotool update.)

Every sector the file covers is erased, the file is written, read back and
compared, and the ROM is told to start it. The chip's last sector, the
hub's settings, is left as it is.

positional arguments:
  image               the hub's factory file: bootloader and program
                      (default: the one inside this program)

options:
  -h, --help          show this help message and exit
  --check             look at the file, at the ROM if one is there, and
                      otherwise at whether this computer's USB can be used;
                      change nothing
  --device VVVV:PPPP  the USB ID of the chip's ROM (default: any device of
                      Artery's, 2e3c, that takes programs; this chip's ROM
                      is reported as 2e3c:df11)
  --go {jump,stay}    afterwards: have the ROM start what was written
                      (default), or leave the hub in its ROM
  --no-verify         do not read the program back
  --assume-layout     for a ROM that does not say how its flash is laid out,
                      or not so that it can be read here: take the flash to
                      be the AT32F405RC's, 128 sectors of 2048 bytes from
                      0x08000000. Without this such a ROM is left alone
  -v, --verbose       show every request to the ROM and its answer

No hub has been here to try this on. What it does is what
  dfu-util -a 0 -d 2e3c:df11 -s 0x08000000:leave -D hub_factory.bin
does, which is the other way if this one fails.";

/// What the messages call the file when none was named.
pub const BUILT_IN: &str = "the hub's factory file inside this program";

fn usb_id(text: &str) -> Option<(u16, u16)> {
    let (vendor, product) = text.split_once(':')?;
    let number = |digits: &str| {
        let fits = (1..=4).contains(&digits.len()) && digits.bytes().all(|b| b.is_ascii_hexdigit());
        if fits { u16::from_str_radix(digits, 16).ok() } else { None }
    };
    Some((number(vendor)?, number(product)?))
}

/// The options, and the file's path if one was named.
pub fn parse(argv: &[String]) -> Result<(Opt, Option<String>), ArgError> {
    let mut opt = Opt {
        image: BUILT_IN.to_string(),
        check: false,
        device: None,
        go: "jump".to_string(),
        verify: true,
        assume_layout: false,
        verbose: false,
    };
    let mut file = None;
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
                "--check" => opt.check = true,
                "--device" => {
                    let value = args.value("--device")?;
                    let Some(named) = usb_id(&value) else {
                        return Err(ArgError::Bad(format!(
                            "argument --device: a USB ID is two numbers in hex, the vendor's and \
                             the product's, as in 2e3c:df11; not '{}'",
                            value
                        )));
                    };
                    opt.device = Some(named);
                }
                "--go" => opt.go = args.choice("--go", &["jump", "stay"])?,
                "--no-verify" => opt.verify = false,
                "--assume-layout" => opt.assume_layout = true,
                "-v" | "--verbose" => opt.verbose = true,
                _ => return Err(unknown(&name)),
            },
        }
    }
    if let Some(path) = &file {
        opt.image = path.clone();
    }
    Ok((opt, file))
}

const TORN: &str = "\
The hub's flash was being written anew and is not whole now: it holds neither
the program it had nor all of this one. The ROM is not in the flash and is as
it was: unplug the hub, hold BOOT, plug it in, and run this once more.";

const UNREAD: &str = "\
All of the program was written, and it was not read back to its end: whether
the flash holds it as it was sent is not known. To know: unplug the hub, hold
BOOT, plug it in, and run this once more.";

/// `file`: the path that was named, or None for the file inside this program.
pub fn run(w: &mut dyn World, opt: &Opt, file: Option<&str>, built_in: &[u8]) -> i32 {
    let mut made = Flash::AsItWas;
    let result = (|| -> Res<()> {
        let data = match file {
            Some(path) => flash::read_file(path)?,
            None => built_in.to_vec(),
        };
        let program = check_file(&opt.image, &data)?;
        w.say(&format!(
            "program: {}, {} bytes: the bootloader, and in slot A the hub's program, version \
             {:04x}, crc {:08x}",
            opt.image,
            data.len(),
            program.version,
            program.crc
        ));
        work(w, opt, &data, &mut made)
    })();
    let code = flash::ending(w, result);
    match made {
        Flash::AsItWas => {}
        Flash::Torn => w.say(TORN),
        Flash::Unread => w.say(UNREAD),
    }
    code
}
