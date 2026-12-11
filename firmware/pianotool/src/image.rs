//! Program images and factory files: what tools/mkimage.py knows about
//! them, for telling what a file is. The numbers are core/fw.h's.

pub const FLASH_BASE: u32 = 0x0800_0000;
pub const SECTOR: usize = 2048;
pub const BOOT_LEN: usize = 0x2000;
pub const SLOT_LEN: usize = 0x1E800;
pub const SLOT_ADDR: [u32; 2] = [
    FLASH_BASE + BOOT_LEN as u32,
    FLASH_BASE + (BOOT_LEN + SLOT_LEN) as u32,
];
pub const SLOTS_END: u32 = SLOT_ADDR[1] + SLOT_LEN as u32; // 0x0803F000
pub const RAM_BASE: u32 = 0x2000_0000;
pub const RAM_END: u32 = 0x2001_9800;

pub const HEADER_AT: usize = 0x200;
/// magic, kind, 0, version, base, length: 16 bytes, little-endian.
pub const HEADER_SIZE: usize = 16;
pub const IMAGE_MAGIC: u32 = 0x474D_4950; // "PIMG"
pub const IMAGE_MIN: usize = HEADER_AT + HEADER_SIZE + 4;
pub const IMAGE_MAX: usize = SLOT_LEN - SECTOR; // a slot's last sector is its trailer's

pub const FACTORY_LEN: usize = (SLOTS_END - FLASH_BASE) as usize;

pub const KIND_TILE: u8 = 0; // core/proto.h
pub const KIND_HUB: u8 = 1;

#[derive(Debug, Clone, Copy, PartialEq)]
pub struct Image {
    pub kind: u8,
    pub version: u16,
    pub base: u32,
    pub slot: usize,
    pub length: usize,
    pub crc: u32,
}

/// Why the bytes are not what they were taken for.
pub type Bad = String;

pub fn kind_name(kind: u8) -> String {
    match kind {
        KIND_TILE => "tile".to_string(),
        KIND_HUB => "hub".to_string(),
        _ => format!("kind {}", kind),
    }
}

pub fn slot_name(slot: usize) -> char {
    if slot == 0 {
        'A'
    } else {
        'B'
    }
}

pub fn le32(data: &[u8], at: usize) -> u32 {
    u32::from_le_bytes([data[at], data[at + 1], data[at + 2], data[at + 3]])
}

/// zlib's CRC-32.
pub fn crc32(data: &[u8]) -> u32 {
    let mut crc = 0xFFFF_FFFFu32;
    for &b in data {
        crc ^= b as u32;
        for _ in 0..8 {
            crc = if crc & 1 != 0 { crc >> 1 ^ 0xEDB8_8320 } else { crc >> 1 };
        }
    }
    !crc
}

/// (kind, version, base, length) if `data` has an image header where one
/// belongs.
pub fn header(data: &[u8]) -> Option<(u8, u16, u32, u32)> {
    if data.len() < HEADER_AT + HEADER_SIZE {
        return None;
    }
    let h = &data[HEADER_AT..HEADER_AT + HEADER_SIZE];
    if le32(h, 0) != IMAGE_MAGIC {
        return None;
    }
    Some((h[4], u16::from_le_bytes([h[6], h[7]]), le32(h, 8), le32(h, 12)))
}

/// What the chip loads first: the stack pointer, and where to start,
/// which has to be in base+8 .. end-1.
pub fn check_vectors(data: &[u8], base: u64, end: u64) -> Result<(), Bad> {
    if data.len() < 8 {
        return Err("too short to be a program".to_string());
    }
    let (stack, start) = (le32(data, 0), le32(data, 4));
    if !(RAM_BASE < stack && stack <= RAM_END && stack % 4 == 0) {
        return Err(format!(
            "its first word, the stack pointer, is 0x{:08x}, which is not in RAM",
            stack
        ));
    }
    let at = start as u64;
    if !(start & 1 != 0 && base + 8 <= at - 1 && at - 1 < end) {
        return Err(format!(
            "its start address is 0x{:08x}, which is not in a program at 0x{:08x}",
            start, base
        ));
    }
    Ok(())
}

/// The image that `data` begins with. What follows it is not looked at.
/// The checks are those of fw_image_check() in core/fw.c.
pub fn parse(data: &[u8]) -> Result<Image, Bad> {
    let (kind, version, base, length) = match header(data) {
        Some(h) => h,
        None => return Err("no image header at 0x200".to_string()),
    };
    let slot = match SLOT_ADDR.iter().position(|&a| a == base) {
        Some(slot) => slot,
        None => return Err(format!("linked for 0x{:08x}, where no slot begins", base)),
    };
    let length = length as usize;
    if length == 0 {
        return Err("the header's length is not filled in: a program as the linker \
                    left it, not an image yet"
            .to_string());
    }
    if !(IMAGE_MIN..=IMAGE_MAX).contains(&length) || length % 4 != 0 {
        return Err(format!("the header's length is {}, which no image has", length));
    }
    if length > data.len() {
        return Err(format!("the header says {} bytes and there are {}", length, data.len()));
    }
    check_vectors(data, base as u64, base as u64 + length as u64 - 4)?;
    let crc = le32(data, length - 4);
    if crc != crc32(&data[..length - 4]) {
        return Err("the checksum at its end is not that of its bytes".to_string());
    }
    Ok(Image { kind, version, base, slot, length, crc })
}

/// An image file: the image and nothing after it.
pub fn parse_image(data: &[u8]) -> Result<Image, Bad> {
    let image = parse(data)?;
    let extra = data.len() - image.length;
    if extra != 0 {
        return Err(format!(
            "{} byte{} the image",
            extra,
            if extra == 1 { " follows" } else { "s follow" }
        ));
    }
    Ok(image)
}

fn rstrip_ff(data: &[u8]) -> &[u8] {
    let mut n = data.len();
    while n > 0 && data[n - 1] == 0xFF {
        n -= 1;
    }
    &data[..n]
}

pub fn is_blank(data: &[u8]) -> bool {
    data.iter().all(|&b| b == 0xFF)
}

pub fn check_boot(boot: &[u8]) -> Result<(), Bad> {
    if boot.len() > BOOT_LEN {
        return Err(format!(
            "the bootloader is {} bytes; it has room for {}",
            boot.len(),
            BOOT_LEN
        ));
    }
    if header(boot).is_some() {
        return Err("a program for a slot where the bootloader belongs".to_string());
    }
    check_vectors(boot, FLASH_BASE as u64, FLASH_BASE as u64 + boot.len() as u64)
}

/// The image in a factory file.
pub fn parse_factory(data: &[u8]) -> Result<Image, Bad> {
    if data.len() != FACTORY_LEN {
        return Err(format!("{} bytes; a factory file has {}", data.len(), FACTORY_LEN));
    }
    let mut boot = rstrip_ff(&data[..BOOT_LEN]).to_vec();
    while boot.len() % 4 != 0 {
        boot.push(0xFF);
    }
    check_boot(&boot)?;
    let image = parse(&data[BOOT_LEN..]).map_err(|e| format!("behind the bootloader: {}", e))?;
    if image.slot != 0 {
        return Err("the image behind the bootloader is linked for slot B".to_string());
    }
    if !is_blank(&data[BOOT_LEN + image.length..]) {
        return Err("something follows the image in slot A".to_string());
    }
    Ok(image)
}
