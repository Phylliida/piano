//! What the work is done through: the hub's serial port, the clock, the
//! person in front of it, and the USB devices of the computer.
//!
//! The flashing and updating code (flash.rs, update.rs) is a port of
//! tools/flash_tile.py and tools/update.py, and it reaches everything
//! outside itself through a `World`. There are three: the real one
//! (posix.rs), the page's (a job's lines go to the browser), and the
//! tests' (served.rs), where the Python tests' imitation hub is the port
//! and their clock is the clock.

/// Why something stopped. The Python scripts' exceptions.
#[derive(Debug, Clone)]
pub enum Error {
    /// What went wrong, in words for the person at the keyboard.
    Failure(String),
    /// A `Failure`: the ROM answered NACK. True if that was to the command
    /// itself, which is how it refuses a command that the chip's access
    /// protection forbids.
    Refused(String, bool),
    /// Not enough came in the time allowed.
    NoAnswer,
    /// The console answered `error: ...`; the lines before that.
    Hub(String, Vec<String>),
    /// Ctrl-C, or the page's stop button.
    Stop,
    /// A question, and nobody there to answer.
    Eof,
    /// The system refused something on the port, in its words.
    Os(String),
}

pub type Res<T> = Result<T, Error>;

impl Error {
    /// The text of a `Failure`, of either kind.
    pub fn failure(&self) -> Option<&str> {
        match self {
            Error::Failure(text) | Error::Refused(text, _) => Some(text),
            _ => None,
        }
    }
}

pub fn failure<T>(text: impl Into<String>) -> Res<T> {
    Err(Error::Failure(text.into()))
}

/// A HubError in one line: what the console printed, or its `error:`.
pub fn said(text: &str, lines: &[String]) -> String {
    let printed = lines.join("; ");
    if printed.is_empty() {
        text.to_string()
    } else {
        printed
    }
}

/// A USB device, as the system lists it.
#[derive(Debug, Clone, PartialEq)]
pub struct UsbDevice {
    pub bus: u32,
    pub address: u32,
    pub vendor: u16,
    pub product: u16,
    /// Where it is plugged in, in the system's words ("1-2.3").
    pub place: String,
    /// Its descriptors as the system read them when it was plugged in: the
    /// device's, and then each configuration's with all that belongs to it.
    pub descriptors: Vec<u8>,
}

/// The head of a control transfer: whom it is for and which way it goes
/// (bmRequestType), what is asked (bRequest), and the two numbers that go
/// with it (wValue, wIndex).
#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Setup {
    pub kind: u8,
    pub request: u8,
    pub value: u16,
    pub index: u16,
}

/// Why a control transfer came to nothing.
#[derive(Debug, Clone, PartialEq)]
pub enum UsbFail {
    /// The device refused it (it answered STALL).
    Stall,
    /// The device is there no more.
    Gone,
    /// No answer in the time a transfer has.
    Slow,
    /// Something else, in the system's words.
    Other(String),
}

const NO_USB: &str = "this has no USB devices to work on";

pub trait World {
    /// The serial port of the hub that is plugged in.
    fn find_hub(&mut self) -> Res<String>;
    fn open(&mut self, name: &str) -> Res<()>;
    fn close(&mut self);
    fn write(&mut self, data: &[u8]) -> Res<()>;
    /// What has arrived, waiting up to `wait` seconds for the first byte.
    fn read(&mut self, wait: f64) -> Res<Vec<u8>>;
    fn set_dtr(&mut self, on: bool) -> Res<()>;

    /// Seconds, from a clock that only goes forward.
    fn now(&mut self) -> f64;
    fn sleep(&mut self, seconds: f64) -> Res<()>;

    /// A line for the person to read.
    fn say(&mut self, text: &str);
    /// A line that the next one overwrites, where that can be done.
    fn progress(&mut self, text: &str);
    /// A question; the line that was typed.
    fn prompt(&mut self, text: &str) -> Res<String>;

    /// Has the end been asked for, in the gentle way (Ctrl-C once, where
    /// the world has it so)? What runs for as long as it is let looks
    /// here, and ends tidily. Asked for a second time, this is
    /// `Error::Stop`, like every wait from then on.
    fn stop(&mut self) -> Res<bool> {
        Ok(false)
    }

    // USB, for the one thing that cannot go through the hub's serial port:
    // the hub's own first program (dfu.rs). One device is open at a time,
    // and what was claimed of it is given back when it is closed.

    /// The USB devices that are plugged in.
    fn usb_list(&mut self) -> Res<Vec<UsbDevice>> {
        failure(NO_USB)
    }
    fn usb_open(&mut self, _device: &UsbDevice) -> Res<()> {
        failure(NO_USB)
    }
    fn usb_close(&mut self) {}
    /// This interface of the open device is this program's from here on.
    fn usb_claim(&mut self, _interface: u8) -> Res<()> {
        failure(NO_USB)
    }
    /// Which of its alternate settings an interface is in.
    fn usb_alt(&mut self, _interface: u8, _alt: u8) -> Res<()> {
        failure(NO_USB)
    }
    /// A control transfer with `data` going to the device.
    fn usb_out(&mut self, _setup: Setup, _data: &[u8]) -> Result<(), UsbFail> {
        Err(UsbFail::Other(NO_USB.to_string()))
    }
    /// A control transfer for up to `length` bytes from the device.
    fn usb_in(&mut self, _setup: Setup, _length: usize) -> Result<Vec<u8>, UsbFail> {
        Err(UsbFail::Other(NO_USB.to_string()))
    }
}

