//! The scales the page has to choose from: Scala scale files, the ones
//! this program was built with, or a directory's (--scales).
//!
//! The ones inside are the Scala scale archive's: tools/scales_pack.py
//! made one file of them, a pack, which is in this repository (pianotool/
//! scales.pack) and says in a line of its own whose they are. `make
//! scales` makes it again of the archive as it is then.
//!
//! Every file is read as one that a page sends is (scale.rs): what is no
//! scale is left out, and why is kept for the page to say. The page gets
//! one listing of them all, and draws and sorts them itself; the voice gets
//! the file that was chosen as the bytes it is, by its name.
//!
//! Neither a pack nor a directory is trusted further than a file from a
//! page is. A pack that is cut short is the files before that.

use std::borrow::Cow;
use std::collections::BTreeSet;
use std::fs;
use std::io::Read;

use crate::inside;
use crate::json::{Json, Obj};
use crate::scale::{self, Scl};
use crate::world::{failure, io_text, Res};

/// How a pack begins (tools/scales_pack.py). The line after it says whose
/// the scales are, and the page says that wherever it shows them.
const FIRST: &[u8] = b"piano scales 2\n";

const NAME_MOST: usize = 100; // letters of a scale file's name
const CREDIT_MOST: usize = 200; // and of the line that says whose a pack's scales are
const FILES_MOST: usize = 20000; // scale files in a directory
const ALL_MOST: usize = 64 << 20; // and bytes in all of them
const WHY_MOST: usize = 100; // files of which the page is told why they are no scales

/// Text from elsewhere, fit to be said and shown: no more than so many
/// letters, and nothing among them that ends a line or is no letter at all.
fn fit(given: &str, most: usize) -> String {
    let ends = |c: char| c.is_control() || c == '\u{2028}' || c == '\u{2029}';
    let shown = |c: char| if ends(c) { '?' } else { c };
    let fit: String = given.trim().chars().map(shown).take(most).collect();
    fit.trim_end().to_string()
}

/// A file's name as it was given, fit to be said and shown. A browser gives
/// the name without where the file is, and whatever else has one is held to
/// that: the last part of it, no more than so many letters.
pub fn file_name(given: &str) -> String {
    fit(given.rsplit(['/', '\\']).next().unwrap_or(""), NAME_MOST)
}

