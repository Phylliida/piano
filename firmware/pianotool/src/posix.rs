//! The real world: the hub's serial port by termios, the computer's clock,
//! and a terminal with a person at it.
//!
//! The port and the search for it are tools/flash_tile.py's PosixPort,
//! open_port and find_hub; the terminal is its Out. Ctrl-C is what
//! KeyboardInterrupt is there: the work stops at its next wait, and what
//! tidies up after it runs all the same.
//!
//! No crate, so the few things Rust's library does not reach are declared
//! here as the C library has them. The numbers are Linux's on x86-64.

use std::fs::{File, OpenOptions};
use std::io::{self, IsTerminal, Read, Write};
use std::mem::ManuallyDrop;
use std::os::fd::{AsRawFd, FromRawFd};
use std::os::raw::{c_int, c_ulong};
use std::os::unix::fs::OpenOptionsExt;
use std::sync::atomic::{AtomicBool, AtomicI32, Ordering};
use std::time::{Duration, Instant};

use crate::world::{failure, io_text, ours, Error, Res, World};

#[cfg(not(all(target_os = "linux", target_arch = "x86_64")))]
compile_error!("posix.rs has Linux's numbers for x86-64, and has been built for nothing else");

const O_NOCTTY: c_int = 0o400;
const O_NONBLOCK: c_int = 0o4000;
const O_CLOEXEC: c_int = 0o2000000;

const POLLIN: i16 = 1;
const POLLOUT: i16 = 4;
const POLLERR: i16 = 8;
const POLLHUP: i16 = 16;

const CSIZE: u32 = 0o60;
const CS8: u32 = 0o60;
const CSTOPB: u32 = 0o100;
const CREAD: u32 = 0o200;
const PARENB: u32 = 0o400;
const CLOCAL: u32 = 0o4000;
const CRTSCTS: u32 = 0o20000000000;
const B115200: u32 = 0o10002;
const VTIME: usize = 5;
const VMIN: usize = 6;
const TCSANOW: c_int = 0;
const TCIOFLUSH: c_int = 2;

const TIOCMBIS: c_ulong = 0x5416;
const TIOCMBIC: c_ulong = 0x5417;
const TIOCM_DTR: c_int = 0x002;

const SIGINT: c_int = 2;
const SIGTERM: c_int = 15;
const EIO: i32 = 5;
const EACCES: i32 = 13;

/// The hub's USB vendor and product ID (hub/usb.c).
const HUB_USB_ID: (u32, u32) = (0x1209, 0x0001);

#[repr(C)]
struct PollFd {
    fd: c_int,
    events: i16,
    revents: i16,
}

/// The C library's struct termios, which is not the kernel's.
#[repr(C)]
struct Termios {
    iflag: u32,
    oflag: u32,
    cflag: u32,
    lflag: u32,
    line: u8,
    cc: [u8; 32],
    ispeed: u32,
    ospeed: u32,
}

extern "C" {
    fn poll(fds: *mut PollFd, count: c_ulong, ms: c_int) -> c_int;
    fn tcgetattr(fd: c_int, to: *mut Termios) -> c_int;
    fn tcsetattr(fd: c_int, when: c_int, from: *const Termios) -> c_int;
    fn tcflush(fd: c_int, which: c_int) -> c_int;
    fn cfsetispeed(of: *mut Termios, speed: u32) -> c_int;
    fn cfsetospeed(of: *mut Termios, speed: u32) -> c_int;
    // the request is an int in one C library and a long in the other;
    // either reads these small numbers right
    fn ioctl(fd: c_int, request: c_ulong, ...) -> c_int;
    fn signal(number: c_int, handler: usize) -> usize;
    fn pipe2(ends: *mut c_int, flags: c_int) -> c_int;
    fn read(fd: c_int, to: *mut u8, count: usize) -> isize;
    fn write(fd: c_int, from: *const u8, count: usize) -> isize;
    fn __errno_location() -> *mut c_int;
}

