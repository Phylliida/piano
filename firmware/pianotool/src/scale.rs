//! Scala scale files (.scl): what one says its scale is, and the notes.
//!
//! The format is Scala's: <https://www.huygens-fokker.org/scala/scl_format.html>.
//! The reader is synth/tuning.c's (`tuning_scl`) over again, line for line,
//! and what is wrong with a file is said in the words of tests/synthsim.c,
//! which reads scales for tools/play.py: the page takes and refuses the
//! same files as the script does, and hears the same notes in them. A test
//! holds the two together (tests/test_pianotool.py, `ScaleFiles`).
//!
//! A file is not trusted. It is bytes that came from a browser: nothing is
//! read beyond their length, and what is no scale is refused.

/// A scale file is no longer than this (`SCALE_MAX` in tests/synthsim.c).
pub const LONGEST: usize = 1 << 18;

const NOTES: usize = 256; // TUNING_MAX: the notes in a period, at most
const PERIOD_LEAST: f32 = 0.01; // TUNING_PERIOD_MIN, in cents
const FURTHEST: f32 = 100000.0; // TUNING_CENTS_MAX: no note is further from the first
const SAID: usize = 199; // of what the scale is, as much as synthsim keeps
const NAMED: usize = 300; // of the file's name, as much as synthsim says
const TOLD: usize = 200; // letters of what the scale is, for a reader

/// What a scale file holds.
#[derive(Debug, Clone, PartialEq)]
pub struct Scl {
    /// What the file says the scale is: its first line that is no comment.
    pub what: String,
    /// The notes above the first, in cents, as the file has them: the last
    /// of them is the period. Thousandths, as `synthsim -t` prints them.
    pub cents: Vec<f64>,
    /// Which of them the file has as a ratio, and not in cents.
    pub ratio: Vec<bool>,
    /// What the file says the scale is, for a reader: all the letters of
    /// that line, where `what` has only those that synthsim keeps.
    pub told: String,
}

enum Wrong {
    NoCount,
    NoNotes,
    TooMany,
    BadPitch,
    TooShort,
    BadNotes,
}

impl Wrong {
    fn why(&self) -> &'static str {
        match self {
            Wrong::NoCount => "the line that says how many notes there are is missing, or is no number",
            Wrong::NoNotes => "it has no note but the first",
            Wrong::TooMany => "it has more notes than are taken (256)",
            Wrong::BadPitch => "a line that should be a note's pitch is not one",
            Wrong::TooShort => "it ends before the last of its notes",
            Wrong::BadNotes => "its last note is not above its first, or a note is too far off",
        }
    }
}

/// The next line of the file, from `*at` on, without what ends it (LF,
/// CR LF, or CR). None if there is none.
fn next_line<'a>(text: &'a [u8], at: &mut usize) -> Option<&'a [u8]> {
    let a = *at;
    if a >= text.len() {
        return None;
    }
    let mut e = a;
    while e < text.len() && text[e] != b'\n' && text[e] != b'\r' {
        e += 1;
    }
    let line = &text[a..e];
    if e + 1 < text.len() && text[e] == b'\r' && text[e + 1] == b'\n' {
        e += 1;
    }
    *at = if e < text.len() { e + 1 } else { e };
    Some(line)
}

fn blank(c: u8) -> bool {
    c == b' ' || c == b'\t'
}

/// The figures at `s[*i]`: how many there were, and their number. More of
/// them than an f64 can hold make it infinite, and whoever asked sees to
/// it that such a number is refused.
fn figures(s: &[u8], i: &mut usize) -> (usize, f64) {
    let (mut count, mut v) = (0, 0.0);
    while *i < s.len() && s[*i].is_ascii_digit() {
        v = v * 10.0 + f64::from(s[*i] - b'0');
        *i += 1;
        count += 1;
    }
    (count, v)
}

/// The line that says how many notes there are: a number, with blanks
/// before it, and after it nothing or a blank and whatever.
fn count_line(s: &[u8]) -> Option<f64> {
    let mut i = 0;
    while i < s.len() && blank(s[i]) {
        i += 1;
    }
    let (some, count) = figures(s, &mut i);
    (some > 0 && (i == s.len() || blank(s[i]))).then_some(count)
}

