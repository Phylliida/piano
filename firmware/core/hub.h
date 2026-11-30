/* The hub program, minus the hardware: DESIGN.md, "Hub".
 *
 * It keeps a table of the tiles it hears, lays them out on a grid, turns
 * their NOTE, STATE and POS frames into MIDI, runs the console and its
 * streams of key events and depths, sends the tiles commands, and holds the
 * power policy.
 *
 * The port code, or the simulator, calls:
 *   hub_rx()            with bytes from the cable,
 *   hub_tick()          about once a millisecond,
 *   hub_tx()            when the cable's transmitter is free,
 *   hub_midi_get()      for the next MIDI message to give to USB,
 *   hub_midi_listener() when somebody may have begun to listen to those,
 *   hub_console_rx()    with characters the computer typed,
 *   hub_console_read()  for characters to show it,
 *   hub_actions()       after hub_tick(), for the things only hardware can do,
 *   power_step(&hub.power, ...) with the board's measurements.
 *
 * hub.c holds the table, the frames and the command jobs; grid.c the
 * layout; console.c the text.
 *
 * A firmware update (fw.h) goes through the console: `fw <tile> ...` sends
 * a tile its new program piece by piece, `fw hub ...` writes the hub's own
 * into flash, from inside hub_console_rx(). */
#ifndef PIANO_HUB_H
#define PIANO_HUB_H

#include "ch224.h"
#include "fw.h"
#include "node.h"
#include "notes.h"
#include "power.h"
#include "store.h"

#define HUB_MAX_TILES    32
#define HUB_MIDI_LEN     256    /* MIDI messages waiting for USB */
#define HUB_OUT_LEN      4096   /* console characters waiting for USB */
#define HUB_OUT_KEEP     2048   /* ... of which the `depth` stream leaves this many to the rest */
#define HUB_LINE_MAX     159    /* the longest command line: `fw <tile> write` is 121 */
#define HUB_PROBLEMS     8      /* cables that do not fit the grid, remembered */
#define HUB_KEY_BYTES    ((KEYS_N + 7) / 8)

#define HUB_QUIET_MS     20000u /* how long `bootloader <tile>` keeps the tiles quiet, unless told */

/* `power cycle`: the tiles lose their power for a moment, so that a blank
 * one comes back in its ROM bootloader (DESIGN.md, "A blank tile's first
 * program"). */
#define HUB_CYCLE_MS         300u   /* how long without power, unless told */
#define HUB_CYCLE_MIN_MS     50
#define HUB_CYCLE_MAX_MS     5000
#define HUB_CYCLE_CHARGE_MS  2500u  /* power on for this long first: a blank tile's capacitor fills */
#define HUB_CYCLE_BACK_MS    250u   /* ... and on again for this long before `ok`: the ROMs listen */
#define HUB_CYCLE_WAIT_MS    3000u  /* how long the power may take to come back */

/* What hub_actions() can ask for. */
#define HUB_ACT_SAVE        0x01u   /* write hub_save_image() to flash, then hub_save_done() */
#define HUB_ACT_REBOOT      0x02u
#define HUB_ACT_BOOTLOADER  0x04u   /* restart into the ROM bootloader (USB DFU) */
#define HUB_ACT_BRIDGE      0x08u   /* make the serial port a plain UART: see hub_t.bridge */

typedef struct {
    bool used;
    uint32_t id;
    uint32_t last_heard;
    bool silent;                /* not heard for TILE_SILENT_MS: its keys were let go */

    /* what its last INFO said */
    bool have_info;
    uint16_t version;
    uint8_t flags, cols, rows;
    uint8_t parent, hops;
    uint32_t nbr_id[TILE_PORTS];
    uint8_t nbr_port[TILE_PORTS];
    uint16_t uptime, crc_drops, queue_drops;
    bool have_rates;            /* false: a program from before the two rates, all at RATE_1M */
    uint8_t rates, slow;        /* two bits a port: RATE_*, SLOW_* */

    /* where it is */
    bool placed;
    int8_t u, v;

    /* its keys */
    uint8_t on[HUB_KEY_BYTES];  /* the keys the hub holds on */
    uint8_t diff[HUB_KEY_BYTES];/* the keys the last STATE disagreed about */
    uint8_t note[KEYS_N];       /* the MIDI note each held key started, 0xFF: none */
    uint8_t chan[KEYS_N];       /* MPE: the member channel that note is on (1..15);
                                 * 0xFF: on the one channel, and counted in `held` */
    bool have_events;
    uint8_t events;             /* the tile's event counter, as far as the hub has followed it */
    uint8_t behind;             /* STATEs in a row that carried an older counter */
    uint8_t depth[KEYS_N];      /* how far down each key is, 0 to 255, as its last POS said */
    uint8_t deep;               /* how many of those are not 0 */
    uint32_t pos_heard;         /* when the last POS came */

    bool have_counter;
    uint8_t last_counter;       /* the counter of the last command sent to it */
} hub_tile_t;