// ----------------------------------------------------------------- Ctrl-C ---

/// Ctrl-C comes through a pipe: the signal's handler writes a byte into
/// it, and every wait watches the other end. So a Ctrl-C between two waits
/// is not lost, and none is ever waited out. -1: Ctrl-C is not caught.
static STOP_IN: AtomicI32 = AtomicI32::new(-1);
static STOP_OUT: AtomicI32 = AtomicI32::new(-1);

extern "C" fn on_interrupt(_: c_int) {
    // what a handler may do, and no more: one write, and the error number
    // of whatever it interrupted left as it was
    unsafe {
        let errno = *__errno_location();
        write(STOP_IN.load(Ordering::Relaxed), b"!".as_ptr(), 1);
        *__errno_location() = errno;
    }
}

/// From here on Ctrl-C does not end the program: it ends the wait the
/// program is in, or its next one, with `Error::Stop`.
pub fn catch_interrupt() {
    let mut ends: [c_int; 2] = [-1, -1];
    unsafe {
        if pipe2(ends.as_mut_ptr(), O_NONBLOCK | O_CLOEXEC) < 0 {
            return; // then Ctrl-C ends the program, as it did
        }
        STOP_OUT.store(ends[0], Ordering::Relaxed);
        STOP_IN.store(ends[1], Ordering::Relaxed);
        signal(SIGINT, on_interrupt as extern "C" fn(c_int) as usize);
    }
}

/// Ctrl-C is taken gently: the first one ends no wait.
static GENTLE: AtomicBool = AtomicBool::new(false);
/// Taken gently, it has come once.
static ASKED: AtomicBool = AtomicBool::new(false);

/// For what runs until it is told to end, and has things to put back
/// then: the first Ctrl-C ends no wait, `Real::stop` says that it came.
/// The second is a Ctrl-C as `catch_interrupt` has it. The system's own
/// way of asking a program to end (SIGTERM) counts as a Ctrl-C here.
pub fn catch_interrupt_gently() {
    catch_interrupt();
    if STOP_IN.load(Ordering::Relaxed) < 0 {
        return;
    }
    GENTLE.store(true, Ordering::Relaxed);
    unsafe { signal(SIGTERM, on_interrupt as extern "C" fn(c_int) as usize) };
}

/// Wait until one of `fds` has what is asked of it, or `seconds` are over
/// (None: for as long as it takes). False: the time is over. One that has
/// gone counts as having something: the read or write says so then.
fn wait_any(fds: &mut [PollFd], seconds: Option<f64>) -> Res<bool> {
    let began = Instant::now();
    let mut all: Vec<PollFd> = Vec::with_capacity(fds.len() + 1);
    loop {
        let ms = match seconds {
            None => -1,
            Some(seconds) => {
                let left = seconds - began.elapsed().as_secs_f64();
                (left.max(0.0) * 1000.0).ceil().min(c_int::MAX as f64) as c_int
            }
        };
        all.clear();
        all.push(PollFd { fd: STOP_OUT.load(Ordering::Relaxed), events: POLLIN, revents: 0 });
        all.extend(fds.iter().map(|one| PollFd { fd: one.fd, events: one.events, revents: 0 }));
        let n = unsafe { poll(all.as_mut_ptr(), all.len() as c_ulong, ms) };
        if n < 0 {
            let e = io::Error::last_os_error();
            if e.kind() != io::ErrorKind::Interrupted {
                return failure(format!("waiting failed ({})", io_text(&e)));
            }
            continue; // a signal; if it was Ctrl-C, the pipe has it now
        }
        if all[0].revents != 0 {
            // however often it was pressed: one stop
            let mut presses = [0u8; 64];
            let count = unsafe { read(all[0].fd, presses.as_mut_ptr(), presses.len()) };
            if GENTLE.load(Ordering::Relaxed) && count == 1 && !ASKED.swap(true, Ordering::Relaxed)
            {
                continue; // the first: the wait goes on with the time it has left
            }
            return Err(Error::Stop);
        }
        for (one, polled) in fds.iter_mut().zip(&all[1..]) {
            one.revents = polled.revents;
        }
        return Ok(n > 0);
    }
}

