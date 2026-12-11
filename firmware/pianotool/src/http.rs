//! The page's server: tools/monitor.py's Handler, Server and serve, with
//! what Python's http.server does for them written out. It answers on
//! 127.0.0.1 and nowhere else: the page, the state as JSON, and the state
//! and its changes as they come (server-sent events).
//!
//! A thread accepts; every request has a thread of its own, and one
//! request is all a connection carries.

use std::io::{Read, Write};
use std::net::{Ipv4Addr, Shutdown, TcpListener, TcpStream};
use std::os::fd::AsRawFd;
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

use crate::monitor::{Feed, KEEP_ALIVE};
use crate::world::{failure, io_text, Res};

pub const PAGE: &str = include_str!("../../tools/monitor.html");

const TIMEOUT: Duration = Duration::from_secs(30); // a page may take so long to read what it is sent
const HEAD_MOST: usize = 65536; // bytes of a request before its body
const PAGES_MOST: usize = 64; // requests at a time
const LOOK: Duration = Duration::from_millis(250); // between two looks whether the server has closed
const LINGER: Duration = Duration::from_secs(1);

const SHUT_RDWR: i32 = 2;

extern "C" {
    fn shutdown(fd: i32, how: i32) -> i32;
}

struct Shared {
    feed: Arc<Feed>,
    closed: AtomicBool,
    /// Requests that are being answered.
    live: AtomicUsize,
}

pub struct Server {
    pub port: u16,
    listener: Arc<TcpListener>,
    shared: Arc<Shared>,
    accepting: Option<thread::JoinHandle<()>>,
}

/// Start the page's server in threads of its own.
pub fn serve(feed: Arc<Feed>, port: u16) -> Res<Server> {
    let cannot = |e: &std::io::Error| {
        failure(format!(
            "cannot serve the page on port {} ({}). --http-port names another one.",
            port,
            io_text(e)
        ))
    };
    let listener = match TcpListener::bind((Ipv4Addr::LOCALHOST, port)) {
        Ok(listener) => Arc::new(listener),
        Err(e) => return cannot(&e),
    };
    let port = match listener.local_addr() {
        Ok(addr) => addr.port(),
        Err(e) => return cannot(&e),
    };
    let shared =
        Arc::new(Shared { feed, closed: AtomicBool::new(false), live: AtomicUsize::new(0) });
    let accepting = {
        let (listener, shared) = (listener.clone(), shared.clone());
        thread::Builder::new().name("page".to_string()).spawn(move || accept(&listener, &shared))
    };
    match accepting {
        Ok(accepting) => Ok(Server { port, listener, shared, accepting: Some(accepting) }),
        Err(e) => cannot(&e),
    }
}

impl Server {
    /// No more requests; the ones that are being answered get a moment to
    /// end, so that a page has the last state when the program has gone.
    pub fn close(mut self) {
        self.shared.closed.store(true, Ordering::SeqCst);
        // Linux: this wakes the thread that waits in accept().
        unsafe { shutdown(self.listener.as_raw_fd(), SHUT_RDWR) };
        if let Some(accepting) = self.accepting.take() {
            accepting.join().ok();
        }
        let end = Instant::now() + LINGER;
        while self.shared.live.load(Ordering::SeqCst) > 0 && Instant::now() < end {
            thread::sleep(Duration::from_millis(5));
        }
    }
}

/// One request that is being answered, counted for as long as it is.
struct Live(Arc<Shared>);

impl Drop for Live {
    fn drop(&mut self) {
        self.0.live.fetch_sub(1, Ordering::SeqCst);
    }
}

fn accept(listener: &TcpListener, shared: &Arc<Shared>) {
    loop {
        let stream = listener.accept();
        if shared.closed.load(Ordering::SeqCst) {
            return;
        }
        let Ok((stream, _)) = stream else {
            thread::sleep(Duration::from_millis(50)); // no file left to open, say
            continue;
        };
        stream.set_nodelay(true).ok();
        stream.set_read_timeout(Some(TIMEOUT)).ok();
        stream.set_write_timeout(Some(TIMEOUT)).ok();
        if shared.live.fetch_add(1, Ordering::SeqCst) >= PAGES_MOST {
            let live = Live(shared.clone());
            answer(&stream, 503, "text/plain", b"too many pages are open\n");
            drop(live);
            continue;
        }
        let live = Live(shared.clone());
        thread::Builder::new()
            .name("a page".to_string())
            .spawn(move || {
                request(&stream, &live.0);
            })
            .ok(); // no thread to be had: the connection closes unanswered
    }
}

fn status(code: u16) -> &'static str {
    match code {
        200 => "OK",
        400 => "Bad Request",
        403 => "Forbidden",
        404 => "Not Found",
        431 => "Request Header Fields Too Large",
        501 => "Not Implemented",
        503 => "Service Unavailable",
        _ => "Error",
    }
}

