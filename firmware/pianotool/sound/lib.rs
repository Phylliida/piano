//! sound.wasm is sound.c and synth/ and nothing of Rust's own: this file is
//! here so that rustc links them, since it brings the linker for
//! WebAssembly and, in its compiler_builtins, the functions of math.h and
//! string.h that the C calls. The Makefile gives it the C as objects.
#![no_std]

#[panic_handler]
fn panic(_: &core::panic::PanicInfo) -> ! {
    loop {}
}