fn wait_for(fd: c_int, events: i16, seconds: Option<f64>) -> Res<bool> {
    wait_any(&mut [PollFd { fd, events, revents: 0 }], seconds)
}

/// What is typed, as it comes: Rust's own stdin keeps what it has read
/// ahead, and then there is no telling whether waiting is called for.
fn read_typed(data: &mut [u8]) -> io::Result<usize> {
    let mut typed = ManuallyDrop::new(unsafe { File::from_raw_fd(0) });
    typed.read(data)
}

// -------------------------------------------------------- the serial port ---

/// A serial port by termios: raw bytes and the DTR line.
pub struct Port {
    file: File,
}

fn check(result: c_int) -> io::Result<()> {
    if result < 0 {
        Err(io::Error::last_os_error())
    } else {
        Ok(())
    }
}

impl Port {
    pub fn open(path: &str) -> Res<Port> {
        let opened = (|| -> io::Result<File> {
            let file = OpenOptions::new()
                .read(true)
                .write(true)
                .custom_flags(O_NOCTTY | O_NONBLOCK)
                .open(path)?;
            let fd = file.as_raw_fd();
            let mut a = Termios {
                iflag: 0,
                oflag: 0,
                cflag: 0,
                lflag: 0,
                line: 0,
                cc: [0; 32],
                ispeed: 0,
                ospeed: 0,
            };
            unsafe {
                check(tcgetattr(fd, &mut a))?;
                a.iflag = 0; // input: nothing changed
                a.oflag = 0; // output: nothing changed
                a.cflag &= !(CSIZE | PARENB | CSTOPB | CRTSCTS);
                a.cflag |= CS8 | CREAD | CLOCAL;
                a.lflag = 0; // no echo, no lines, no signals
                check(cfsetispeed(&mut a, B115200))?; // USB does not care
                check(cfsetospeed(&mut a, B115200))?;
                a.cc[VMIN] = 0;
                a.cc[VTIME] = 0;
                check(tcsetattr(fd, TCSANOW, &a))?;
                check(tcflush(fd, TCIOFLUSH))?;
            }
            Ok(file)
        })();
        match opened {
            Ok(file) => Ok(Port { file }),
            Err(e) if e.raw_os_error() == Some(EACCES) => failure(format!(
                "cannot open {}: {}. A serial port is its group's to open (dialout on \
                 most systems): run this with sudo, or as somebody in that group",
                path,
                io_text(&e)
            )),
            Err(e) => failure(format!("cannot open {}: {}", path, io_text(&e))),
        }
    }

    pub fn write(&mut self, data: &[u8]) -> Res<()> {
        let mut left = data;
        while !left.is_empty() {
            if !wait_for(self.file.as_raw_fd(), POLLOUT, Some(2.0))? {
                return failure("the hub's serial port takes no more bytes");
            }
            match self.file.write(left) {
                Ok(n) => left = &left[n..],
                Err(e) if is_not_now(&e) => continue,
                Err(e) => return gone(&e),
            }
        }
        Ok(())
    }