/* A cable the layout could not use. */
enum { PROBLEM_PORTS, PROBLEM_PLACE };
typedef struct {
    uint8_t what;               /* PROBLEM_PORTS: an E port cabled to an N port, say;
                                 * PROBLEM_PLACE: it would put two tiles in one place */
    uint32_t a, b;              /* the two tiles, lower ID first */
    uint8_t a_port, b_port;
} hub_problem_t;

/* What a console command that talks to tiles is doing. */
enum {                          /* what to print for a reply */
    JOB_NONE, JOB_PLAIN, JOB_PING, JOB_GET, JOB_CAL_STOP,
    JOB_FW_INFO,                /* what fw_info() gave */
    JOB_FW_AT,                  /* how far the tile has got with a new program */
    JOB_CLONE,                  /* how far it has got with a blank neighbour's (clone.h) */
};
enum {
    STAGE_TILES, STAGE_FLASH,
    STAGE_CHARGE, STAGE_OFF, STAGE_BACK,    /* `power cycle`: before, without, and with power again */
};

typedef struct {
    uint8_t kind;               /* JOB_NONE: the console is free */
    uint8_t stage;
    uint8_t op;
    uint8_t arg[CMD_MAX_ARGS];
    uint8_t arg_len;
    uint8_t param;              /* JOB_GET: which parameter */

    uint32_t target[HUB_MAX_TILES];
    uint8_t ntargets, at;       /* tiles to do, and how many are done */
    uint8_t failed;

    bool waiting;               /* a command is out, its reply is not in */
    bool replied;
    uint8_t counter, tries;
    uint32_t first_sent, sent_at;
    uint8_t reply[1 + REPLY_MAX_DATA];  /* status, data */
    uint8_t reply_len;
    uint32_t took;              /* ms from the first copy to the reply */

    bool then_flash;            /* after the tiles: save the hub's own settings */
    bool then_quiet;            /* after the tiles: QUIET to everybody for quiet_ms */
    bool flash_done, flash_ok;
    uint16_t quiet_ms;
    uint16_t off_ms;            /* `power cycle`: how long without power */
} hub_job_t;

typedef struct {
    uint32_t baud;
    char parity;                /* 'n', 'e' or 'o' */
    bool swapped;               /* false: send on pin A, listen on pin B */
} hub_bridge_t;

typedef struct {
    uint32_t notes_old;         /* NOTE frames that came after a newer one */
    uint32_t notes_lost;        /* NOTE frames that never came (gaps in the counter) */
    uint32_t healed_on, healed_off;     /* keys set right by STATE */
    uint32_t silent;            /* times a tile went silent with keys down or not */
    uint32_t no_room;           /* frames from tiles the table had no room for */
    uint32_t midi_lost;         /* MIDI messages dropped: nobody took them */
    uint32_t out_lost;          /* console characters dropped likewise */
    uint32_t no_answer;         /* commands given up on */
} hub_stats_t;

/* A member channel of the MPE zone. */
typedef struct {
    uint8_t count;              /* how many keys have a note on it */
    uint8_t note;               /* the note that started on it last, 0xFF: none yet */
    uint8_t press;              /* the channel pressure it was told last */
    uint8_t tile, key;          /* the key that started that note, while it holds it: its
                                 * depth is the channel's pressure. tile 0xFF: nobody */
    uint16_t bend;              /* the pitch bend it was told last */
    uint32_t seq;               /* when its last note started, if it has one; if not, when
                                 * its last one stopped: by hub_t.voice_seq. 0: never used */
} hub_voice_t;

