/* The bootloader: the first 8 KB of the chip's flash, the same in a tile and
 * in the hub. The chip starts here after every reset. It looks at the two
 * program slots (core/fw.h), starts the program that fw_boot_choose() names,
 * and that is all: it has one pin (BOOT0, below), no clock but the one the
 * chip starts with (8 MHz), and it never changes a program. New programs are
 * received by the program that is running, into the other slot.
 *
 * It is not updated over the network. What it is made of is this file,
 * core/fw.c and the chip's flash driver; keep it that small.
 *
 * Nothing here has run on a chip yet.
 *
 * ---- going to the ROM bootloader ----
 *
 * Two ways lead from here into the chip's own ROM bootloader (UART on
 * USART1/2/3, USB DFU): a program asked for it before the reset
 * (port_bootloader(), the word in PORT_MAILBOX), or neither slot holds a
 * program.
 *
 * The chip has no register that maps the boot memory in place of flash
 * (SCFG's MEM_MAP_SEL is read-only), so the way in is "method 2" of
 * Artery's note AN0008, "Jump to Boot Memory": leave a mark that survives a
 * reset, reset, and before anything is switched on (clocks at their reset
 * state, PLL off, no interrupt enabled) load the stack pointer and the start
 * address from the first two words of the boot memory.
 *
 * Three differences from the note: the mark is a word in RAM that no
 * start-up code clears, where the note uses a battery-domain register; the
 * jump is at the top of main(), where the note's is at the top of
 * SystemInit() (Artery's SystemInit only puts the clock back on the
 * internal oscillator); and the vector table register is pointed at the boot
 * memory, which the note leaves alone.
 *
 * Not verified: the note was written for and tried on another chip of the
 * family and names no address for this one. 0x1FFFA400 is the boot memory's
 * start in the AT32F405 datasheet (table 5, 20 KB). It has not been tried.
 * If it does not work, the BOOT0 pad still does.
 *
 * ---- BOOT0, on a tile ----
 *
 * A tile's BOOT0 pin (PF11) sits on a capacitor that the 3.3 V rail fills in
 * half a second (tile_circuit.py, "boot"): that is how a blank tile comes up
 * in its ROM bootloader after a power cycle, with nothing to press, and gets
 * its first program from the tile next to it (core/clone.h). A tile with a
 * program must never come up there, so from here on the pin is held low and
 * the capacitor stays empty: before a tile's program is started, and by the
 * program itself (tile/main.c). The pin lets go at every reset, but a reset
 * is over long before the capacitor has anything in it.
 *
 * The one time the capacitor is full when this runs is right after the first
 * program was written: the ROM jumps here with whatever it had switched on.
 * Then: the pin low, 200 ms for the capacitor to empty (it takes 16 ms to
 * lose two thirds), and a reset by the watchdog, after which the chip starts
 * from flash, clean. Nothing is written before that reset, so a new program
 * does not lose its one trial to it.
 *
 * What makes a chip a tile is a whole tile program in one of its slots. The
 * hub has no capacitor: its BOOT0 has a button to 3.3 V, and its pin is left
 * alone. So is the pin of a chip with no program, which goes on into the ROM
 * and after the next power cycle starts there by itself. */
#include "flash.h"
#include "fw.h"
#include "port.h"

#define BOOT_ROM  0x1FFFA400u

/* Start what begins with the vector table at `table`: the stack pointer
 * from its first word, the start address from its second. */
static void start(uint32_t table) __attribute__((noreturn));
static void start(uint32_t table)
{
    const uint32_t *v = (const uint32_t *)table;
    uint32_t sp = v[0], pc = v[1];

    SCB->VTOR = table;
    __asm volatile("msr msp, %0\n"
                   "bx %1\n" : : "r"(sp), "r"(pc));
    for (;;) {
    }
}

/* The chip's slow oscillator (LICK, 40 kHz, give or take a third) divided
 * by 64, counted down from `count`: 625 to the second. Once started, only a
 * reset stops it; the program has to keep it from running out
 * (port_alive()). The order of the calls is that of Artery's example
 * wdt/wdt_reset. */
#define WATCHDOG_TRIAL  2500u   /* about 4 s */
#define WATCHDOG_BOOT0  125u    /* about 200 ms: 130 to 300 */

static void watchdog_start(uint16_t count)
{
    wdt_register_write_enable(TRUE);
    wdt_divider_set(WDT_CLK_DIV_64);
    wdt_reload_value_set(count);
    wdt_counter_reload();
    wdt_enable();
}

#define BOOT0_GPIO  GPIOF
#define BOOT0_PIN   GPIO_PINS_11

static void boot0_low(void)
{
    gpio_init_type init;

    gpio_bits_reset(BOOT0_GPIO, BOOT0_PIN);
    gpio_default_para_init(&init);
    init.gpio_pins = BOOT0_PIN;
    init.gpio_mode = GPIO_MODE_OUTPUT;
    init.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    init.gpio_pull = GPIO_PULL_NONE;
    init.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init(BOOT0_GPIO, &init);
}

/* The kind of the program in a slot, of one that fw_boot_choose() named. */
static uint8_t kind_in(uint8_t slot)
{
    return ((const uint8_t *)fw_slot_addr(slot))[FW_HEADER_AT + FW_H_KIND];
}

int main(void)
{
    /* It only ever writes one word: "this image has been started once". */
    const fw_flash_t flash = { (const uint8_t *)FW_FLASH_BASE, NULL, NULL, flash_fw_program };
    bool trial;
    uint8_t slot;

    if (PORT_MAILBOX == PORT_MAILBOX_ROM) {
        PORT_MAILBOX = 0;
        start(BOOT_ROM);
    }

    /* BOOT0 high: on a tile, the ROM has just written the first program
     * and jumped here. Its interrupts, if it left any on, have nothing to
     * call in this program. */
    crm_periph_clock_enable(CRM_GPIOF_PERIPH_CLOCK, TRUE);
    if (gpio_input_data_bit_read(BOOT0_GPIO, BOOT0_PIN) == SET) {
        __disable_irq();
        if (fw_holds(flash.mem, KIND_TILE)) {
            boot0_low();
            watchdog_start(WATCHDOG_BOOT0);
            for (;;) {
            }
        }
        __enable_irq();
    }

    slot = fw_boot_choose(&flash, &trial);
    if (slot == FW_NO_SLOT)
        start(BOOT_ROM);
    if (kind_in(slot) == KIND_TILE)
        boot0_low();

    /* A new program's first run: if it hangs, the watchdog restarts the
     * chip, and the next choice is the program that ran before. */
    if (trial)
        watchdog_start(WATCHDOG_TRIAL);
    start(fw_slot_addr(slot));
}

/* The C library's start-up calls this before main(); the file that
 * usually holds it (crti.o) is left out of the link. */
void _init(void);
void _init(void)
{
}