/// A lock, whatever became of the thread that had it last: what it guards
/// is whole after every call that is made under it.
pub fn lock<T>(of: &std::sync::Mutex<T>) -> std::sync::MutexGuard<'_, T> {
    of.lock().unwrap_or_else(|e| e.into_inner())
}

/// A line of the scripts', for somebody who has this program and not them:
/// what a script and a file of the build are called here. The tests see the
/// lines as the scripts say them (served.rs), so this is for the real worlds.
pub fn ours(text: &str) -> String {
    const NAMES: [(&str, &str); 10] = [
        // (the hub's first program is `pianotool hub` here, with the file inside)
        (
            "The hub needs build/hub/hub_factory.bin once, over USB\nDFU (firmware/README.md).",
            "The hub needs its first program once more, over USB:\npianotool hub.",
        ),
        (
            "It needs\n    build/hub/hub_factory.bin once, over USB DFU (firmware/README.md)",
            "It needs\n    its first program once, over USB: pianotool hub",
        ),
        (
            "build/hub/hub_factory.bin over USB DFU is what is left\n(firmware/README.md).",
            "its first program over USB is what is left:\npianotool hub.",
        ),
        ("tools/update.py", "pianotool update"),
        ("tools/flash_tile.py", "pianotool flash"),
        ("this script", "this program"),
        ("this\nscript", "this\nprogram"),
        ("the script", "the program"),
        ("the factory file, build/tile/tile_factory.bin", "the factory file, which it has inside"),
        ("build/tile/tile_factory.bin", "the tile's factory file"),
    ];
    let mut text = text.to_string();
    for (theirs, ours) in NAMES {
        text = text.replace(theirs, ours);
    }
    text
}

/// The system's words for an error number, as the C library on a desktop
/// has them (the one in this program, musl, words some differently, and
/// the Python scripts' messages are the ones the documents quote).
pub fn strerror(errno: i32) -> String {
    let text = match errno {
        1 => "Operation not permitted",
        2 => "No such file or directory",
        4 => "Interrupted system call",
        5 => "Input/output error",
        6 => "No such device or address",
        9 => "Bad file descriptor",
        11 => "Resource temporarily unavailable",
        12 => "Cannot allocate memory",
        13 => "Permission denied",
        16 => "Device or resource busy",
        19 => "No such device",
        20 => "Not a directory",
        21 => "Is a directory",
        22 => "Invalid argument",
        24 => "Too many open files",
        25 => "Inappropriate ioctl for device",
        28 => "No space left on device",
        32 => "Broken pipe",
        62 => "Timer expired",
        71 => "Protocol error",
        75 => "Value too large for defined data type",
        84 => "Invalid or incomplete multibyte or wide character",
        98 => "Address already in use",
        108 => "Cannot send after transport endpoint shutdown",
        110 => "Connection timed out",
        _ => return format!("error {}", errno),
    };
    text.to_string()
}

pub fn io_text(e: &std::io::Error) -> String {
    match e.raw_os_error() {
        Some(n) => strerror(n),
        None => e.to_string(),
    }
}

/// A line taken apart from the left, piece by piece: what the Python
/// scripts do with regular expressions. Every taker moves on only if it
/// finds its piece.
pub struct Scan<'a> {
    s: &'a str,
    at: usize,
}

impl<'a> Scan<'a> {
    pub fn new(s: &'a str) -> Scan<'a> {
        Scan { s, at: 0 }
    }

    fn run(&mut self, min: usize, max: usize, fits: impl Fn(u8) -> bool) -> Option<&'a str> {
        let b = self.s.as_bytes();
        let mut n = 0;
        while n < max && self.at + n < b.len() && fits(b[self.at + n]) {
            n += 1;
        }
        if n < min {
            return None;
        }
        let piece = &self.s[self.at..self.at + n];
        self.at += n;
        Some(piece)
    }

    /// These very characters.
    pub fn lit(&mut self, text: &str) -> bool {
        if self.s[self.at..].starts_with(text) {
            self.at += text.len();
            true
        } else {
            false
        }
    }

    /// These very characters, for a `?` to stop at where they are not.
    pub fn must(&mut self, text: &str) -> Option<()> {
        self.lit(text).then_some(())
    }

    /// `\d+`
    pub fn digits(&mut self) -> Option<&'a str> {
        self.run(1, usize::MAX, |c| c.is_ascii_digit())
    }

    /// `\d+`, as a number.
    pub fn number(&mut self) -> Option<u64> {
        let from = self.at;
        let n = self.digits().and_then(|d| d.parse().ok());
        if n.is_none() {
            self.at = from;
        }
        n
    }

    /// `-?\d+`, as a number.
    pub fn int(&mut self) -> Option<i64> {
        let from = self.at;
        let minus = self.lit("-");
        match self.number() {
            Some(n) if n <= i64::MAX as u64 => Some(if minus { -(n as i64) } else { n as i64 }),
            _ => {
                self.at = from;
                None
            }
        }
    }

    /// `[0-9a-f]{n}`
    pub fn hex(&mut self, n: usize) -> Option<&'a str> {
        self.run(n, n, |c| c.is_ascii_digit() || (b'a'..=b'f').contains(&c))
    }

    /// `\w+`
    pub fn word(&mut self) -> Option<&'a str> {
        self.run(1, usize::MAX, |c| c.is_ascii_alphanumeric() || c == b'_')
    }

    /// One character out of `set`.
    pub fn one(&mut self, set: &str) -> Option<char> {
        let c = self.s[self.at..].chars().next()?;
        if set.contains(c) {
            self.at += c.len_utf8();
            Some(c)
        } else {
            None
        }
    }

    pub fn rest(&self) -> &'a str {
        &self.s[self.at..]
    }

    pub fn end(&self) -> bool {
        self.at == self.s.len()
    }
}
