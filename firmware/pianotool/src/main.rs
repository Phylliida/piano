//! pianotool: the piano's PC tools in one file that needs nothing else.
//!
//! firmware/README.md says how it is used. What it flashes is inside it:
//! the files `make` left in firmware/build/ when this was built.

mod args;
mod flash;
mod hub;
mod image;
mod inside;
mod json;
mod model;
mod posix;
mod served;
mod update;
mod world;

use std::io::IsTerminal;

use args::{Arg, ArgError, Args};
use world::{Error, Res, World};

const USAGE: &str = "\
usage: pianotool COMMAND [-h] ...

  flash     give the tile on the hub's cable its first program, or (--blank)
            a whole keyboard of tiles that have none yet
  update    give every tile and the hub a new program, through the hub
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
        None => {
            eprintln!("{}", USAGE);
            2
        }
        Some((command, rest)) => match command.as_str() {
            "--served" => served::main(rest),
            "flash" => flash_tool(rest),
            "update" => update_tool(rest),
            "console" => console_tool(rest),
            "-h" | "--help" => {
                println!("{}", USAGE);
                0
            }
            other => {
                eprintln!("{}\npianotool: error: no command is called '{}'", USAGE, other);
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
