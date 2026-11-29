/* clone.c against a chip's ROM (romsim.c): a tile with a program and a
 * bootloader, a cable that joins the pins one way or the other, and at its
 * far end a chip that waits in its ROM. */
#include "clone.h"
#include "flashsim.h"
#include "proto.h"
#include "romsim.h"
#include "t.h"
#include "util.h"

#define PER_MS      10u         /* bytes a line carries in a millisecond at 115200 baud */
#define SETTINGS    (FW_SLOTS_END + FW_SECTOR - FW_FLASH_BASE)
#define ERASED      0xFFFFFFFFu

static struct {
    flashsim_t src, dst;        /* the tile's own flash, and the blank chip's */
    clone_t c;
    romsim_t rom;
    uint32_t now;
    uint8_t slot;
    uint32_t image_len, boot_len;

    bool crossed;               /* the cable joins pin A to pin B */
    bool rom_on;                /* a chip in its ROM is at the far end */
    size_t max;                 /* what the port's transmitter takes at once */

    /* the port's UART, as tile/main.c runs it */
    bool swapped;
    uint8_t wire[FRAME_MAX_WIRE];
    size_t wire_len, wire_at;

    /* what happened */
    unsigned sent;              /* bytes the port sent */
    size_t biggest;             /* the most clone_tx() gave at once */
    uint8_t vectors_step;       /* the step in which the chip's first word was written */
    bool vectors_last;          /* ... and everything else was in place by then */
} b;

/* The ROM listens on the cable's pin B and sends on pin A, as a port that is
 * not swapped does: the two hear each other when just one of them is turned
 * round, by its UART or by the cable. */
static bool joined(void)
{
    return b.rom_on && b.swapped != b.crossed;
}

static const uint8_t *src_at(uint32_t addr)
{
    return b.src.mem + (addr - FW_FLASH_BASE);
}

static const uint8_t *dst_at(uint32_t addr)
{
    return b.dst.mem + (addr - FW_FLASH_BASE);
}

/* Everything of the copy but the bootloader's first block is in the chip. */
static bool rest_copied(void)
{
    uint32_t slot = fw_slot_addr(b.slot);

    return memcmp(dst_at(slot), src_at(slot), b.image_len) == 0 &&
           (b.boot_len <= CLONE_BLOCK ||
            memcmp(b.dst.mem + CLONE_BLOCK, b.src.mem + CLONE_BLOCK, b.boot_len - CLONE_BLOCK) == 0);
}

static bool all_copied(void)
{
    return rest_copied() && memcmp(b.dst.mem, b.src.mem, FW_BOOT_LEN) == 0;
}

/* A tile that runs a program of `image_len` bytes from `slot` behind a
 * bootloader of `boot_len`, and a chip whose flash holds what an earlier
 * life left there: an old program in each slot, the first one confirmed, a
 * bootloader's worth of other bytes, and settings. */
static void setup(uint8_t slot, uint32_t image_len, uint32_t boot_len)
{
    static uint8_t image[FW_IMAGE_MAX];

    memset(&b, 0, sizeof b);
    b.slot = slot;
    b.image_len = image_len;
    b.boot_len = boot_len;
    b.max = FRAME_MAX_WIRE;
    b.rom_on = true;
    b.now = 1000;

    flashsim_init(&b.src, 1);
    flashsim_boot(&b.src, boot_len, 7);
    flashsim_image(image, image_len, KIND_TILE, slot, 5, SIM_ACT_RUN, 11);
    flashsim_put(&b.src, slot, image, image_len);

    flashsim_init(&b.dst, 2);
    flashsim_boot(&b.dst, FW_BOOT_LEN, 99);
    flashsim_image(image, 0x6000, KIND_TILE, FW_SLOT_A, 2, SIM_ACT_RUN, 21);
    flashsim_put(&b.dst, FW_SLOT_A, image, 0x6000);
    flashsim_trailer(&b.dst, FW_SLOT_A, FW_GOOD, 9);
    flashsim_image(image, 0x5000, KIND_TILE, FW_SLOT_B, 3, SIM_ACT_RUN, 22);
    flashsim_put(&b.dst, FW_SLOT_B, image, 0x5000);
    flashsim_trailer(&b.dst, FW_SLOT_B, FW_GOOD, 8);
    memset(b.dst.mem + SETTINGS, 0xA5, 64);

    romsim_init(&b.rom, b.dst.mem);
    clone_init(&b.c, b.src.mem, slot);
}