typedef struct {
    node_t node;
    hub_settings_t set;
    uint32_t now;               /* the time of the call in progress */
    uint32_t started;

    hub_tile_t tile[HUB_MAX_TILES];
    uint8_t held[128];          /* how many keys hold each MIDI note; not for MPE's */
    hub_voice_t voice[NOTES_MPE_MAX];   /* MPE: voice[i] is MIDI channel i + 2, as musicians count */
    uint32_t voice_seq;         /* counts the notes that started or freed a channel */

    /* the grid */
    bool grid_dirty;            /* the layout has to be worked out again */
    uint8_t width, height;      /* in tiles; 0 when no tile is placed */
    hub_problem_t problem[HUB_PROBLEMS];
    uint8_t nproblems;

    /* MIDI out: a ring of three-byte messages */
    uint8_t midi[HUB_MIDI_LEN][3];
    uint16_t midi_head, midi_count;

    /* console: the line being typed, and a ring of characters to show */
    char line[HUB_LINE_MAX + 1];
    uint8_t line_len;
    bool line_over;             /* the line was too long */
    char out[HUB_OUT_LEN];
    uint16_t out_head, out_count;
    bool stream_events;         /* print every key event, and what tiles log */
    uint32_t stream_adc;        /* print this tile's RAW frames; 0: nobody's */
    bool stream_depth;          /* print the keys' depths as they change */
    /* The depths the computer has yet to be told, a bit a key, by the
     * tile's place in the table: they outlive the tile that had the place. */
    uint8_t depth_new[HUB_MAX_TILES][HUB_KEY_BYTES];
    uint8_t depth_from[HUB_MAX_TILES];  /* where a place's next line starts looking */
    uint8_t depth_next;         /* the place whose turn it is */
    bool depth_due;             /* some bit of depth_new is set */

    /* commands to tiles */
    hub_job_t job;
    uint8_t counter;            /* the last command counter used */
    bool have_bcast;
    uint8_t last_bcast;         /* ... and the last one used for everybody */
    uint8_t bcast_left;         /* copies of the command for everybody still to send */
    uint32_t bcast_next;
    uint8_t bcast[CMD_HEAD_LEN + 4];
    uint8_t bcast_len;

    /* things only hardware can do */
    uint8_t actions;            /* HUB_ACT_ bits not yet collected */
    uint8_t later;              /* HUB_ACT_REBOOT or _BOOTLOADER, due at later_at */
    uint32_t later_at;
    hub_bridge_t bridge;
    bool bridging;

    fw_t fw;                    /* the hub's own program, and a new one on its way in */
    bool trial_over;            /* nobody confirmed this program in time: restart asked for */

    power_t power;
    ch224_t pd;                 /* the port sets this up and polls it; the console shows it */
    hub_stats_t stats;
} hub_t;

/* uid: the chip's 96-bit ID. record: what flash holds (may be NULL or
 * rubbish: then defaults). */
void hub_init(hub_t *h, const uint8_t uid[12], const uint8_t *record, size_t record_len,
              uint32_t now);

/* Where the hub's program lives, for `fw hub`: call it after hub_init().
 * slot: the one this program runs from. Without this call the hub answers
 * `fw hub` with "does not know that". A program that runs on trial (fw.h)
 * asks for HUB_ACT_REBOOT when nobody has typed `fw hub confirm` within
 * FW_TRIAL_MS. */
void hub_set_flash(hub_t *h, const fw_flash_t *flash, uint8_t slot);

void hub_rx(hub_t *h, const uint8_t *data, size_t len, uint32_t now);
void hub_tick(hub_t *h, uint32_t now);

static inline size_t hub_tx(hub_t *h, uint8_t *wire)
{
    return node_tx(&h->node, 0, wire);
}

static inline bool hub_swapped(const hub_t *h)
{
    return node_swapped(&h->node, 0);
}

static inline uint8_t hub_rate(const hub_t *h)
{
    return node_rate(&h->node, 0);
}

/* The next MIDI message (status, two data bytes; a message of two bytes
 * has 0 for its third). False: none. */