    /// What has arrived, waiting up to `wait` seconds for the first byte.
    pub fn read(&mut self, wait: f64) -> Res<Vec<u8>> {
        let mut fds = [PollFd { fd: self.file.as_raw_fd(), events: POLLIN, revents: 0 }];
        if !wait_any(&mut fds, Some(wait.max(0.0)))? {
            return Ok(Vec::new());
        }
        let mut data = [0u8; 4096];
        match self.file.read(&mut data) {
            // Nothing, and never anything again: the port hung up, which is
            // how the system tells of a hub that was unplugged or has
            // started again. A write says so with an error; a read does
            // not, and the script would only hear of it at its next write.
            Ok(0) if fds[0].revents & (POLLERR | POLLHUP) != 0 => {
                gone(&io::Error::from_raw_os_error(EIO))
            }
            Ok(0) => {
                // readable and empty: do not spin on it
                std::thread::sleep(Duration::from_millis(10));
                Ok(Vec::new())
            }
            Ok(n) => Ok(data[..n].to_vec()),
            Err(e) if is_not_now(&e) => Ok(Vec::new()),
            Err(e) => gone(&e),
        }
    }

    pub fn set_dtr(&mut self, on: bool) -> Res<()> {
        let request = if on { TIOCMBIS } else { TIOCMBIC };
        let line: c_int = TIOCM_DTR;
        let result = unsafe { ioctl(self.file.as_raw_fd(), request, &line as *const c_int) };
        check(result).map_err(|e| Error::Os(io_text(&e)))
    }
}

fn is_not_now(e: &io::Error) -> bool {
    matches!(e.kind(), io::ErrorKind::WouldBlock | io::ErrorKind::Interrupted)
}

fn gone<T>(e: &io::Error) -> Res<T> {
    failure(format!("the hub's serial port has gone ({})", io_text(e)))
}

/// The serial port of the hub that is plugged in. `sys_tty`: where the
/// system lists its serial ports, /sys/class/tty.
pub fn find_hub(sys_tty: &str) -> Res<String> {
    let mut names: Vec<String> = match std::fs::read_dir(sys_tty) {
        Ok(entries) => entries
            .filter_map(|entry| entry.ok()?.file_name().into_string().ok())
            .filter(|name| name.starts_with("ttyACM"))
            .collect(),
        Err(_) => Vec::new(),
    };
    names.sort();
    let mut found = Vec::new();
    for name in names {
        // .../device is the USB interface; the directory above it is the device
        let Ok(interface) = std::fs::canonicalize(format!("{}/{}/device", sys_tty, name)) else {
            continue;
        };
        let Some(usb) = interface.parent() else { continue };
        let id = |file: &str| -> Option<u32> {
            let text = std::fs::read_to_string(usb.join(file)).ok()?;
            u32::from_str_radix(text.trim(), 16).ok()
        };
        if (id("idVendor"), id("idProduct")) == (Some(HUB_USB_ID.0), Some(HUB_USB_ID.1)) {
            found.push(format!("/dev/{}", name));
        }
    }
    if found.is_empty() {
        return failure(format!(
            "found no hub (a USB serial port with ID {:04x}:{:04x}). Is it plugged in? \
             --port names the serial port by hand.",
            HUB_USB_ID.0, HUB_USB_ID.1
        ));
    }
    if found.len() > 1 {
        return failure(format!(
            "more than one serial port could be the hub: {}. Choose one with --port.",
            found.join(", ")
        ));
    }
    Ok(found.remove(0))
}

// --------------------------------------------------------------- the world ---

/// The port, the clock, and a terminal.
pub struct Real {
    port: Option<Port>,
    began: Instant,
    /// Lines that overwrite each other are for a terminal only.
    tty: bool,
    /// How long the longest of them was.
    width: usize,
    /// What was typed and is no whole line yet.
    typed: Vec<u8>,
}

impl Real {
    pub fn new() -> Real {
        Real {
            port: None,
            began: Instant::now(),
            tty: io::stdout().is_terminal(),
            width: 0,
            typed: Vec::new(),
        }
    }

    /// To the terminal; if nobody reads it any more, so be it.
    fn put(&mut self, text: &str) {
        let mut out = io::stdout().lock();
        let _ = out.write_all(text.as_bytes()).and_then(|_| out.flush());
    }

    fn port(&mut self) -> Res<&mut Port> {
        match &mut self.port {
            Some(port) => Ok(port),
            None => failure("the hub's serial port is not open"),
        }
    }