/* The chip is as it comes from the factory. */
static void blank(void)
{
    memset(b.dst.mem, 0xFF, sizeof b.dst.mem);
}

static void step(void)
{
    uint8_t buf[PER_MS];
    size_t n;

    b.now++;
    clone_tick(&b.c, b.now);

    /* A transmitter that is free turns its pins round, if that is wanted,
     * and takes the next bytes. */
    if (b.wire_at == b.wire_len) {
        b.swapped = clone_swapped(&b.c);
        b.wire_len = clone_tx(&b.c, b.wire, b.max);
        b.wire_at = 0;
        if (b.wire_len > b.biggest)
            b.biggest = b.wire_len;
    }
    n = b.wire_len - b.wire_at;
    if (n > PER_MS)
        n = PER_MS;
    if (n && joined())
        romsim_rx(&b.rom, b.wire + b.wire_at, n, CLONE_BAUD, b.now);
    b.wire_at += n;
    b.sent += (unsigned)n;

    if (b.rom_on) {
        n = romsim_tx(&b.rom, buf, sizeof buf, b.now);
        if (n && joined() && b.rom.baud == CLONE_BAUD) {
            clone_rx(&b.c, buf, n, b.now);
        } else if (joined()) {
            /* at another speed than the port's: what a UART at twice the
             * ROM's makes of its ACK, two bytes with nothing wrong with them */
            static const uint8_t other[] = { 0x86, 0xFE };

            while (n--)
                clone_rx(&b.c, other, sizeof other, b.now);
        }
    }

    if (!b.vectors_step && get32(b.dst.mem) != ERASED && b.rom.erases) {
        b.vectors_step = b.c.step;
        b.vectors_last = rest_copied();
    }
}

/* Until the clone is over; returns the milliseconds that took. */
static unsigned run(void)
{
    unsigned ms = 0;

    while (clone_running(&b.c) && ms < 120000) {
        step();
        ms++;
    }
    return ms;
}

static unsigned clone(uint8_t port)
{
    CHECK(clone_start(&b.c, port, b.now));
    CHECK(clone_running(&b.c));
    return run();
}

static void check_done(void)
{
    fw_flash_t flash = flashsim_flash(&b.dst);
    uint8_t other = b.slot == FW_SLOT_A ? FW_SLOT_B : FW_SLOT_A;
    fw_image_t image;
    bool trial = true;

    CHECK_EQ(b.c.state, CLONE_DONE);
    CHECK_EQ(b.c.error, CLONE_ERR_NONE);
    CHECK_EQ(b.c.step, CLONE_AT_GO);
    CHECK_EQ(b.c.total, 2u * (b.image_len + b.boot_len));
    CHECK_EQ(b.c.done, b.c.total);
    CHECK(b.rom.went);
    CHECK(!b.rom.mass_erased);

    /* the chip holds the tile's bootloader and nothing else in those 8 KB,
     * and the tile's program in the slot the tile runs it from */
    CHECK(all_copied());
    CHECK(fw_image_check(b.dst.mem, b.slot, &image));
    CHECK_EQ(image.kind, KIND_TILE);
    CHECK_EQ(image.version, 5);
    CHECK_EQ(image.length, b.image_len);

    /* nothing else there passes for a program, and the slot has no trailer:
     * the bootloader starts this one, and not on trial */
    CHECK(!fw_image_check(b.dst.mem, other, &image));
    CHECK_EQ(fw_slot_state(b.dst.mem, b.slot), FW_NONE);
    CHECK_EQ(fw_slot_state(b.dst.mem, other), FW_NONE);
    CHECK_EQ(fw_boot_choose(&flash, &trial), b.slot);
    CHECK(!trial);

    /* the settings are whose they were */
    for (unsigned i = 0; i < 64; i++)
        CHECK_EQ(b.dst.mem[SETTINGS + i], 0xA5);

    /* the block the chip starts from went in last */
    CHECK_EQ(b.vectors_step, CLONE_AT_LAST);
    CHECK(b.vectors_last);
}

/* The chip cannot start anything: a power cycle finds it in its ROM again. */
static void check_no_start(void)
{
    CHECK_EQ(get32(b.dst.mem), ERASED);
    CHECK_EQ(get32(b.dst.mem + 4), ERASED);
}

