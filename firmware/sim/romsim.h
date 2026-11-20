/* A chip's ROM bootloader on a PC, as far as tools/flash_tile.py and
 * core/clone.c speak to it (Artery's PM0005, the device's side): 0x7F to
 * measure the speed by, then Get Version, Get Device ID, Read Memory, Write
 * Memory, Erase, Go and Reset Device.
 *
 * It works on a chip's flash as flashsim.h keeps it, all of it, the
 * bootloader's 8 KB and the settings included: the ROM knows nothing of
 * slots. Flash only loses bits when it is written, so a block written over
 * one that was not erased shows when it is read back.
 *
 * Bytes go in and bytes come out, the answer to an erase or a write after
 * the time that takes. Who carries them, on which pins and with what parity,
 * is the caller's affair; so is what the chip does after a Go or a Reset. */
#ifndef PIANO_ROMSIM_H
#define PIANO_ROMSIM_H

#include "flashsim.h"

#define ROMSIM_ERASE_MS     16u     /* one sector */
#define ROMSIM_WRITE_MS     11u     /* one block */
#define ROMSIM_ERASE_MAX    128u    /* sectors in one Erase */
#define ROMSIM_NEVER        0xFFFFFFFFu

typedef struct {
    uint8_t *mem;               /* the chip's flash: FLASHSIM_LEN bytes from FW_FLASH_BASE */

    /* for a test to set, after romsim_init() */
    uint8_t id[5];              /* what Get Device ID gives */
    bool protect;               /* access protection: no read, write, erase or go */
    bool no_reset;              /* an older ROM: Reset Device is unknown to it */
    uint32_t corrupt;           /* a write over this offset leaves one bit of it wrong */
    uint32_t skip_erase;        /* this sector is said to be erased and is not */
    unsigned dies_after;        /* falls silent with this many blocks written; 0: never */

    /* what happened */
    uint32_t baud;              /* the speed it measured; 0: not yet */
    bool deaf;                  /* it measured another byte than 0x7F: nothing reaches it now */
    unsigned commands, erases, writes, reads;
    bool mass_erased;
    bool went;                  /* Go to the start of flash was taken */
    bool reset;                 /* Reset Device was */

    /* the command in hand */
    uint8_t state, code;
    uint16_t need, have;
    uint32_t addr;
    uint16_t count;             /* bytes of a block; sectors of an erase */
    uint8_t check;              /* the XOR so far */
    uint8_t in[2u * ROMSIM_ERASE_MAX + 4u];

    /* the answer */
    uint8_t out[300];
    uint16_t out_len, out_at;
    uint32_t ready_at;
} romsim_t;

/* A ROM that has just started and has measured no speed. */
void romsim_init(romsim_t *r, uint8_t *mem);

/* The chip started its ROM again: what a test set stays, the rest is new. */
void romsim_restart(romsim_t *r);

/* Bytes that reached the ROM's receive pin at `baud`, with even parity. */
void romsim_rx(romsim_t *r, const uint8_t *data, size_t n, uint32_t baud, uint32_t now);

/* Up to `max` bytes the ROM sends now, at the speed it measured. */
size_t romsim_tx(romsim_t *r, uint8_t *out, size_t max, uint32_t now);

/* Nothing left to send: after `went` or `reset`, the moment the chip leaves
 * its ROM. */
static inline bool romsim_idle(const romsim_t *r)
{
    return r->out_at == r->out_len;
}

#endif