    /// A terminal on the hub's console, which is open: a line that is
    /// typed goes to the hub at its Enter, and what the hub says is shown
    /// as it comes. It ends with the input (Ctrl-D), a little after the
    /// hub's last word, or with Ctrl-C.
    pub fn console(&mut self) -> Res<()> {
        let mut typing = true;
        loop {
            let port = self.port()?.file.as_raw_fd();
            let mut fds = [
                PollFd { fd: port, events: POLLIN, revents: 0 },
                PollFd { fd: if typing { 0 } else { -1 }, events: POLLIN, revents: 0 },
            ];
            if !wait_any(&mut fds, if typing { None } else { Some(0.5) })? {
                return Ok(());
            }
            if fds[0].revents != 0 {
                let data = self.port()?.read(0.0)?;
                let mut out = io::stdout().lock();
                if out.write_all(&data).and_then(|_| out.flush()).is_err() {
                    return Ok(()); // nobody reads it any more
                }
            }
            if fds[1].revents != 0 {
                let mut data = [0u8; 4096];
                match read_typed(&mut data) {
                    Ok(0) => typing = false,
                    // as it is: the console takes a line feed for the end
                    // of a line as well as a carriage return
                    Ok(n) => self.port()?.write(&data[..n])?,
                    Err(e) if is_not_now(&e) => {}
                    Err(_) => typing = false,
                }
            }
        }
    }
}

impl World for Real {
    fn find_hub(&mut self) -> Res<String> {
        find_hub("/sys/class/tty")
    }

    fn open(&mut self, name: &str) -> Res<()> {
        self.port = None;
        self.port = Some(Port::open(name)?);
        Ok(())
    }

    fn close(&mut self) {
        self.port = None;
    }

    fn write(&mut self, data: &[u8]) -> Res<()> {
        self.port()?.write(data)
    }

    fn read(&mut self, wait: f64) -> Res<Vec<u8>> {
        self.port()?.read(wait)
    }

    fn set_dtr(&mut self, on: bool) -> Res<()> {
        self.port()?.set_dtr(on)
    }

    fn now(&mut self) -> f64 {
        self.began.elapsed().as_secs_f64()
    }

    fn sleep(&mut self, seconds: f64) -> Res<()> {
        wait_any(&mut [], Some(seconds)).map(|_| ())
    }

    fn say(&mut self, text: &str) {
        let mut line = String::new();
        if self.width > 0 {
            line = format!("\r{}\r", " ".repeat(self.width));
            self.width = 0;
        }
        line.push_str(&ours(text));
        line.push('\n');
        self.put(&line);
    }

    fn progress(&mut self, text: &str) {
        if self.tty {
            let width = self.width;
            self.put(&format!("\r{:<width$}", text));
            self.width = self.width.max(text.chars().count());
        }
    }

    fn prompt(&mut self, text: &str) -> Res<String> {
        self.put(&ours(text));
        loop {
            if let Some(end) = self.typed.iter().position(|&c| c == b'\n') {
                let line: Vec<u8> = self.typed.drain(..=end).collect();
                return Ok(String::from_utf8_lossy(&line[..end]).into_owned());
            }
            wait_for(0, POLLIN, None)?;
            let mut data = [0u8; 4096];
            match read_typed(&mut data) {
                Ok(0) if self.typed.is_empty() => return Err(Error::Eof),
                Ok(0) => {
                    let line = std::mem::take(&mut self.typed);
                    return Ok(String::from_utf8_lossy(&line).into_owned());
                }
                Ok(n) => self.typed.extend_from_slice(&data[..n]),
                Err(e) if is_not_now(&e) => {}
                Err(_) => return Err(Error::Eof),
            }
        }
    }

    fn stop(&mut self) -> Res<bool> {
        wait_any(&mut [], Some(0.0))?; // one that has come since the last wait
        Ok(ASKED.load(Ordering::Relaxed))
    }
}