/* ------------------------------------------------------------------- tests --- */

static void whole_clone(void)
{
    unsigned ms;

    /* about what the real ones measure; a cable that joins A to A */
    setup(FW_SLOT_A, 0x4A44, FLASHSIM_BOOT_LEN);
    ms = clone(PORT_E);
    check_done();
    CHECK(b.swapped);
    CHECK_EQ(b.c.port, PORT_E);
    CHECK(b.biggest <= FRAME_MAX_WIRE);
    CHECK(ms < 15000);
    printf("  clone: %u KB of program and %u bytes of bootloader in %u ms\n",
           (unsigned)(b.image_len / 1024u), (unsigned)b.boot_len, ms);
    /* one sector to an Erase: the bootloader's four, the program's ten, the
     * slot's last and the other slot's two ends */
    CHECK_EQ(b.rom.erases, 4 + 10 + 3);
    CHECK_EQ(b.rom.writes, 75 + 9);
    CHECK_EQ(b.rom.reads, 75 + 9);

    /* the same onto a chip that is new */
    setup(FW_SLOT_A, 0x4A44, FLASHSIM_BOOT_LEN);
    blank();
    memset(b.dst.mem + SETTINGS, 0xA5, 64);
    clone(PORT_N);
    check_done();
}

/* A tile that runs from its second slot gives that: the program is linked
 * for the place it is in. */
static void from_slot_b(void)
{
    setup(FW_SLOT_B, 0x3004, FLASHSIM_BOOT_LEN);
    b.crossed = true;
    clone(PORT_S);
    check_done();
    CHECK(!b.swapped);
    CHECK(memcmp(dst_at(FW_SLOT_B_ADDR), src_at(FW_SLOT_B_ADDR), b.image_len) == 0);
}

/* Bootloaders of other sizes, the one-block one and the full 8 KB, and a
 * program as long as a slot takes. */
static void sizes(void)
{
    setup(FW_SLOT_A, FLASHSIM_IMAGE_MIN, 200);
    clone(PORT_W);
    check_done();

    setup(FW_SLOT_A, 0x1000, CLONE_BLOCK);
    clone(PORT_W);
    check_done();

    setup(FW_SLOT_B, 0x1100, CLONE_BLOCK + 4);
    clone(PORT_W);
    check_done();

    setup(FW_SLOT_A, FW_IMAGE_MAX, FW_BOOT_LEN);
    b.crossed = true;
    clone(PORT_W);
    check_done();
    CHECK_EQ(b.rom.erases, 4 + 60 + 3);
}

/* Nothing answers: an empty socket, a tile that runs a program, a chip that
 * is dead. Four 0x7F, two each way round, and that is all that was said. */
static void nobody(void)
{
    unsigned ms;

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom_on = false;
    ms = clone(PORT_N);
    CHECK_EQ(b.c.state, CLONE_NOBODY);
    CHECK_EQ(b.c.error, CLONE_ERR_SILENCE);
    CHECK_EQ(b.c.step, CLONE_AT_SYNC);
    CHECK_EQ(b.c.done, 0);
    CHECK_EQ(b.sent, CLONE_SYNC_TRIES);
    CHECK_NEAR(ms, CLONE_SYNC_TRIES * (CLONE_SETTLE_MS + CLONE_SYNC_MS), 8);
    CHECK_EQ(b.rom.commands, 0);

    /* and what arrives meanwhile is noise */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom_on = false;
    CHECK(clone_start(&b.c, PORT_N, b.now));
    for (unsigned i = 0; i < 400 && clone_running(&b.c); i++) {
        static const uint8_t junk[] = { 0x00, 0xFF, 0x55, 0x7F, 0xAA };

        step();
        clone_rx(&b.c, junk, sizeof junk, b.now);
    }
    CHECK_EQ(b.c.state, CLONE_NOBODY);
}

/* A ROM that measured its speed before, for a clone that was broken off or
 * for the script on the PC, takes two 0x7F for a bad command and says so:
 * that is an answer too, and the fourth try at the latest brings it. */
static void rom_knows_the_speed(void)
{
    static const uint8_t sync = 0x7F;

    for (int crossed = 0; crossed < 2; crossed++) {
        uint8_t ack;

        setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
        b.crossed = crossed;
        romsim_rx(&b.rom, &sync, 1, CLONE_BAUD, b.now);
        b.now += 5;
        CHECK_EQ(romsim_tx(&b.rom, &ack, 1, b.now), 1);
        clone(PORT_E);
        check_done();
        CHECK_EQ(b.sent > 4, true);
    }
}

