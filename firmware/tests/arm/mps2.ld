/* The whole of synthbench in the 4 MB of memory that QEMU's MPS2 boards
 * have at address 0, where the processor looks for its vectors. QEMU puts
 * the file there itself, so nothing needs copying. See start.c. */
ENTRY(reset)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x00000000, LENGTH = 4M
}

SECTIONS
{
    .text : {
        KEEP(*(.vectors))
        *(.text*)
        *(.rodata*)
        KEEP(*(.init)) KEEP(*(.fini))
        *(.ARM.extab*) *(.ARM.exidx*) *(.eh_frame*)
        . = ALIGN(4);
    } > RAM

    .data : {
        *(.data*)
        KEEP(*(.preinit_array)) KEEP(*(.init_array*)) KEEP(*(.fini_array*))
        . = ALIGN(4);
    } > RAM

    .bss (NOLOAD) : {
        __bss_start__ = .;
        *(.bss*)
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > RAM

    end = .;
    __end__ = .;
    __stack = ORIGIN(RAM) + LENGTH(RAM);
}
