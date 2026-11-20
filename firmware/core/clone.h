/* A tile gives the blank tile behind one of its ports its first program:
 * DESIGN.md, "A blank tile's first program".
 *
 * The blank tile's chip sits in its ROM bootloader. This is the other end
 * of that conversation, in the words of Artery's PM0005: 115200 baud with
 * even parity, 0x7F for the ROM to measure the speed by, then erase, write,
 * read back and start. What is sent is what this tile runs: its own program,
 * for the slot it runs from, and its own bootloader.
 *
 * The order is chosen so that a clone cut short leaves a chip that cannot
 * start anything, and so comes back in its ROM for the next try:
 *   1. the program, and the bootloader without its first 256 bytes;
 *   2. all of that read back and compared;
 *   3. the bootloader's first 256 bytes, with the vector table the chip
 *      starts from, read back too;
 *   4. the ROM's jump to the start of flash.
 *
 * Like the rest of core/ it touches no hardware and never waits. The tile
 * program takes the port away from the node while a clone runs (tile.c) and
 * calls:
 *   clone_rx()       with the bytes the port received,
 *   clone_tx()       when the port's transmitter is free, for bytes to send,
 *   clone_tick()     about once a millisecond,
 *   clone_swapped()  to learn which way round the port's pins should be.
 * As with a node, the pins are to be set before clone_tx() is asked. */
#ifndef PIANO_CLONE_H
#define PIANO_CLONE_H

#include "fw.h"

#define CLONE_BAUD      115200u     /* 8 data bits, even parity, 1 stop bit */
#define CLONE_BLOCK     256u        /* the most one Read or Write Memory carries */

/* Times, in milliseconds. */
#define CLONE_SETTLE_MS 5u          /* the line rests this long at its new setting before a 0x7F */
#define CLONE_SYNC_MS   50u         /* for the answer to one 0x7F */
#define CLONE_SYNC_TRIES 4          /* pins one way, the other, and both again */
#define CLONE_ACK_MS    100u        /* for the ROM's answer to a command or an address */
#define CLONE_ERASE_MS  3000u       /* ... to one sector's erase */
#define CLONE_WRITE_MS  1000u       /* ... to a block to write: the block's way there included */
#define CLONE_READ_MS   500u        /* for a block read back */

/* What OP_CLONE's status reply says (CLONE_INFO_LEN bytes):
 *   0   state
 *   1   the port
 *   2   step: how far it is, or where it stopped
 *   3   error: why it stopped
 *   4   bytes written and read back so far (4)
 *   8   bytes to write and read back in all (4) */
#define CLONE_INFO_LEN  12u

enum {
    CLONE_NEVER = 0,        /* not since this program started */
    CLONE_RUNNING = 1,
    CLONE_DONE = 2,         /* the new tile was told to start */
    CLONE_NOBODY = 3,       /* no ROM answered the 0x7F: nothing was changed */
    CLONE_FAILED = 4,
};

enum {
    CLONE_AT_NONE = 0,
    CLONE_AT_SYNC = 1,      /* 0x7F */
    CLONE_AT_ID = 2,        /* Get Device ID: one whole answer before anything is erased */
    CLONE_AT_ERASE = 3,
    CLONE_AT_WRITE = 4,
    CLONE_AT_CHECK = 5,
    CLONE_AT_LAST = 6,      /* the bootloader's first block */
    CLONE_AT_GO = 7,
};

enum {
    CLONE_ERR_NONE = 0,
    CLONE_ERR_SILENCE = 1,  /* no answer in time */
    CLONE_ERR_NACK = 2,     /* the ROM refused */
    CLONE_ERR_BYTE = 3,     /* a byte that is neither of the ROM's two answers, or one nobody asked for */
    CLONE_ERR_DIFFERS = 4,  /* what was read back is not what was written */
    CLONE_ERR_IMAGE = 5,    /* this tile's own program or bootloader is not fit to copy */
};

typedef struct {
    const uint8_t *mem;         /* the chip's flash as memory, from FW_FLASH_BASE; NULL: none */
    uint8_t slot;               /* the slot this program runs from */

    /* what the status says */
    uint8_t state, port, step, error;
    uint32_t done, total;

    bool swapped;               /* the port's pins, as the try in hand wants them */
    uint32_t image_len, boot_len;

    /* where in the step */
    uint8_t tries;              /* SYNC: tries begun */
    bool settling;              /* SYNC: the line rests before the next 0x7F, until `deadline` */
    uint8_t phase;              /* which part of a command's exchange is out */
    uint8_t region;             /* 0 the program, 1 the bootloader behind its first block, 2 that block */
    bool reading;               /* the region is being read back, not written */
    uint32_t at;                /* ERASE: place in the list of sectors. Else: offset in the region */
    uint16_t block;             /* bytes of the block in hand */

    /* the answer that is due */
    uint8_t wait;               /* nothing, an ACK, or bytes */
    uint16_t want, got;         /* bytes: how many, and how many came */
    const uint8_t *same_as;     /* bytes: what they must be; NULL: anything */
    uint8_t last;               /* bytes: the last one */
    uint32_t deadline;

    /* bytes still to send */
    uint8_t out[CLONE_BLOCK + 2];
    uint16_t out_len, out_at;
} clone_t;

/* mem: the chip's flash as memory, from FW_FLASH_BASE (NULL: this tile
 * cannot clone). slot: the one this program runs from. */
void clone_init(clone_t *c, const uint8_t *mem, uint8_t slot);

/* Begin on a port. False, with the reason in the status, if this tile has
 * nothing fit to copy. The caller has seen to it that no clone runs and
 * that the port is free. */
bool clone_start(clone_t *c, uint8_t port, uint32_t now);

static inline bool clone_running(const clone_t *c)
{
    return c->state == CLONE_RUNNING;
}

/* False: send on the cable's pin A and listen on pin B. */
static inline bool clone_swapped(const clone_t *c)
{
    return c->swapped;
}

void clone_rx(clone_t *c, const uint8_t *data, size_t len, uint32_t now);
void clone_tick(clone_t *c, uint32_t now);

/* Up to `max` bytes to send now; 0: none. */
size_t clone_tx(clone_t *c, uint8_t *out, size_t max);

void clone_info(const clone_t *c, uint8_t out[CLONE_INFO_LEN]);

#endif