/// A note's line: its pitch in cents. With a point in the number it is
/// cents as it stands, and may be below 0. Without one it is a ratio, one
/// whole number over another with nothing but the stroke between them, or
/// one alone; a ratio has no sign and no 0 in it. With the pitch: whether
/// it was a ratio.
fn pitch_line(s: &[u8]) -> Option<(f64, bool)> {
    let n = s.len();
    let mut i = 0;
    let (mut sign, mut minus) = (false, false);
    while i < n && blank(s[i]) {
        i += 1;
    }
    if i < n && (s[i] == b'-' || s[i] == b'+') {
        sign = true;
        minus = s[i] == b'-';
        i += 1;
    }
    let (whole, mut a) = figures(s, &mut i);
    if i < n && s[i] == b'.' {
        let (mut f, mut tenth, mut part) = (0.0, 1.0, 0usize);
        // eighteen figures after the point are more than an f64 tells apart
        i += 1;
        while i < n && s[i].is_ascii_digit() {
            if part < 18 {
                f = f * 10.0 + f64::from(s[i] - b'0');
                tenth *= 10.0;
            }
            i += 1;
            part += 1;
        }
        if whole + part == 0 {
            return None; // a point and nothing to it
        }
        a += f / tenth;
        return Some((if minus { -a } else { a }, false));
    }
    if sign {
        return None;
    }
    let mut b = 1.0;
    if i < n && s[i] == b'/' {
        i += 1;
        let (some, under) = figures(s, &mut i);
        if some == 0 {
            return None;
        }
        if i < n && (s[i] == b'/' || s[i] == b'.') {
            return None; // 3/2/2, 3/2.5: neither is a ratio
        }
        b = under;
    } else {
        // `3 /2` may have been meant as 3/2, and is not taken for 3/1
        while i < n && blank(s[i]) {
            i += 1;
        }
        if i < n && s[i] == b'/' {
            return None;
        }
    }
    if !(a >= 1.0 && b >= 1.0) {
        return None; // a 0, or no number at all
    }
    // The C reader's log2() is its C library's and this one is ours. Where
    // the two differ it is in the last place of an f64, and a note is kept
    // as an f32.
    Some((1200.0 * (a / b).log2(), true))
}

/// What `tuning_set()` takes: 1 to 256 notes, none of them too far off or
/// no number, and the last of them, the period, above the first.
fn taken(cents: &[f32]) -> bool {
    (1..=NOTES).contains(&cents.len())
        && cents.iter().all(|c| c.abs() <= FURTHEST)
        && cents[cents.len() - 1] >= PERIOD_LEAST
}

/// The notes of the file, which of them are ratios, and the line that
/// says what the scale is; or what is wrong and at which line.
fn notes(text: &[u8]) -> Result<(Vec<f32>, Vec<bool>, &[u8]), (Wrong, usize)> {
    let mut cents: Vec<f32> = Vec::new();
    let mut ratio: Vec<bool> = Vec::new();
    let mut what: &[u8] = b"";
    // what the next line is: 0 what the scale is, 1 how many notes, 2 a note
    let mut stage = 0;
    let (mut count, mut lineno) = (0, 0);
    // a file that an editor has marked as UTF-8 begins with three bytes that are no text
    let mut at = if text.starts_with(b"\xef\xbb\xbf") { 3 } else { 0 };

    while !(stage == 2 && cents.len() == count) {
        let Some(s) = next_line(text, &mut at) else { break };
        lineno += 1;
        if s.first() == Some(&b'!') {
            continue;
        }
        if stage == 0 {
            what = s;
            stage = 1;
        } else if stage == 1 {
            let v = count_line(s).ok_or((Wrong::NoCount, lineno))?;
            if v < 1.0 {
                return Err((Wrong::NoNotes, lineno));
            }
            if v > NOTES as f64 {
                return Err((Wrong::TooMany, lineno));
            }
            count = v as usize;
            stage = 2;
        } else {
            let (v, as_ratio) = pitch_line(s).ok_or((Wrong::BadPitch, lineno))?;
            // what is too far off for an f32 to hold is too far off for taken() too
            cents.push(if v.abs() <= 1e30 { v as f32 } else { 1e30 });
            ratio.push(as_ratio);
        }
    }
    if stage < 2 {
        return Err((Wrong::NoCount, lineno + 1)); // the line that is not there
    }
    if cents.len() < count {
        return Err((Wrong::TooShort, lineno + 1));
    }
    if !taken(&cents) {
        return Err((Wrong::BadNotes, lineno));
    }
    Ok((cents, ratio, what))
}

