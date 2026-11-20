#include "clone.h"

#include <string.h>

#include "proto.h"
#include "util.h"

/* The ROM's words (PM0005). A command is its code and the code's complement;
 * an address goes out high byte first with the XOR of its bytes behind it. */
#define ROM_SYNC    0x7F
#define ROM_ACK     0x79
#define ROM_NACK    0x1F
#define ROM_GET_ID  0x02
#define ROM_READ    0x11
#define ROM_GO      0x21
#define ROM_WRITE   0x31
#define ROM_ERASE   0x44

enum { WAIT_NONE, WAIT_ACK, WAIT_BYTES };

/* The three pieces that are written and read back. */
enum { REGION_PROGRAM, REGION_BOOT_REST, REGION_BOOT_FIRST };

void clone_init(clone_t *c, const uint8_t *mem, uint8_t slot)
{
    memset(c, 0, sizeof *c);
    c->mem = mem;
    c->slot = slot;
}

/* ------------------------------------------------------------ what to copy --- */

/* How long this chip's bootloader is: its 8 KB without the erased end, in
 * whole words. 0: what is there is no bootloader. */
static uint32_t boot_length(const uint8_t *mem)
{
    uint32_t n = FW_BOOT_LEN;
    uint32_t stack = get32(mem), start = get32(mem + 4);

    while (n && mem[n - 1u] == 0xFF)
        n--;
    n = (n + 3u) & ~3u;
    if (stack <= FW_RAM_BASE || stack > FW_RAM_END || stack % 4u)
        return 0;
    if (!(start & 1u) || start - 1u < FW_FLASH_BASE + 8u || start - 1u >= FW_FLASH_BASE + n)
        return 0;
    return n;
}

/* The bootloader's first block: the one that is written last. */
static uint32_t boot_first(const clone_t *c)
{
    return c->boot_len < CLONE_BLOCK ? c->boot_len : CLONE_BLOCK;
}

static uint32_t region_addr(const clone_t *c, uint8_t region)
{
    switch (region) {
    case REGION_PROGRAM:
        return fw_slot_addr(c->slot);
    case REGION_BOOT_REST:
        return FW_FLASH_BASE + boot_first(c);
    default:
        return FW_FLASH_BASE;
    }
}

static uint32_t region_len(const clone_t *c, uint8_t region)
{
    switch (region) {
    case REGION_PROGRAM:
        return c->image_len;
    case REGION_BOOT_REST:
        return c->boot_len - boot_first(c);
    default:
        return boot_first(c);
    }
}

/* What is erased: the bootloader's sectors, the ones the program covers, the
 * slot's last one, where a trailer may be left, and the two ends of the other
 * slot, so that nothing there passes for a program. The tile's settings are
 * not touched. */
static uint32_t image_sectors(const clone_t *c)
{
    return (c->image_len + FW_SECTOR - 1u) / FW_SECTOR;
}

static uint32_t erase_count(const clone_t *c)
{
    return FW_BOOT_LEN / FW_SECTOR + image_sectors(c) + 3u;
}

static uint16_t erase_sector(const clone_t *c, uint32_t i)
{
    uint32_t boot = FW_BOOT_LEN / FW_SECTOR, image = image_sectors(c);
    uint32_t mine = (fw_slot_addr(c->slot) - FW_FLASH_BASE) / FW_SECTOR;
    uint32_t other = (fw_slot_addr(c->slot == FW_SLOT_A ? FW_SLOT_B : FW_SLOT_A) - FW_FLASH_BASE)
                     / FW_SECTOR;
    uint32_t last = FW_SLOT_LEN / FW_SECTOR - 1u;

    if (i < boot)
        return (uint16_t)i;
    i -= boot;
    if (i < image)
        return (uint16_t)(mine + i);
    i -= image;
    if (i == 0)
        return (uint16_t)(mine + last);
    return (uint16_t)(i == 1 ? other : other + last);
}

/* ------------------------------------------------------------- one exchange --- */

static void stop(clone_t *c, uint8_t state, uint8_t error)
{
    c->state = state;
    c->error = error;
    c->wait = WAIT_NONE;
    c->out_len = c->out_at = 0;
}

static void fail(clone_t *c, uint8_t error)
{
    stop(c, CLONE_FAILED, error);
}

/* `n` bytes of out[] are to go, and an ACK is due within `ms` of now. */
static void send(clone_t *c, uint16_t n, uint32_t ms, uint32_t now)
{
    c->out_len = n;
    c->out_at = 0;
    c->wait = WAIT_ACK;
    c->deadline = now + ms;
}