/// A file's name, and its bytes if they could be read.
type File = (String, Option<Cow<'static, [u8]>>);

pub struct Library {
    /// The files that are scales, in the order of their names.
    files: Vec<(String, Cow<'static, [u8]>)>,
    /// What the page is sent of them: see `listing()`.
    listing: String,
}

/// What a pack holds: whose its scales are, and the files, each a name, a
/// length and so many bytes, again and again. What does not go on like
/// that ends it, and what does not begin like a pack has nothing.
fn unpacked(pack: &'static [u8]) -> (String, Vec<File>) {
    let mut files = Vec::new();
    let line = |rest: &'static [u8]| {
        let end = rest.iter().position(|&c| c == b'\n')?;
        Some((std::str::from_utf8(&rest[..end]).ok()?, &rest[end + 1..]))
    };
    let Some((credit, mut rest)) = pack.strip_prefix(FIRST).and_then(line) else {
        return (String::new(), files);
    };
    while let Some((name, after)) = line(rest) {
        let Some((length, after)) = line(after) else { break };
        let Some(length) = length.parse::<usize>().ok().filter(|&n| n <= after.len()) else { break };
        files.push((name.to_string(), Some(Cow::Borrowed(&after[..length]))));
        rest = &after[length..];
    }
    (fit(credit, CREDIT_MOST), files)
}

/// How a scale is made, as the page sorts them: 3 with all its steps the
/// same (to a fiftieth of a cent), however the file writes them; 1 with
/// every note a ratio; 0 with every note in cents, but for the last, the
/// period, which is a 2/1 in many such files; 2 with some of either.
fn made(scl: &Scl) -> i64 {
    let (c, ratio) = (&scl.cents, &scl.ratio);
    let before = std::iter::once(&0.0).chain(c.iter());
    if before.zip(c.iter()).all(|(a, b)| ((b - a) - c[0]).abs() <= 0.02) {
        3
    } else if ratio.iter().all(|&r| r) {
        1
    } else if !ratio[..ratio.len() - 1].iter().any(|&r| r) {
        0
    } else {
        2
    }
}

impl Library {
    /// The library of these files, read from `from`. They are in the order
    /// of their names as those are shown, whatever order they came in; of
    /// two that are shown the same, the one whose own name is first is kept.
    fn of(mut files: Vec<File>, from: &str, credit: &str) -> Library {
        files.sort_by_cached_key(|file| {
            let shown = file_name(&file.0);
            (shown.to_lowercase(), shown, file.0.clone())
        });
        let (mut refused, mut why) = (0, Vec::new());
        let mut no = |said: String| {
            refused += 1;
            if why.len() < WHY_MOST {
                why.push(said);
            }
        };
        let (mut names, mut kept, mut scales) = (BTreeSet::new(), Vec::new(), Vec::new());
        for (given, bytes) in files {
            let name = file_name(&given);
            if name.is_empty() {
                no("a file with no name".to_string());
                continue;
            }
            if !names.insert(name.clone()) {
                no(format!("{}: there is another file of that name", name));
                continue;
            }
            let Some(bytes) = bytes else {
                no(format!("{}: it cannot be read", name));
                continue;
            };
            match scale::read(&name, &bytes) {
                Ok(scl) => {
                    let cents = scl.cents.iter().map(|c| Json::Int((c * 1000.0).round() as i64));
                    scales.push(Json::List(vec![
                        Json::text(&name),
                        Json::text(&scl.told),
                        Json::Int(made(&scl)),
                        Json::List(cents.collect()),
                    ]));
                    kept.push((name, bytes));
                }
                Err(said) => no(said),
            }
        }
        let listing = Obj::new()
            .with("from", Json::text(from))
            .with("credit", Json::text(if kept.is_empty() { "" } else { credit }))
            .with("refused", Json::Int(refused))
            .with("why", Json::texts(&why))
            .with("scales", Json::List(scales));
        Library { files: kept, listing: Json::Map(listing).packed() }
    }

    /// No scales at all.
    pub fn none() -> Library {
        Library::of(Vec::new(), "", "")
    }

    /// The scales this program was built with.
    pub fn inside() -> Library {
        Library::of_pack(inside::SCALES)
    }

    /// The scales of a pack.
    pub fn of_pack(pack: &'static [u8]) -> Library {
        let (credit, files) = unpacked(pack);
        Library::of(files, "", &credit)
    }

    /// The scale files (.scl) of a directory: the ones in it, not those of
    /// the directories in it.
    pub fn of_directory(path: &str) -> Res<Library> {
        let cannot = |e: &std::io::Error| failure(format!("{}: {}", path, io_text(e)));
        let entries = match fs::read_dir(path) {
            Ok(entries) => entries,
            Err(e) => return cannot(&e),
        };
        let (mut files, mut all): (Vec<File>, usize) = (Vec::new(), 0);
        for entry in entries {
            let entry = match entry {
                Ok(entry) => entry,
                Err(e) => return cannot(&e),
            };
            let name = entry.file_name().to_string_lossy().into_owned();
            if !name.to_lowercase().ends_with(".scl") {
                continue;
            }
            if !fs::metadata(entry.path()).map(|meta| meta.is_file()).unwrap_or(false) {
                continue; // a directory, or what is no file to be read to its end
            }
            if files.len() == FILES_MOST {
                return failure(format!(
                    "{}: it has more scale files than are taken ({})",
                    path, FILES_MOST
                ));
            }
            // No more of a file is read than tells that it is too long to
            // be a scale: scale.rs says so of it then.
            let mut bytes = Vec::new();
            let read = fs::File::open(entry.path())
                .and_then(|file| file.take(scale::LONGEST as u64 + 1).read_to_end(&mut bytes));
            all += bytes.len();
            if all > ALL_MOST {
                return failure(format!(
                    "{}: its scale files are more than are taken ({} bytes)",
                    path, ALL_MOST
                ));
            }
            files.push((name, read.ok().map(|_| Cow::Owned(bytes))));
        }
        if files.is_empty() {
            return failure(format!("{}: there is no scale file (.scl) in it", path));
        }
        Ok(Library::of(files, path, ""))
    }

    /// What the page is sent, as JSON: `from`, the directory, or nothing for
    /// the scales inside; `credit`, whose they are, if that is known;
    /// `refused`, how many files were no scales, and `why`, of the first of
    /// them; and `scales`, of each one the file's name, what it says the
    /// scale is, how it is made (`made()`), and its notes above the first in
    /// thousandths of a cent, the last of them the period.
    pub fn listing(&self) -> &str {
        &self.listing
    }

    /// The file of this name, if it is one of the scales.
    pub fn file(&self, name: &str) -> Option<&[u8]> {
        self.files.iter().find(|file| file.0 == name).map(|file| &*file.1)
    }

    /// How many scales there are.
    pub fn count(&self) -> usize {
        self.files.len()
    }
}