bool hub_midi_get(hub_t *h, uint8_t msg[3]);

/* The channel (0..15) for what is meant for every note: the one channel,
 * or in MPE the zone's master channel. */
static inline uint8_t hub_midi_main(const hub_t *h)
{
    return h->set.mpe ? 0 : h->set.channel;
}

/* Somebody may have begun to listen: the computer has set MIDI up, or
 * takes messages again after a time without. In MPE that listener is told
 * the zone and its member channels' pitch bend range, and "all notes off"
 * on every member channel (a synth that knows zones takes that from the
 * master channel; one that only has sixteen channels needs it here).
 * Without MPE there is nothing to tell. */
void hub_midi_listener(hub_t *h);

/* Take new settings; they have to be settings_ok(). Notes that sound are
 * stopped first if their note offs would go to another place afterwards,
 * and the synth is told of a zone that is new, changed or gone. */
void hub_set(hub_t *h, const hub_settings_t *s);

/* Characters from the computer. Returns how many were taken: fewer than
 * `len` when a command is still running, and then the rest should be
 * offered again later. While the bridge is on they are thrown away. */
size_t hub_console_rx(hub_t *h, const uint8_t *data, size_t len, uint32_t now);

/* Characters for the computer; returns how many were written to buf. */
size_t hub_console_read(hub_t *h, uint8_t *buf, size_t max);

/* The HUB_ACT_ bits that came up since the last call. */
unsigned hub_actions(hub_t *h);

/* For HUB_ACT_SAVE: the record to write, and how the writing went. */
void hub_save_image(const hub_t *h, uint8_t out[STORE_HUB_LEN]);
void hub_save_done(hub_t *h, bool ok);

/* The bridge (HUB_ACT_BRIDGE) is over: the serial port is the console again
 * and the cable speaks the protocol again, unless the quiet that a
 * `bootloader <tile>` or `quiet` began before the bridge still has time to
 * run: then the cable stays silent until that is over (see node_pause()). */
void hub_bridge_end(hub_t *h, uint32_t now);

/* ---- between hub.c, grid.c and console.c ---- */

#define KEY_BIT(map, k)  (((map)[(k) >> 3] >> ((k) & 7)) & 1u)

/* Work out where every tile is: sets placed, u, v, width, height, problems. */
void grid_layout(hub_t *h);

/* The tile with this ID, or NULL. */
hub_tile_t *hub_find(hub_t *h, uint32_t id);

/* The tile on the hub's own cable, or 0. */
uint32_t hub_root(const hub_t *h);

/* `depth on` and `depth off`. On: the keys that are down are told first;
 * every other key is at 0. */
void hub_depth_stream(hub_t *h, bool on);

/* Add text to the console's output. hub_say ends the line too. */
void hub_print(hub_t *h, const char *f, ...) __attribute__((format(printf, 2, 3)));
void hub_say(hub_t *h, const char *f, ...) __attribute__((format(printf, 2, 3)));

/* Start a command job; the console is busy until it has printed its `ok`
 * or `error`. The targets are in h->job.target already. */
void hub_job_start(hub_t *h, uint8_t kind, uint8_t op, const uint8_t *arg, uint8_t arg_len);

/* Send a command to every tile, without replies. */
void hub_broadcast(hub_t *h, uint8_t op, const uint8_t *arg, uint8_t arg_len);

/* Start the job that takes the tiles' power away for `ms` milliseconds. The
 * hub forgets every tile, every link and its own call (node_hush): what
 * comes back may be a ROM bootloader, and those are not spoken to. */
void hub_power_cycle(hub_t *h, uint16_t ms);

/* Stop every note that sounds. Keys that are down stay silent until they
 * are pressed again. */
void hub_release_all(hub_t *h);

/* That, and MIDI's "all notes off"; and what hub_midi_listener() does. */
void hub_panic(hub_t *h);

/* Run one console line. */
void console_line(hub_t *h, char *line);

/* What a job prints for one tile's reply. */
void console_reply(hub_t *h, const hub_tile_t *t, uint8_t status, const uint8_t *data, uint8_t n);

const char *console_param_name(uint8_t param);
const char *console_status_name(uint8_t status);

#endif
