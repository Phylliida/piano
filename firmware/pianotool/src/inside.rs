//! What this program flashes: the files `make` left in firmware/build/
//! when it was built.

use crate::update::BuiltIn;

/// A tile's whole flash: the bootloader and the program in slot A.
pub static TILE_FACTORY: &[u8] = include_bytes!("../../build/tile/tile_factory.bin");

/// The hub's whole flash, likewise.
pub static HUB_FACTORY: &[u8] = include_bytes!("../../build/hub/hub_factory.bin");

/// The programs as they go through the hub, for slot A and for slot B.
pub static UPDATE: BuiltIn = BuiltIn {
    tile: [
        include_bytes!("../../build/tile/tile_a.img"),
        include_bytes!("../../build/tile/tile_b.img"),
    ],
    hub: [
        include_bytes!("../../build/hub/hub_a.img"),
        include_bytes!("../../build/hub/hub_b.img"),
    ],
};

/// The instrument, for the page: synth/ as a browser runs it
/// (pianotool/sound/).
pub static SOUND_WASM: &[u8] = include_bytes!("../../build/pianotool/sound.wasm");

/// The scales the page has to choose from, as tools/scales_pack.py packed
/// them: the Scala scale archive's (library.rs). This one is no file of
/// build/: it is in the repository, beside the program's source.
pub static SCALES: &[u8] = include_bytes!("../scales.pack");

/// The instrument's patches as it numbers them: what `synthsim -l` said, a
/// number and a name a line.
static PATCHES: &str = include_str!("../../build/pianotool/patches.txt");

/// Their names, in that order.
pub fn patches() -> Vec<String> {
    PATCHES.lines().filter_map(|line| line.split_once(' ')).map(|(_, name)| name.to_string()).collect()
}