/// A byte of a scale file as a letter. The files are ISO 8859-1 text, and
/// where that has no letter (0x80 to 0x9f) some have what Windows wrote
/// there: a browser reads the two alike, and so does this.
fn letter(c: u8) -> char {
    const WINDOWS: [char; 32] = [
        '\u{20ac}', '?', '\u{201a}', '\u{192}', '\u{201e}', '\u{2026}', '\u{2020}', '\u{2021}',
        '\u{2c6}', '\u{2030}', '\u{160}', '\u{2039}', '\u{152}', '?', '\u{17d}', '?',
        '?', '\u{2018}', '\u{2019}', '\u{201c}', '\u{201d}', '\u{2022}', '\u{2013}', '\u{2014}',
        '\u{2dc}', '\u{2122}', '\u{161}', '\u{203a}', '\u{153}', '?', '\u{17e}', '\u{178}',
    ];
    match c {
        0x80..=0x9f => WINDOWS[usize::from(c - 0x80)],
        0x00..=0x1f | 0x7f => '?',
        _ => char::from(c),
    }
}

/// The line that says what the scale is, for a reader: as UTF-8 if it is
/// that, as ISO 8859-1 if not; what is blank in it one blank each, none at
/// its ends, and no more than so many letters.
fn told(what: &[u8]) -> String {
    let odd = |c: char| c.is_control() || c == '\u{2028}' || c == '\u{2029}';
    let text: String = match std::str::from_utf8(what) {
        Ok(text) => text.chars().map(|c| if c == '\t' { ' ' } else { c }).collect(),
        Err(_) => what.iter().map(|&c| if c == b'\t' { ' ' } else { letter(c) }).collect(),
    };
    let words: Vec<String> =
        text.split(' ').filter(|word| !word.is_empty()).map(|word| word.replace(odd, "?")).collect();
    words.join(" ").chars().take(TOLD).collect::<String>().trim_end().to_string()
}

/// A scale file's bytes as a scale, or what is wrong with them, said of
/// the file by its name.
pub fn read(name: &str, text: &[u8]) -> Result<Scl, String> {
    let named = String::from_utf8_lossy(&name.as_bytes()[..name.len().min(NAMED)]).into_owned();
    if text.len() > LONGEST {
        return Err(format!("{}: it cannot be read, or is longer than a scale file is", named));
    }
    let (cents, ratio, mut what) =
        notes(text).map_err(|(wrong, line)| format!("{}: line {} of it: {}", named, line, wrong.why()))?;
    while let [first, rest @ ..] = what {
        if !blank(*first) {
            break;
        }
        what = rest;
    }
    while let [rest @ .., last] = what {
        if !blank(*last) {
            break;
        }
        what = rest;
    }
    let told = told(what);
    let what = what.iter().take(SAID).map(|&c| if (b' '..=b'~').contains(&c) { c as char } else { '?' });
    // A note is an f32, as the synth has it, and is said in thousandths of
    // a cent, as `synthsim -t` prints it for tools/play.py. (That one adds
    // the note to no periods at all, so a -0 of the file's is a 0 here too.)
    let said = |c: &f32| {
        let c = 0.0 + f64::from(*c);
        format!("{:.3}", c).parse().unwrap_or(c)
    };
    Ok(Scl { told, what: what.collect(), cents: cents.iter().map(said).collect(), ratio })
}
