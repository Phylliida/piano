//! pianotool: the piano's PC tools in one file that needs nothing else.
//!
//! firmware/README.md says how it is used. What it flashes is inside it:
//! the files `make` left in firmware/build/ when this was built.

mod args;
mod desk;
mod dfu;
mod flash;
mod http;
mod hub;
mod image;
mod inside;
mod json;
mod library;
mod model;
mod monitor;
mod posix;
mod scale;
mod served;
mod update;
mod voice;
mod world;

use std::io::IsTerminal;
use std::sync::Arc;

use args::{Arg, ArgError, Args};
use library::Library;
use world::{Error, Res, World};

const PAGE_USAGE: &str = "\
usage: pianotool [-h] [--port PORT] [--http-port N] [--keep-posmode]
                 [--scales DIR] [-v]";

/// What follows that line, in the whole of the help.
const USAGE: &str = "       pianotool COMMAND [-h] ...

With no command, the keyboard is on a page in the browser while it is
played: every key's depth, the notes, the cables' rates and what goes wrong
on them. The page's address is printed; Ctrl-C ends it.

  -h, --help      show this help message and exit
  --port PORT     the hub's serial port (default: found by its USB ID)
  --http-port N   where the page is served, on 127.0.0.1 (default 8137; 0: any
                  free one)
  --keep-posmode  leave the tiles' `posmode` alone: the page shows only what
                  they send by themselves
  --scales DIR    the scales the page has to choose from are this directory's
                  scale files (.scl), and not the ones inside this program
  -v, --verbose   show every console command and its answer

The commands, for a terminal:

  flash     give the tile on the hub's cable its first program, or (--blank)
            a whole keyboard of tiles that have none yet
  update    give every tile and the hub a new program, through the hub
  hub       give a new hub its first program, over USB
  console   type on the hub's console

The programs they give are inside this one. `pianotool COMMAND -h` says more.";

const CONSOLE_USAGE: &str = "[-h] [--port PORT]";
const CONSOLE_HELP: &str = "\
The hub's console in this terminal: a line goes to the hub at its Enter, and
what the hub says is shown as it comes. `help` lists what the console knows.
Ctrl-D or Ctrl-C ends it.

One user of the console at a time: this gets in the way of a flash or an
update that is running, and they in its way.

options:
  -h, --help   show this help message and exit
  --port PORT  the hub's serial port (default: found by its USB ID)";

fn main() {
    let argv: Vec<String> =
        std::env::args_os().skip(1).map(|a| a.to_string_lossy().into_owned()).collect();
    let code = match argv.split_first() {
        None => page_tool(&argv),
        Some((command, rest)) => match command.as_str() {
            "--served" => served::main(rest),
            "flash" => flash_tool(rest),
            "update" => update_tool(rest),
            "hub" => hub_tool(rest),
            "console" => console_tool(rest),
            option if option.starts_with('-') => page_tool(&argv),
            other => {
                eprintln!(
                    "{}\n{}\npianotool: error: no command is called '{}'",
                    PAGE_USAGE, USAGE, other
                );
                2
            }
        },
    };
    std::process::exit(code);
}

/// A command's arguments; or, after the help or the complaint, the exit code.
fn parsed<T>(tool: &str, usage: &str, help: &str, args: Result<T, ArgError>) -> Result<T, i32> {
    match args {
        Ok(args) => Ok(args),
        Err(ArgError::Help) => {
            println!("usage: pianotool {} {}\n\n{}", tool, usage, help);
            Err(0)
        }
        Err(ArgError::Bad(text)) => {
            eprintln!("usage: pianotool {} {}\npianotool {}: error: {}", tool, usage, tool, text);
            Err(2)
        }
    }
}

/// No command: the page.
fn page_tool(args: &[String]) -> i32 {
    let opt = match monitor::parse(args, true) {
        Ok(opt) => opt,
        Err(ArgError::Help) => {
            println!("{}\n{}", PAGE_USAGE, USAGE);
            return 0;
        }
        Err(ArgError::Bad(text)) => {
            eprintln!("{}\npianotool: error: {}", PAGE_USAGE, text);
            return 2;
        }
    };
    posix::catch_interrupt_gently();
    let mut w = posix::Real::new();
    let library = match &opt.scales {
        Some(path) => match Library::of_directory(path) {
            Ok(library) => library,
            Err(e) => return flash::ending(&mut w, Err(e)),
        },
        None => Library::inside(),
    };
    monitor::run(&mut w, &opt, Arc::new(library))
}

fn flash_tool(args: &[String]) -> i32 {
    let (opt, file) = match parsed("flash", flash::USAGE, flash::HELP, flash::parse(args)) {
        Ok(args) => args,
        Err(code) => return code,
    };
    posix::catch_interrupt();
    let mut w = posix::Real::new();
    flash::run(&mut w, &opt, file.as_deref(), inside::TILE_FACTORY)
}

fn update_tool(args: &[String]) -> i32 {
    let opt = match parsed("update", update::USAGE, update::HELP, update::parse(args)) {
        Ok(opt) => opt,
        Err(code) => return code,
    };
    posix::catch_interrupt();
    let mut w = posix::Real::new();
    update::run(&mut w, &opt, &inside::UPDATE)
}

fn hub_tool(args: &[String]) -> i32 {
    let (opt, file) = match parsed("hub", dfu::USAGE, dfu::HELP, dfu::parse(args)) {
        Ok(args) => args,
        Err(code) => return code,
    };
    posix::catch_interrupt();
    let mut w = posix::Real::new();
    dfu::run(&mut w, &opt, file.as_deref(), inside::HUB_FACTORY)
}

fn console_args(argv: &[String]) -> Result<Option<String>, ArgError> {
    let mut port = None;
    let mut args = Args::new(argv);
    while let Some(arg) = args.next()? {
        match arg {
            Arg::Option(name) if name == "--port" => port = Some(args.value("--port")?),
            Arg::Option(word) | Arg::Positional(word) => return Err(args::unknown(&word)),
        }
    }
    Ok(port)
}

fn console_tool(args: &[String]) -> i32 {
    let port = match parsed("console", CONSOLE_USAGE, CONSOLE_HELP, console_args(args)) {
        Ok(port) => port,
        Err(code) => return code,
    };
    posix::catch_interrupt();
    let mut w = posix::Real::new();
    let result = (|| -> Res<()> {
        let name = match port {
            Some(name) => name,
            None => w.find_hub()?,
        };
        w.open(&name)?;
        if std::io::stdin().is_terminal() {
            w.say(&format!(
                "the hub's console on {}. `help` lists what it knows; Ctrl-D or Ctrl-C ends this",
                name
            ));
        }
        w.console()
    })();
    w.close();
    match result {
        // how one leaves; the terminal has shown ^C and is still on that line
        Err(Error::Stop) => {
            w.say("");
            0
        }
        other => flash::ending(&mut w, other),
    }
}
