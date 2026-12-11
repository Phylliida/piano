//! pianotool: the piano's PC tools in one file that needs nothing else.
//!
//! firmware/README.md says how it is used. What it flashes is inside it:
//! the files `make` left in firmware/build/ when this was built.

mod args;
mod flash;
mod hub;
mod image;
mod served;
mod world;

static TILE_FACTORY: &[u8] = include_bytes!("../../build/tile/tile_factory.bin");

fn main() {
    let argv: Vec<String> =
        std::env::args_os().skip(1).map(|a| a.to_string_lossy().into_owned()).collect();
    let code = match argv.first().map(String::as_str) {
        Some("--served") => served::main(&argv[1..], TILE_FACTORY),
        _ => {
            eprintln!("pianotool: not there yet");
            2
        }
    };
    std::process::exit(code);
}
