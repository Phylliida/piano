//! What this program flashes: the files `make` left in firmware/build/
//! when it was built.

use crate::update::BuiltIn;

/// A tile's whole flash: the bootloader and the program in slot A.
pub static TILE_FACTORY: &[u8] = include_bytes!("../../build/tile/tile_factory.bin");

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
