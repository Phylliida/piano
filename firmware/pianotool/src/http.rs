//! The page's server: tools/monitor.py's Handler, Server and serve, with
//! what Python's http.server does for them written out. It answers on
//! 127.0.0.1 and nowhere else: the page, the state as JSON, and the state
//! and its changes as they come (server-sent events).
//!
//! What the script has not: the page can ask for a job (desk.rs). Such a
//! request is a POST, and it has to carry what only this run's own page
//! knows: a page from elsewhere that the browser has open can send a POST
//! here too, and must not get a tile flashed that way.
//!
//!   GET  /            the page (page.html), with this run's token in it
//!   GET  /monitor     the keyboard (tools/monitor.html), which the page shows
//!   GET  /state       the state
//!   GET  /events      the state, and its changes as they come
//!   GET  /job         the job: how it does, and what it has said
//!                     (?number=N&after=K: from line K of job N on)
//!   GET  /sound       what the keys play, as it comes: lines for the
//!                     instrument, and how the voice is (monitor.rs: Feed)
//!   GET  /sound.js    the instrument for a page: what takes those lines
//!   GET  /sound.wasm  and what makes the sound of them (pianotool/sound/)
//!   GET  /scales      the scales there are to choose from (library.rs)
//!   POST /job         a job, a word of its command line on each line
//!   POST /answer      what the person says to the job's question
//!   POST /stop        stop the job
//!   POST /console     a line for the hub's console
//!   POST /voice       a line for the voice: the sound, the tuning (voice.rs)
//!   POST /scale       a Scala scale file for the voice to play (?name=its
//!                     name), as the bytes it is; or (?library=its name) one
//!                     of the scales there are to choose from, and no bytes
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

use crate::desk::Desk;
use crate::inside;
use crate::library::{file_name, Library};
use crate::monitor::{Feed, KEEP_ALIVE};
use crate::scale;
use crate::world::{failure, io_text, Res};

pub const PAGE: &str = include_str!("../page.html");
pub const MONITOR: &str = include_str!("../../tools/monitor.html");
pub const SOUND_JS: &str = include_str!("../sound.js");

/// Where the page has this run's token.
const TOKEN_HERE: &str = "@TOKEN@";
/// The header a POST carries it in.
const TOKEN_HEADER: &str = "X-Pianotool-Token";

const TIMEOUT: Duration = Duration::from_secs(30); // a page may take so long to read what it is sent
const HEAD_MOST: usize = 65536; // bytes of a request before its body
const BODY_MOST: usize = 65536; // and of its body, unless that is a scale file
const PAGES_MOST: usize = 64; // requests at a time
const LOOK: Duration = Duration::from_millis(250); // between two looks whether the server has closed
const LINGER: Duration = Duration::from_secs(1);

const SHUT_RDWR: i32 = 2;

extern "C" {
    fn shutdown(fd: i32, how: i32) -> i32;
}

struct Shared {
    feed: Arc<Feed>,
    desk: Arc<Desk>,
    library: Arc<Library>,
    port: u16,
    /// The page as this run gives it.
    page: String,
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
pub fn serve(feed: Arc<Feed>, desk: Arc<Desk>, library: Arc<Library>, port: u16) -> Res<Server> {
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
    let shared = Arc::new(Shared {
        feed,
        page: PAGE.replace(TOKEN_HERE, &desk.token),
        desk,
        library,
        port,
        closed: AtomicBool::new(false),
        live: AtomicUsize::new(0),
    });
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
        409 => "Conflict",
        411 => "Length Required",
        413 => "Content Too Large",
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

/// The request's first line and its header lines, and what has come of
/// its body already; or the answer that says why not (0: none is owed).
fn head(mut stream: &TcpStream) -> Result<(Vec<String>, Vec<u8>), u16> {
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
        let bare = data[from..].windows(2).position(|pair| pair == b"\n\n").map(|at| (at, 2));
        let whole =
            data[from..].windows(4).position(|four| four == b"\r\n\r\n").map(|at| (at, 4));
        match (bare, whole) {
            (Some(a), Some(b)) => break if a.0 < b.0 { (from + a.0, a.1) } else { (from + b.0, b.1) },
            (Some(one), None) | (None, Some(one)) => break (from + one.0, one.1),
            (None, None) => {}
        }
        if data.len() > HEAD_MOST {
            return Err(431);
        }
    };
    let (end, gap) = end;
    let text = String::from_utf8_lossy(&data[..end]).into_owned();
    let lines = text.split('\n').map(|line| line.trim_end_matches('\r').to_string()).collect();
    Ok((lines, data.split_off(end + gap)))
}

/// A header's value.
fn header<'a>(lines: &'a [String], name: &str) -> Option<&'a str> {
    lines[1..]
        .iter()
        .filter_map(|line| line.split_once(':'))
        .find(|(given, _)| given.eq_ignore_ascii_case(name))
        .map(|(_, value)| value.trim())
}