static void bytes(clone_t *c, uint16_t n, const uint8_t *same_as, uint32_t ms, uint32_t now)
{
    c->wait = WAIT_BYTES;
    c->want = n;
    c->got = 0;
    c->same_as = same_as;
    c->deadline = now + ms;
}

static uint8_t xor_of(const uint8_t *p, size_t n)
{
    uint8_t x = 0;

    while (n--)
        x ^= *p++;
    return x;
}

static void command(clone_t *c, uint8_t code, uint32_t now)
{
    c->out[0] = code;
    c->out[1] = (uint8_t)~code;
    c->phase = 0;
    send(c, 2, CLONE_ACK_MS, now);
}

static void address(clone_t *c, uint32_t a, uint32_t now)
{
    c->out[0] = (uint8_t)(a >> 24);
    c->out[1] = (uint8_t)(a >> 16);
    c->out[2] = (uint8_t)(a >> 8);
    c->out[3] = (uint8_t)a;
    c->out[4] = xor_of(c->out, 4);
    send(c, 5, CLONE_ACK_MS, now);
}

/* The line rests at its setting before the next thing is said. */
static void rest(clone_t *c, uint32_t now)
{
    c->settling = true;
    c->wait = WAIT_NONE;
    c->deadline = now + CLONE_SETTLE_MS;
}

/* ------------------------------------------------------------------- steps --- */

/* The next block of the piece in hand, the next piece, or the next step. */
static void next_block(clone_t *c, uint32_t now)
{
    for (;;) {
        uint32_t left = region_len(c, c->region) - c->at;

        if (left) {
            c->block = (uint16_t)(left < CLONE_BLOCK ? left : CLONE_BLOCK);
            command(c, c->reading ? ROM_READ : ROM_WRITE, now);
            return;
        }
        c->at = 0;
        if (c->step == CLONE_AT_LAST) {
            if (c->reading) {
                c->step = CLONE_AT_GO;
                command(c, ROM_GO, now);
                return;
            }
            c->reading = true;
        } else if (c->region == REGION_PROGRAM) {
            c->region = REGION_BOOT_REST;
        } else if (c->step == CLONE_AT_WRITE) {
            c->step = CLONE_AT_CHECK;
            c->region = REGION_PROGRAM;
            c->reading = true;
        } else {
            c->step = CLONE_AT_LAST;
            c->region = REGION_BOOT_FIRST;
            c->reading = false;
        }
    }
}

static void block_done(clone_t *c, uint32_t now)
{
    c->done += c->block;
    c->at += c->block;
    next_block(c, now);
}

/* An ACK inside Write Memory or Read Memory. */
static void block_ack(clone_t *c, uint32_t now)
{
    uint32_t addr = region_addr(c, c->region) + c->at;
    const uint8_t *own = c->mem + (addr - FW_FLASH_BASE);

    switch (c->phase) {
    case 0:     /* the command was taken */
        c->phase = 1;
        address(c, addr, now);
        break;
    case 1:     /* the address was taken */
        c->phase = 2;
        c->out[0] = (uint8_t)(c->block - 1u);
        if (c->reading) {
            c->out[1] = (uint8_t)~c->out[0];
            send(c, 2, CLONE_ACK_MS, now);
        } else {
            memcpy(c->out + 1, own, c->block);
            c->out[c->block + 1u] = xor_of(c->out, c->block + 1u);
            send(c, (uint16_t)(c->block + 2u), CLONE_WRITE_MS, now);
        }
        break;
    default:
        if (c->reading) {       /* the count was taken: the block follows */
            c->phase = 3;
            bytes(c, c->block, own, CLONE_READ_MS, now);
        } else {                /* the block is in the flash */
            block_done(c, now);
        }
        break;
    }
}

static void on_ack(clone_t *c, uint32_t now)
{
    switch (c->step) {
    case CLONE_AT_ID:
        if (c->phase == 0) {    /* the command was taken: a count comes, less one */
            c->phase = 1;
            bytes(c, 1, NULL, CLONE_ACK_MS, now);
        } else {                /* the answer is whole */
            c->step = CLONE_AT_ERASE;
            c->at = 0;
            command(c, ROM_ERASE, now);
        }
        break;
    case CLONE_AT_ERASE:
        if (c->phase == 0) {    /* one sector: how many, less one, and which */
            uint16_t sector = erase_sector(c, c->at);

            c->phase = 1;
            c->out[0] = 0;
            c->out[1] = 0;
            c->out[2] = (uint8_t)(sector >> 8);
            c->out[3] = (uint8_t)sector;
            c->out[4] = xor_of(c->out, 4);
            send(c, 5, CLONE_ERASE_MS, now);
        } else if (++c->at < erase_count(c)) {
            command(c, ROM_ERASE, now);
        } else {
            c->step = CLONE_AT_WRITE;
            c->region = REGION_PROGRAM;
            c->reading = false;
            c->at = 0;
            next_block(c, now);
        }
        break;
    case CLONE_AT_GO:
        if (c->phase == 0) {
            c->phase = 1;
            address(c, FW_FLASH_BASE, now);
        } else {
            stop(c, CLONE_DONE, CLONE_ERR_NONE);
        }
        break;
    default:
        block_ack(c, now);
        break;
    }
}