/* A ROM that something else spoke to first. It measured its speed by a byte
 * that was not 0x7F, and has one that is nobody's: what it says is no
 * answer, of what it is told it understands nothing, and its flash stays as
 * it is. The chip's next start is the way out. */
static void rom_misled(void)
{
    static uint8_t before[FLASHSIM_LEN];

    for (int crossed = 0; crossed < 2; crossed++) {
        setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
        b.crossed = crossed;
        memcpy(before, b.dst.mem, sizeof before);
        romsim_noise(&b.rom, 1, 1000000u, b.now);       /* the first byte of a tile's frame */
        CHECK(b.rom.misled);
        CHECK(b.rom.baud != 0 && b.rom.baud != 1000000u && b.rom.baud != CLONE_BAUD);
        CHECK_EQ(b.rom.stray, 1);
        CHECK(!romsim_idle(&b.rom));                    /* its ACK, to whoever that was */

        clone(PORT_E);
        CHECK_EQ(b.c.state, CLONE_NOBODY);
        CHECK_EQ(b.c.step, CLONE_AT_SYNC);
        CHECK_EQ(b.c.done, 0);
        CHECK(b.rom.stray > 1);                         /* it heard, and made nothing of it */
        CHECK_EQ(b.rom.commands, 0);
        CHECK(!memcmp(before, b.dst.mem, sizeof before));

        romsim_restart(&b.rom);
        CHECK(!b.rom.misled);
        clone(PORT_E);
        check_done();
    }
}

/* Noise before the ROM's answer to the 0x7F does not count as that answer. */
static void noise_at_the_start(void)
{
    static const uint8_t junk[] = { 0x00, 0xF8, 0x80 };

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    CHECK(clone_start(&b.c, PORT_E, b.now));
    clone_rx(&b.c, junk, sizeof junk, b.now);
    step();
    clone_rx(&b.c, junk, sizeof junk, b.now);
    run();
    check_done();
}

/* A chip with its flash locked answers and refuses the erase: nothing of
 * it is changed. */
static void rom_refuses(void)
{
    static uint8_t before[FLASHSIM_LEN];

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    memcpy(before, b.dst.mem, sizeof before);
    b.rom.protect = true;
    clone(PORT_E);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_ERASE);
    CHECK_EQ(b.c.error, CLONE_ERR_NACK);
    CHECK_EQ(b.c.done, 0);
    CHECK(memcmp(before, b.dst.mem, sizeof before) == 0);
    CHECK(!b.rom.went);
    CHECK_EQ(clone_tx(&b.c, b.wire, sizeof b.wire), 0);
}

/* What is read back is not what was written: the clone stops, and the chip
 * is left without the block it would start from. */
static void read_back_differs(void)
{
    /* one bit of the program */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom.corrupt = FW_SLOT_A_ADDR - FW_FLASH_BASE + 0x1234;
    clone(PORT_E);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_CHECK);
    CHECK_EQ(b.c.error, CLONE_ERR_DIFFERS);
    CHECK(b.c.done >= b.c.total / 2 && b.c.done < b.c.total);
    CHECK(!b.rom.went);
    check_no_start();

    /* one of the bootloader behind its first block */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom.corrupt = 0x400;
    clone(PORT_E);
    CHECK_EQ(b.c.step, CLONE_AT_CHECK);
    CHECK_EQ(b.c.error, CLONE_ERR_DIFFERS);
    check_no_start();

    /* a sector of the program that the ROM said it erased and did not */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom.skip_erase = (FW_SLOT_A_ADDR - FW_FLASH_BASE) / FW_SECTOR + 2u;
    clone(PORT_E);
    CHECK_EQ(b.c.step, CLONE_AT_CHECK);
    CHECK_EQ(b.c.error, CLONE_ERR_DIFFERS);
    check_no_start();

    /* one bit of the first block itself: the last thing that can go wrong
     * before the chip is told to start, and it is not told */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom.corrupt = 0x40;
    clone(PORT_E);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_LAST);
    CHECK_EQ(b.c.error, CLONE_ERR_DIFFERS);
    CHECK(!b.rom.went);
    CHECK(rest_copied());
}