/// A whole answer, and the end of the connection.
fn answer(mut stream: &TcpStream, code: u16, kind: &str, body: &[u8]) {
    let mut all = format!(
        "HTTP/1.1 {} {}\r\nContent-Type: {}\r\nContent-Length: {}\r\nCache-Control: no-store\r\n\
         Connection: close\r\n\r\n",
        code,
        status(code),
        kind,
        body.len()
    )
    .into_bytes();
    all.extend_from_slice(body);
    if stream.write_all(&all).is_err() {
        return;
    }
    // What was sent with the request and not read (a POST has a body) would
    // make the system tell the other end "reset" for a close, and the
    // answer would be lost there. So: say that this is all, and read what
    // comes until the other end closes too.
    stream.shutdown(Shutdown::Write).ok();
    let end = Instant::now() + LINGER;
    let mut buf = [0u8; 4096];
    loop {
        let left = end.saturating_duration_since(Instant::now());
        if left.is_zero() || stream.set_read_timeout(Some(left)).is_err() {
            return;
        }
        match stream.read(&mut buf) {
            Ok(n) if n > 0 => {}
            _ => return,
        }
    }
}

/// The request's first line and its header lines; or the answer that says
/// why not (0: none is owed).
fn head(mut stream: &TcpStream) -> Result<Vec<String>, u16> {
    let mut data = Vec::new();
    let mut buf = [0u8; 4096];
    let end = loop {
        // the empty line may have come in two pieces
        let from = data.len().saturating_sub(3);
        let n = match stream.read(&mut buf) {
            Ok(n) if n > 0 => n,
            _ => return Err(0), // closed, or silent for too long: no answer is owed
        };
        data.extend_from_slice(&buf[..n]);
        let bare = data[from..].windows(2).position(|pair| pair == b"\n\n");
        let whole = data[from..].windows(4).position(|four| four == b"\r\n\r\n");
        match (bare, whole) {
            (Some(a), Some(b)) => break from + a.min(b),
            (Some(at), None) | (None, Some(at)) => break from + at,
            (None, None) => {}
        }
        if data.len() > HEAD_MOST {
            return Err(431);
        }
    };
    let text = String::from_utf8_lossy(&data[..end]).into_owned();
    Ok(text.split('\n').map(|line| line.trim_end_matches('\r').to_string()).collect())
}

fn request(stream: &TcpStream, shared: &Shared) {
    let lines = match head(stream) {
        Ok(lines) => lines,
        Err(0) => return,
        Err(code) => return answer(stream, code, "text/plain", b"that is too much to ask\n"),
    };
    let words: Vec<&str> = lines[0].split(' ').collect();
    let [method, path, version] = words.as_slice() else {
        return answer(stream, 400, "text/plain", b"that is no request\n");
    };
    if !version.starts_with("HTTP/1.") {
        return answer(stream, 400, "text/plain", b"that is no request\n");
    }
    if *method != "GET" {
        return answer(stream, 501, "text/plain", b"nothing can be sent in: there is GET\n");
    }
    // Only a page that was asked for by this address gets an answer: a
    // page from elsewhere cannot read the keyboard through a name that it
    // has pointed at 127.0.0.1.
    let host = lines[1..]
        .iter()
        .filter_map(|line| line.split_once(':'))
        .find(|(name, _)| name.eq_ignore_ascii_case("Host"))
        .map_or("", |(_, value)| value.trim());
    let host = host.rsplit_once(':').map_or(host, |(name, _)| name);
    if host != "127.0.0.1" && host != "localhost" {
        return answer(stream, 403, "text/plain", b"ask for http://127.0.0.1 itself\n");
    }
    match path.split('?').next().unwrap_or("") {
        "/" => answer(stream, 200, "text/html; charset=utf-8", PAGE.as_bytes()),
        "/state" => {
            let body = shared.feed.model().state().spread();
            answer(stream, 200, "application/json", body.as_bytes())
        }
        "/events" => events(stream, shared),
        _ => answer(stream, 404, "text/plain", b"there is /, /state and /events\n"),
    }
}

fn events(mut stream: &TcpStream, shared: &Shared) {
    let begun = stream.write_all(
        b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n\
          Connection: close\r\n\r\n",
    );
    if begun.is_err() {
        return;
    }
    let one = shared.feed.join();
    let mut wrote = Instant::now();
    // A page that was cut off gets nothing of what waits for it. When the
    // feed has closed, what waits is the last of it, and it goes out.
    while !one.cut() {
        let sent = match one.get(LOOK) {
            Some(Some(message)) => {
                stream.write_all(format!("data: {}\n\n", message).as_bytes())
            }
            Some(None) => break,
            None if one.dead() || shared.closed.load(Ordering::SeqCst) => break,
            None if wrote.elapsed().as_secs_f64() < KEEP_ALIVE => continue,
            None => stream.write_all(b": still here\n\n"), // and is the page?
        };
        if sent.is_err() {
            break; // the page was closed
        }
        wrote = Instant::now();
    }
    shared.feed.leave(&one);
}
