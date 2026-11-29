/* The tile program, minus the hardware: a node, its keys, and what the two
 * say to the hub (NOTE, STATE, INFO, POS, RAW) and do for it (CMD).
 *
 * The port code, or the simulator, calls:
 *   tile_rx()     with bytes a port received,
 *   tile_scan()   with each finished ADC scan,
 *   tile_tick()   about once a millisecond,
 *   tile_line()   and then tile_tx() when a port's transmitter is free,
 *   tile_actions() after tile_tick(), for the things only hardware can do.
 *
 * One thing it does to hardware itself: a firmware update writes the new
 * program to flash from inside tile_rx(), through the functions that
 * tile_set_flash() was given.
 *
 * A port is a cable to a neighbour, with one exception: while this tile
 * gives a blank tile its first program (clone.h), that port is a line to a
 * chip's ROM, at another speed and with a parity bit, and carries no frames. */
#ifndef PIANO_TILE_H
#define PIANO_TILE_H

#include "clone.h"
#include "fw.h"
#include "keys.h"
#include "node.h"
#include "store.h"

/* What tile_actions() can ask for. */
#define TILE_ACT_SAVE        0x01u  /* write tile_save_image() to flash, then tile_save_done() */
#define TILE_ACT_REBOOT      0x02u
#define TILE_ACT_BOOTLOADER  0x04u  /* restart into the ROM bootloader */

#define TILE_REPLY_MAX       (2 + REPLY_MAX_DATA)   /* counter, status, data */

typedef struct {
    node_t node;
    keys_t keys;
    uint32_t now;               /* the time of the call in progress, for the note callback */
    uint32_t started;

    uint8_t events;             /* NOTE frames made so far */
    uint32_t next_state, next_info, next_pos, next_again, next_raw;

    bool raw;                   /* RAW frames are wanted */
    uint8_t raw_scan;           /* counts the scans sent as RAW */
    uint16_t adc[KEYS_N];       /* the last scan */
    uint8_t depth_sent[KEYS_N]; /* what the hub was last told */
    uint16_t pos_at[KEYS_N];    /* where the key's sensor was then: keys_field() */
    uint8_t pos_from;           /* where the next POS starts looking, so no key starves */
    uint8_t pos_again;          /* this many keys from there on are told whether they changed or not */

    /* commands */
    uint8_t epoch;              /* node.epoch when the counters below were last good */
    bool have_cmd, have_bcast;
    uint8_t last_cmd, last_bcast;       /* counter of the last command run: aimed here, or for all */
    uint8_t reply[TILE_REPLY_MAX];      /* the reply to last_cmd, to send again on a repeat */
    uint8_t reply_len;                  /* 0: none (yet) */
    bool saving;                /* a SAVE waits for the flash */
    bool save_reply;            /* ... and its sender for a reply, */
    uint8_t save_counter;       /* ... with this counter */

    uint8_t actions;            /* TILE_ACT_ bits not yet collected */
    uint8_t later;              /* TILE_ACT_REBOOT or _BOOTLOADER, due at later_at */
    uint32_t later_at;

    fw_t fw;                    /* the program in flash, and the next one on its way in */
    bool trial_over;            /* on trial for FW_TRIAL_MS, and nobody confirmed */

    clone_t clone;              /* a blank tile behind one port gets its first program */
} tile_t;

/* How a port's UART is to be set: 8 data bits and 1 stop bit always. */
typedef struct {
    uint32_t baud;
    char parity;                /* 'n' none, 'e' even */
    bool swapped;               /* false: it sends on the cable's pin A and listens on pin B */
} tile_line_t;

/* uid: the chip's 96-bit ID. record: what flash holds (may be NULL or
 * rubbish: then defaults). */
void tile_init(tile_t *t, const uint8_t uid[12], const uint8_t *record, size_t record_len,
               uint32_t scan_hz, uint32_t now);

/* After tile_init(): the chip's flash and the slot this program runs from,
 * for firmware updates (fw.h) and for giving a blank tile this program
 * (clone.h). A tile that is not told answers those commands with ST_UNKNOWN. */
void tile_set_flash(tile_t *t, const fw_flash_t *flash, uint8_t slot);

void tile_rx(tile_t *t, uint8_t port, const uint8_t *data, size_t len, uint32_t now);
void tile_scan(tile_t *t, uint32_t scan_no, const uint16_t adc[KEYS_N], uint32_t now);
void tile_tick(tile_t *t, uint32_t now);

/* How the port's UART has to be set before tile_tx() is asked. It changes
 * only between two frames, never with one half sent. */
void tile_line(const tile_t *t, uint8_t port, tile_line_t *line);

/* The port's transmitter is free: the next bytes for it, FRAME_MAX_WIRE at
 * most, in `wire`. Returns how many; 0: nothing to send. */
size_t tile_tx(tile_t *t, uint8_t port, uint8_t *wire);

/* The TILE_ACT_ bits that came up since the last call. */
unsigned tile_actions(tile_t *t);

/* For TILE_ACT_SAVE: the record to write, and how the writing went. */
void tile_save_image(const tile_t *t, uint8_t out[STORE_TILE_LEN]);
void tile_save_done(tile_t *t, bool ok);

#endif