/* The chip falls silent with the clone half done, the cable pulled or the
 * power gone: the clone gives up when an answer is overdue. */
static void silence_in_the_middle(void)
{
    unsigned ms;

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.rom.dies_after = 3;
    ms = clone(PORT_E);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_WRITE);
    CHECK_EQ(b.c.error, CLONE_ERR_SILENCE);
    CHECK_EQ(b.c.done, 2 * CLONE_BLOCK);
    CHECK(ms < 3000);
    check_no_start();

    /* the next one, after a power cycle that puts the chip in its ROM
     * again, goes through */
    b.rom.dies_after = 0;
    romsim_restart(&b.rom);
    b.wire_len = b.wire_at = 0;
    b.vectors_step = 0;
    b.rom.erases = 0;
    clone(PORT_E);
    check_done();

    /* pulled during the erase */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    CHECK(clone_start(&b.c, PORT_E, b.now));
    while (b.c.step != CLONE_AT_ERASE)
        step();
    b.rom_on = false;
    ms = run();
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_ERASE);
    CHECK_EQ(b.c.error, CLONE_ERR_SILENCE);
    CHECK_NEAR(ms, CLONE_ERASE_MS, CLONE_ERASE_MS);
}

/* A byte that is neither of the ROM's answers, and a byte when none is due. */
static void stray_bytes(void)
{
    static const uint8_t junk = 0x55, ack = 0x79;

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    CHECK(clone_start(&b.c, PORT_E, b.now));
    while (b.c.step != CLONE_AT_WRITE || b.wire_at == b.wire_len)
        step();
    /* the port is in the middle of sending a block */
    clone_rx(&b.c, &ack, 1, b.now);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_WRITE);
    CHECK_EQ(b.c.error, CLONE_ERR_BYTE);

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    CHECK(clone_start(&b.c, PORT_E, b.now));
    while (b.c.step != CLONE_AT_ERASE || b.wire_at != b.wire_len || b.c.phase != 1)
        step();
    /* an erase is on its way, and its answer is due */
    b.rom_on = false;
    clone_rx(&b.c, &junk, 1, b.now);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_ERASE);
    CHECK_EQ(b.c.error, CLONE_ERR_BYTE);
    /* over is over */
    clone_rx(&b.c, &ack, 1, b.now);
    for (int i = 0; i < 5000; i++)
        step();
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.error, CLONE_ERR_BYTE);

    /* an ID that goes on and on is not an ID */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    CHECK(clone_start(&b.c, PORT_E, b.now));
    while (b.c.step != CLONE_AT_ID || b.c.wait == 0 || b.wire_at != b.wire_len)
        step();
    b.rom_on = false;
    clone_rx(&b.c, &ack, 1, b.now);
    clone_rx(&b.c, (const uint8_t[]){ 200 }, 1, b.now);
    CHECK_EQ(b.c.state, CLONE_FAILED);
    CHECK_EQ(b.c.step, CLONE_AT_ID);
    CHECK_EQ(b.c.error, CLONE_ERR_BYTE);
    CHECK_EQ(b.rom.erases, 0);
}

/* The transmitter may take its bytes a few at a time. */
static void small_chunks(void)
{
    static const size_t max[] = { 1, 7, 64 };

    for (unsigned i = 0; i < sizeof max / sizeof max[0]; i++) {
        setup(FW_SLOT_A, 0x1004, 600);
        b.max = max[i];
        clone(PORT_E);
        check_done();
        CHECK_EQ(b.biggest, max[i]);
    }
}