/// One item of what follows the `?`.
fn asked<T: std::str::FromStr>(query: &str, name: &str) -> Option<T> {
    query
        .split('&')
        .filter_map(|item| item.split_once('='))
        .find(|(given, _)| *given == name)
        .and_then(|(_, value)| value.parse().ok())
}

/// What a page wrote into an address with encodeURIComponent, as it was
/// before that: `%41` is an A. What is no such thing stays as it is.
fn uncoded(text: &str) -> String {
    let b = text.as_bytes();
    let figure = |at: usize| b.get(at).and_then(|&c| (c as char).to_digit(16));
    let (mut plain, mut i) = (Vec::with_capacity(b.len()), 0);
    while i < b.len() {
        match (b[i], figure(i + 1), figure(i + 2)) {
            (b'%', Some(sixteens), Some(ones)) => {
                plain.push((sixteens * 16 + ones) as u8);
                i += 3;
            }
            (other, ..) => {
                plain.push(other);
                i += 1;
            }
        }
    }
    String::from_utf8_lossy(&plain).into_owned()
}

fn request(stream: &TcpStream, shared: &Shared) {
    let (lines, body) = match head(stream) {
        Ok(both) => both,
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
    if *method != "GET" && *method != "POST" {
        return answer(stream, 501, "text/plain", b"there is GET and POST\n");
    }
    // Only a page that was asked for by this address gets an answer: a
    // page from elsewhere cannot read the keyboard through a name that it
    // has pointed at 127.0.0.1.
    let host = header(&lines, "Host").unwrap_or("");
    let host = host.rsplit_once(':').map_or(host, |(name, _)| name);
    if host != "127.0.0.1" && host != "localhost" {
        return answer(stream, 403, "text/plain", b"ask for http://127.0.0.1 itself\n");
    }
    let (path, query) = path.split_once('?').unwrap_or((path, ""));
    if *method == "POST" {
        return post(stream, shared, (path, query), &lines, body);
    }
    match path {
        "/" => answer(stream, 200, "text/html; charset=utf-8", shared.page.as_bytes()),
        "/monitor" => answer(stream, 200, "text/html; charset=utf-8", MONITOR.as_bytes()),
        "/state" => {
            let body = shared.feed.model().state().spread();
            answer(stream, 200, "application/json", body.as_bytes())
        }
        "/events" => events(stream, shared, false),
        "/sound" => events(stream, shared, true),
        "/sound.js" => answer(stream, 200, "text/javascript; charset=utf-8", SOUND_JS.as_bytes()),
        "/sound.wasm" => answer(stream, 200, "application/wasm", inside::SOUND_WASM),
        "/scales" => answer(stream, 200, "application/json", shared.library.listing().as_bytes()),
        "/job" => {
            let (number, after) = (asked(query, "number"), asked(query, "after"));
            let body = shared.desk.report(number.unwrap_or(0), after.unwrap_or(0)).packed();
            answer(stream, 200, "application/json", body.as_bytes())
        }
        _ => answer(
            stream,
            404,
            "text/plain",
            b"there is /, /monitor, /state, /events, /job, /scales, /sound, /sound.js and \
              /sound.wasm\n",
        ),
    }
}

/// What the page asks to have done.
fn post(
    mut stream: &TcpStream,
    shared: &Shared,
    (path, query): (&str, &str),
    lines: &[String],
    mut body: Vec<u8>,
) {
    let say = |code: u16, text: &str| answer(stream, code, "text/plain", text.as_bytes());
    // A browser says which page a POST is from. And whatever sends it has
    // to know this run's token, which only the page that was read from
    // here does.
    let from = header(lines, "Origin");
    let here = |name: &str| from == Some(format!("http://{}:{}", name, shared.port).as_str());
    if from.is_some() && !here("127.0.0.1") && !here("localhost") {
        return say(403, "that page is not this program's\n");
    }
    if header(lines, TOKEN_HEADER) != Some(shared.desk.token.as_str()) {
        return say(403, "this page is of another run of pianotool: load it again\n");
    }
    let Some(length) = header(lines, "Content-Length").and_then(|n| n.parse::<usize>().ok())
    else {
        return say(411, "how long is what was sent? (Content-Length)\n");
    };
    if path == "/scale" && length > scale::LONGEST {
        return say(413, "that is longer than a scale file is\n");
    }
    if path != "/scale" && length > BODY_MOST {
        return say(413, "that is too much to ask\n");
    }
    let mut buf = [0u8; 4096];
    while body.len() < length {
        match stream.read(&mut buf) {
            Ok(n) if n > 0 => body.extend_from_slice(&buf[..n]),
            _ => return, // closed, or silent for too long: no answer is owed
        }
    }
    body.truncate(length);
    let text = String::from_utf8_lossy(&body);
    let lined = |said: &[String]| said.iter().map(|line| format!("{}\n", line)).collect::<String>();
    match path {
        "/job" => {
            let words: Vec<String> = text
                .lines()
                .map(str::trim)
                .filter(|word| !word.is_empty())
                .map(str::to_string)
                .collect();
            match shared.desk.order(&words) {
                Ok(()) => say(200, "ok\n"),
                Err((code, why)) => say(code, &format!("{}\n", why)),
            }
        }
        "/answer" => match shared.desk.answer(text.trim_end_matches(['\r', '\n'])) {
            true => say(200, "ok\n"),
            false => say(409, "nothing is asked\n"),
        },
        "/stop" => match shared.desk.stop() {
            true => say(200, "ok\n"),
            false => say(409, "nothing runs\n"),
        },
        // the answer is the console's, when the thread with the hub has it
        "/console" => {
            let (code, said) = match shared.desk.type_line(&text) {
                Ok(typed) => shared.desk.typed_answer(&typed),
                Err(refused) => refused,
            };
            say(code, &format!("{}\n", said))
        }
        // the answer is what the voice says to it
        "/voice" => match shared.feed.typed(text.trim_end_matches(['\r', '\n'])) {
            Ok(said) => say(200, &lined(&said)),
            Err(why) => say(400, &format!("{}\n", why)),
        },
        // and so is this one: what the voice plays now, or why the file is no scale
        // The file is what was sent, or it is one of the library's.
        "/scale" => {
            let named = |item: &str| {
                let name = asked::<String>(query, item).map(|name| file_name(&uncoded(&name)));
                name.filter(|name| !name.is_empty())
            };
            let (name, file) = match (named("name"), named("library")) {
                (Some(name), None) => (name, Some(body.as_slice())),
                (None, Some(name)) => {
                    let file = shared.library.file(&name);
                    (name, file)
                }
                _ => return say(400, "which file is it? (?name= with the file, or ?library=)\n"),
            };
            let Some(file) = file else {
                return say(400, &format!("{}: that is none of the scales here\n", name));
            };
            match shared.feed.scale(&name, file) {
                Ok(said) => say(200, &lined(&said)),
                Err(why) => say(400, &format!("{}\n", why)),
            }
        }
        _ => say(404, "there is /job, /answer, /stop, /console, /voice and /scale to send to\n"),
    }
}

/// What a page listens to for as long as it is open: the keyboard's
/// state and its changes, or (`sound`) what the keys play.
fn events(mut stream: &TcpStream, shared: &Shared, sound: bool) {
    let begun = stream.write_all(
        b"HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-store\r\n\
          Connection: close\r\n\r\n",
    );
    if begun.is_err() {
        return;
    }
    let one = if sound { shared.feed.join_sound() } else { shared.feed.join() };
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
    if sound {
        shared.feed.leave_sound(&one);
    } else {
        shared.feed.leave(&one);
    }
}