/* All the bytes that were due have come. */
static void on_bytes(clone_t *c, uint32_t now)
{
    if (c->step != CLONE_AT_ID) {
        block_done(c, now);
    } else if (c->phase == 1) {
        if (c->last > 15) {     /* an ID is a few bytes */
            fail(c, CLONE_ERR_BYTE);
            return;
        }
        c->phase = 2;
        bytes(c, (uint16_t)(c->last + 1u), NULL, CLONE_ACK_MS, now);
    } else {
        c->phase = 3;
        c->wait = WAIT_ACK;
        c->deadline = now + CLONE_ACK_MS;
    }
}

/* ---------------------------------------------------------------- the calls --- */

bool clone_start(clone_t *c, uint8_t port, uint32_t now)
{
    fw_image_t image;

    clone_init(c, c->mem, c->slot);
    c->port = port;
    c->state = CLONE_FAILED;
    c->error = CLONE_ERR_IMAGE;
    if (!c->mem || (c->slot != FW_SLOT_A && c->slot != FW_SLOT_B))
        return false;
    if (!fw_image_check(c->mem, c->slot, &image) || image.kind != KIND_TILE)
        return false;
    c->image_len = image.length;
    c->boot_len = boot_length(c->mem);
    if (!c->boot_len)
        return false;
    c->total = 2u * (c->image_len + c->boot_len);
    c->state = CLONE_RUNNING;
    c->error = CLONE_ERR_NONE;
    c->step = CLONE_AT_SYNC;
    rest(c, now);
    return true;
}

void clone_rx(clone_t *c, const uint8_t *data, size_t len, uint32_t now)
{
    for (size_t i = 0; i < len && c->state == CLONE_RUNNING; i++) {
        uint8_t b = data[i];

        if (c->settling)
            continue;
        if (c->step == CLONE_AT_SYNC) {
            /* An ACK: the ROM has measured the speed. A NACK: it had the
             * speed already and took two 0x7F for a bad command. Anything
             * else is noise. */
            if (c->out_at == c->out_len && (b == ROM_ACK || b == ROM_NACK)) {
                c->step = CLONE_AT_ID;
                rest(c, now);
            }
            continue;
        }
        if (c->out_at < c->out_len || c->wait == WAIT_NONE) {
            fail(c, CLONE_ERR_BYTE);
        } else if (c->wait == WAIT_ACK) {
            if (b == ROM_ACK)
                on_ack(c, now);
            else
                fail(c, b == ROM_NACK ? CLONE_ERR_NACK : CLONE_ERR_BYTE);
        } else if (c->same_as && c->same_as[c->got] != b) {
            fail(c, CLONE_ERR_DIFFERS);
        } else {
            c->last = b;
            if (++c->got == c->want)
                on_bytes(c, now);
        }
    }
}

void clone_tick(clone_t *c, uint32_t now)
{
    if (c->state != CLONE_RUNNING || !reached(now, c->deadline))
        return;
    if (c->settling) {
        c->settling = false;
        if (c->step == CLONE_AT_SYNC) {
            c->tries++;
            c->out[0] = ROM_SYNC;
            send(c, 1, CLONE_SYNC_MS, now);
        } else {
            command(c, ROM_GET_ID, now);
        }
    } else if (c->step != CLONE_AT_SYNC) {
        fail(c, CLONE_ERR_SILENCE);
    } else if (c->tries >= CLONE_SYNC_TRIES) {
        stop(c, CLONE_NOBODY, CLONE_ERR_SILENCE);
    } else {
        c->swapped = !c->swapped;
        rest(c, now);
    }
}

size_t clone_tx(clone_t *c, uint8_t *out, size_t max)
{
    size_t n = (size_t)(c->out_len - c->out_at);

    if (c->state != CLONE_RUNNING)
        return 0;
    if (n > max)
        n = max;
    memcpy(out, c->out + c->out_at, n);
    c->out_at = (uint16_t)(c->out_at + n);
    return n;
}

void clone_info(const clone_t *c, uint8_t out[CLONE_INFO_LEN])
{
    out[0] = c->state;
    out[1] = c->port;
    out[2] = c->step;
    out[3] = c->error;
    put32(out + 4, c->done);
    put32(out + 8, c->total);
}