static void status(void)
{
    uint8_t info[CLONE_INFO_LEN], zero[CLONE_INFO_LEN] = { 0 };

    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    clone_info(&b.c, info);
    CHECK(memcmp(info, zero, sizeof info) == 0);
    CHECK_EQ(info[0], CLONE_NEVER);
    CHECK(!clone_running(&b.c));
    CHECK_EQ(clone_tx(&b.c, b.wire, sizeof b.wire), 0);

    CHECK(clone_start(&b.c, PORT_S, b.now));
    while (b.c.step != CLONE_AT_CHECK)
        step();
    clone_info(&b.c, info);
    CHECK_EQ(info[0], CLONE_RUNNING);
    CHECK_EQ(info[1], PORT_S);
    CHECK_EQ(info[2], CLONE_AT_CHECK);
    CHECK_EQ(info[3], CLONE_ERR_NONE);
    CHECK_EQ(get32(info + 4), 0x2000 + FLASHSIM_BOOT_LEN - CLONE_BLOCK);
    CHECK_EQ(get32(info + 8), 2 * (0x2000 + FLASHSIM_BOOT_LEN));

    run();
    clone_info(&b.c, info);
    CHECK_EQ(info[0], CLONE_DONE);
    CHECK_EQ(info[1], PORT_S);
    CHECK_EQ(info[2], CLONE_AT_GO);
    CHECK_EQ(info[3], CLONE_ERR_NONE);
    CHECK_EQ(get32(info + 4), get32(info + 8));

    /* the next one begins from nothing */
    romsim_restart(&b.rom);
    b.wire_len = b.wire_at = 0;
    CHECK(clone_start(&b.c, PORT_W, b.now));
    clone_info(&b.c, info);
    CHECK_EQ(info[0], CLONE_RUNNING);
    CHECK_EQ(info[1], PORT_W);
    CHECK_EQ(info[2], CLONE_AT_SYNC);
    CHECK_EQ(get32(info + 4), 0);
}

static void refused(uint8_t port)
{
    uint8_t info[CLONE_INFO_LEN];

    CHECK(!clone_start(&b.c, port, b.now));
    CHECK(!clone_running(&b.c));
    clone_info(&b.c, info);
    CHECK_EQ(info[0], CLONE_FAILED);
    CHECK_EQ(info[1], port);
    CHECK_EQ(info[3], CLONE_ERR_IMAGE);
    for (int i = 0; i < 200; i++)
        step();
    CHECK_EQ(b.sent, 0);
    CHECK_EQ(b.c.state, CLONE_FAILED);
}

/* A tile gives only what it can vouch for: a whole tile program, in the
 * slot it runs from, behind something that can be a bootloader. */
static void nothing_fit_to_copy(void)
{
    static uint8_t image[0x2000];

    /* no flash to read: a tile on a PC */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    clone_init(&b.c, NULL, FW_SLOT_A);
    refused(PORT_E);

    /* a program that was put there without a slot */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    clone_init(&b.c, b.src.mem, FW_NO_SLOT);
    refused(PORT_N);

    /* the slot it says it runs from holds nothing whole */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    clone_init(&b.c, b.src.mem, FW_SLOT_B);
    refused(PORT_E);
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    b.src.mem[FW_SLOT_A_ADDR - FW_FLASH_BASE + 0x1000] ^= 1;
    refused(PORT_E);

    /* a hub's program */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    flashsim_image(image, sizeof image, KIND_HUB, FW_SLOT_A, 5, SIM_ACT_RUN, 3);
    flashsim_put(&b.src, FW_SLOT_A, image, sizeof image);
    refused(PORT_S);

    /* no bootloader: the program was put there with a debugger */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    memset(b.src.mem, 0xFF, FW_BOOT_LEN);
    refused(PORT_W);

    /* a bootloader whose first two words cannot be a stack and a start */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    put32(b.src.mem, FW_RAM_END + 4u);
    refused(PORT_W);
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    put32(b.src.mem + 4, FW_FLASH_BASE + 8u);       /* not Thumb */
    refused(PORT_W);
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    put32(b.src.mem + 4, (FW_FLASH_BASE + FLASHSIM_BOOT_LEN) | 1u);  /* behind its end */
    refused(PORT_W);

    /* and after a refusal a good one goes through */
    setup(FW_SLOT_A, 0x2000, FLASHSIM_BOOT_LEN);
    clone_init(&b.c, b.src.mem, FW_SLOT_B);
    CHECK(!clone_start(&b.c, PORT_E, b.now));
    clone_init(&b.c, b.src.mem, FW_SLOT_A);
    clone(PORT_E);
    check_done();
}

int main(void)
{
    RUN(whole_clone);
    RUN(from_slot_b);
    RUN(sizes);
    RUN(nobody);
    RUN(rom_knows_the_speed);
    RUN(rom_misled);
    RUN(noise_at_the_start);
    RUN(rom_refuses);
    RUN(read_back_differs);
    RUN(silence_in_the_middle);
    RUN(stray_bytes);
    RUN(small_chunks);
    RUN(status);
    RUN(nothing_fit_to_copy);
    return T_DONE();
}
