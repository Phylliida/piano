#include "tile.h"

#include <string.h>

#define RAW_PER_FRAME  20       /* a scan goes out as two RAW frames */

_Static_assert(FW_INFO_LEN <= REPLY_MAX_DATA, "FW_INFO has to fit a REPLY");
_Static_assert(4 + FW_CHUNK <= CMD_MAX_ARGS, "FW_WRITE has to fit a CMD");
_Static_assert(CLONE_INFO_LEN <= REPLY_MAX_DATA, "a clone's status has to fit a REPLY");
#define ST_LATER       0xFFu    /* not a status on the wire: the reply comes when the flash is done */

/* ---------------------------------------------------------- what it sends --- */

static void on_note(void *ctx, uint8_t key, bool on, uint16_t speed)
{
    tile_t *t = ctx;
    uint8_t body[NOTE_LEN - UP_HEAD_LEN];

    /* The counter moves even if the frame cannot be sent: the hub sees the
     * gap and takes the next STATE at its word. */
    t->events++;
    body[0] = t->events;
    body[1] = (uint8_t)(key | (on ? 0x80u : 0u));
    put16(body + 2, speed);
    node_send_up(&t->node, FT_NOTE, body, sizeof body);
}

static void send_state(tile_t *t)
{
    uint8_t body[STATE_LEN - UP_HEAD_LEN];

    body[0] = t->events;
    keys_bitmap(&t->keys, body + 1);
    node_send_up(&t->node, FT_STATE, body, sizeof body);
}

static void send_info(tile_t *t)
{
    const node_t *n = &t->node;
    uint8_t body[INFO_LEN - UP_HEAD_LEN];
    uint8_t flags = 0;
    uint32_t up = since(t->now, t->started) / 1000u;

    if (keys_measured(&t->keys) == KEYS_N)
        flags |= INFO_CALIBRATED;
    if (t->keys.calibrating)
        flags |= INFO_CALIBRATING;
    if (t->raw)
        flags |= INFO_RAW;
    if (t->fw.slot == FW_SLOT_B)
        flags |= INFO_SLOT_B;
    if (t->fw.trial)
        flags |= INFO_TRIAL;
    if (t->fw.staged)
        flags |= INFO_STAGED;

    put16(body, FW_VERSION);
    body[2] = flags;
    body[3] = KEYS_COLS;
    body[4] = KEYS_ROWS;
    body[5] = n->parent;
    body[6] = n->parent == PORT_NONE ? 0xFF : n->parent_hops;
    for (uint8_t p = 0; p < TILE_PORTS; p++) {
        put32(body + 7 + 5 * p, n->port[p].link.nbr_id);
        body[7 + 5 * p + 4] = n->port[p].link.nbr_port;
    }
    put16(body + 27, (uint16_t)(up > 0xFFFFu ? 0xFFFFu : up));
    put16(body + 29, n->crc_drops);
    put16(body + 31, n->queue_drops);
    node_rates(n, body + 33);
    node_send_up(&t->node, FT_INFO, body, sizeof body);
}

/* Is another depth of key i news to the hub? Not before the sensor has
 * moved `pos step` ADC counts from where it was when the last one was told.
 * A key that lies still wavers with its sensor's noise, by several of the
 * 255 where the magnet is far and a count of the ADC is a lot of travel, and
 * forty such keys would fill the cable. The two ends of the travel are news
 * however near, so that a key that is up is at 0 for everybody. */
static bool pos_news(const tile_t *t, uint8_t i, uint8_t d)
{
    int32_t far = keys_field(&t->keys, i) - (int32_t)t->pos_at[i];

    if (far < 0)
        far = -far;
    return d == 0 || d == 255 || far >= 16 * t->keys.param[PARAM_POS_STEP];
}

/* The depths mean something else now (another mode, level or swing), and
 * what was told may be wrong for a key that does not move. Counted from
 * rest, every key that is not lying there has news. */
static void pos_forget(tile_t *t)
{
    memset(t->pos_at, 0, sizeof t->pos_at);
}

/* The keys whose depth is news to the hub, and the next pos_again keys
 * whether or not: those say again what they said. */
static void send_pos(tile_t *t)
{
    uint8_t body[2 * POS_MAX_PAIRS];
    uint8_t n = 0, i = t->pos_from, seen;

    for (seen = 0; seen < KEYS_N && n < POS_MAX_PAIRS; seen++) {
        uint8_t d = keys_depth(&t->keys, i);
        if (d != t->depth_sent[i] && !pos_news(t, i, d))
            d = t->depth_sent[i];
        if (d != t->depth_sent[i] || seen < t->pos_again) {
            body[2 * n] = i;
            body[2 * n + 1] = d;
            n++;
        }
        i = (uint8_t)((i + 1) % KEYS_N);
    }
    if (n == 0 || !node_send_up(&t->node, FT_POS, body, (uint8_t)(2 * n)))
        return;                 /* not sent: the same keys are due next time */
    for (uint8_t j = 0; j < n; j++) {
        uint8_t k = body[2 * j];

        if (t->depth_sent[k] != body[2 * j + 1]) {
            t->depth_sent[k] = body[2 * j + 1];
            t->pos_at[k] = (uint16_t)keys_field(&t->keys, k);
        }
    }
    t->pos_from = i;
    t->pos_again = (uint8_t)(t->pos_again > seen ? t->pos_again - seen : 0);
}

static void send_raw(tile_t *t)
{
    uint8_t body[3 + 2 * RAW_PER_FRAME];

    t->raw_scan++;
    for (uint8_t first = 0; first < KEYS_N; first += RAW_PER_FRAME) {
        body[0] = t->raw_scan;
        body[1] = first;
        body[2] = RAW_PER_FRAME;
        for (uint8_t j = 0; j < RAW_PER_FRAME; j++)
            put16(body + 3 + 2 * j, t->adc[first + j]);
        node_send_up(&t->node, FT_RAW, body, sizeof body);
    }
}

/* --------------------------------------------------------------- commands --- */

/* Firmware update: fw.h. These stand still while the flash works: under a
 * millisecond for a write, tens of them where a sector is erased first. */
static uint8_t run_fw(tile_t *t, uint8_t op, const uint8_t *arg, uint8_t n, uint8_t *data,
                      uint8_t *dn)
{
    uint32_t next = 0;
    uint8_t status;

    if (t->fw.slot == FW_NO_SLOT)
        return ST_UNKNOWN;
    switch (op) {
    case OP_FW_INFO:
        fw_info(&t->fw, data);
        *dn = FW_INFO_LEN;
        return ST_OK;

    case OP_FW_BEGIN:
        if (n < 4)
            return ST_BAD_ARG;
        t->node.changed = true;         /* the INFO flags may change: tell the hub now */
        return fw_begin(&t->fw, get32(arg));

    case OP_FW_WRITE:
        if (n < 4)
            return ST_BAD_ARG;
        status = fw_write(&t->fw, get32(arg), arg + 4, (uint8_t)(n - 4), &next);
        break;

    case OP_FW_COMMIT:
        status = fw_commit(&t->fw, &next);
        t->node.changed = true;
        break;

    default:                            /* OP_FW_CONFIRM */
        t->node.changed = true;
        return fw_confirm(&t->fw);
    }
    /* where the image stands, so that a sender who lost count finds back */
    put32(data, next);
    *dn = 4;
    return status;
}

/* The port is not a cable now: a clone talks to a chip's ROM on it. */
static bool cloning(const tile_t *t, uint8_t port)
{
    return clone_running(&t->clone) && t->clone.port == port;
}

/* Do what a command says. Returns the status for the reply and, in
 * data/dn, what goes after it: REPLY_MAX_DATA bytes at most. */
static uint8_t run(tile_t *t, uint8_t op, const uint8_t *arg, uint8_t n, bool reply_wanted,
                   uint8_t counter, uint8_t *data, uint8_t *dn)
{
    *dn = 0;
    switch (op) {
    case OP_PING:
        return ST_OK;

    case OP_GET:
        if (n < 1)
            return ST_BAD_ARG;
        if (arg[0] < 1 || arg[0] > TILE_PARAMS)
            return ST_UNKNOWN;
        put32(data, (uint32_t)t->keys.param[arg[0]]);
        *dn = 4;
        return ST_OK;

    case OP_SET:
        if (n < 5)
            return ST_BAD_ARG;
        if (arg[0] < 1 || arg[0] > TILE_PARAMS)
            return ST_UNKNOWN;
        if (!keys_set_param(&t->keys, arg[0], (int32_t)get32(arg + 1)))
            return ST_BAD_ARG;
        pos_forget(t);
        return ST_OK;

    case OP_SAVE:
        if (t->saving)
            return ST_BUSY;
        t->saving = true;
        t->save_reply = reply_wanted;
        t->save_counter = counter;
        t->actions |= TILE_ACT_SAVE;
        return ST_LATER;

    case OP_CAL:
        if (n < 1 || arg[0] > CAL_FORGET)
            return ST_BAD_ARG;
        data[0] = keys_cal(&t->keys, arg[0]);
        pos_forget(t);
        if (arg[0] == CAL_STOP)
            *dn = 1;            /* how many keys were measured */
        t->node.changed = true; /* the INFO flags changed: tell the hub now */
        return ST_OK;

    case OP_RAW:
        if (n < 1 || arg[0] > 1)
            return ST_BAD_ARG;
        t->raw = arg[0] != 0;
        t->next_raw = t->now;
        t->node.changed = true;
        return ST_OK;

    case OP_REBOOT:
    case OP_BOOTLOADER:
        /* The REBOOT that started a new program is repeated by a hub that
         * did not hear the answer, and the repeat finds the new program, which
         * has never seen its counter. Obeyed, it would end the trial: the
         * bootloader starts a program on trial once. */
        if (op == OP_REBOOT && t->fw.trial && since(t->now, t->started) < FW_GUARD_MS)
            return ST_BUSY;
        t->later = op == OP_REBOOT ? TILE_ACT_REBOOT : TILE_ACT_BOOTLOADER;
        t->later_at = t->now + ACTION_DELAY_MS;
        return ST_OK;

    case OP_QUIET:
        if (n < 2)
            return ST_BAD_ARG;
        node_quiet(&t->node, get16(arg), t->now);
        return ST_OK;

    case OP_FW_INFO:
    case OP_FW_BEGIN:
    case OP_FW_WRITE:
    case OP_FW_COMMIT:
    case OP_FW_CONFIRM:
        /* each of these needs its answer: not for a command sent to everybody */
        return reply_wanted ? run_fw(t, op, arg, n, data, dn) : ST_UNKNOWN;

    case OP_CALL:
        if (n < 1 || arg[0] >= TILE_PORTS)
            return ST_BAD_ARG;
        if (cloning(t, arg[0]))
            return ST_BUSY;
        node_call(&t->node, arg[0]);
        return ST_OK;

    case OP_CLONE:
        if (!reply_wanted || !t->clone.mem)
            return ST_UNKNOWN;
        if (n == 0) {           /* how far the last one got */
            clone_info(&t->clone, data);
            *dn = CLONE_INFO_LEN;
            return ST_OK;
        }
        if (arg[0] >= TILE_PORTS)
            return ST_BAD_ARG;
        /* The port has to be one that nobody is on and nobody is looked for
         * on: what a ROM hears of a HELLO it takes for the byte to measure
         * the speed by, and hears nothing after that. */
        if (clone_running(&t->clone) || t->node.port[arg[0]].link.up || node_calls(&t->node, arg[0]))
            return ST_BUSY;
        return clone_start(&t->clone, arg[0], t->now) ? ST_OK : ST_FAILED;

    default:
        return ST_UNKNOWN;
    }
}

/* A hub that was gone long enough to be forgotten may be a different one,
 * or the same one started again: its counters mean nothing now. */
static void check_epoch(tile_t *t)
{
    if (t->epoch != t->node.epoch) {
        t->epoch = t->node.epoch;
        t->have_cmd = false;
        t->have_bcast = false;
        t->reply_len = 0;
    }
}

/* The node hands over a CMD aimed at this tile or at every tile. */
static void on_cmd(void *ctx, uint8_t port, uint8_t type, const uint8_t *pl, uint8_t len,
                   uint32_t now)
{
    tile_t *t = ctx;
    uint8_t data[REPLY_MAX_DATA], dn;

    (void)port;
    if (type != FT_CMD || len < CMD_HEAD_LEN)
        return;
    t->now = now;
    check_epoch(t);

    bool all = get32(pl) == ID_ALL;
    uint8_t counter = pl[4], op = pl[5];
    const uint8_t *arg = pl + CMD_HEAD_LEN;
    uint8_t n = (uint8_t)(len - CMD_HEAD_LEN);

    if (all) {
        /* For everybody: nobody answers, so the hub sends it several times
         * with one counter. Run it the first time. */
        if (t->have_bcast && counter == t->last_bcast)
            return;
        t->have_bcast = true;
        t->last_bcast = counter;
        run(t, op, arg, n, false, counter, data, &dn);
        return;
    }

    if (t->have_cmd && counter == t->last_cmd) {
        /* A repeat: the reply was lost. Say it again; do nothing twice. */
        if (t->reply_len)
            node_send_up(&t->node, FT_REPLY, t->reply, t->reply_len);
        return;
    }
    t->have_cmd = true;
    t->last_cmd = counter;
    t->reply_len = 0;

    uint8_t status = run(t, op, arg, n, true, counter, data, &dn);
    if (status == ST_LATER)
        return;
    t->reply[0] = counter;
    t->reply[1] = status;
    memcpy(t->reply + 2, data, dn);
    t->reply_len = (uint8_t)(2 + dn);
    node_send_up(&t->node, FT_REPLY, t->reply, t->reply_len);
}

void tile_save_image(const tile_t *t, uint8_t out[STORE_TILE_LEN])
{
    tile_record_t rec;

    memcpy(rec.param, t->keys.param, sizeof rec.param);
    keys_get_cal(&t->keys, rec.cal);
    store_tile_pack(&rec, out);
}

void tile_save_done(tile_t *t, bool ok)
{
    uint8_t reply[2];

    if (!t->saving)
        return;
    t->saving = false;
    if (!t->save_reply)
        return;
    reply[0] = t->save_counter;
    reply[1] = ok ? ST_OK : ST_FAILED;
    node_send_up(&t->node, FT_REPLY, reply, sizeof reply);
    if (t->have_cmd && t->last_cmd == t->save_counter) {
        memcpy(t->reply, reply, sizeof reply);
        t->reply_len = sizeof reply;
    }
}

/* ------------------------------------------------------------- the program --- */

void tile_init(tile_t *t, const uint8_t uid[12], const uint8_t *record, size_t record_len,
               uint32_t scan_hz, uint32_t now)
{
    tile_record_t rec;

    memset(t, 0, sizeof *t);
    node_init(&t->node, KIND_TILE, TILE_PORTS, id_from_uid(uid), on_cmd, t, now);
    keys_init(&t->keys, scan_hz, on_note, t);
    if (store_tile_unpack(record, record_len, &rec)) {
        /* parameters that make no sense leave the defaults; the calibration
         * is checked key by key */
        keys_load_params(&t->keys, rec.param);
        keys_load_cal(&t->keys, rec.cal);
    }
    t->now = now;
    t->started = now;
    t->epoch = t->node.epoch;
    /* not every tile at the same millisecond */
    t->next_state = now + rng_range(&t->node.rng, 1, STATE_PERIOD_MS);
    t->next_info = now + rng_range(&t->node.rng, 1, INFO_PERIOD_MS);
    t->next_pos = now;
    t->next_again = now + rng_range(&t->node.rng, 1, POS_AGAIN_MS);
    t->next_raw = now;
    fw_init(&t->fw, NULL, KIND_TILE, FW_NO_SLOT);
    clone_init(&t->clone, NULL, FW_NO_SLOT);
}

void tile_set_flash(tile_t *t, const fw_flash_t *flash, uint8_t slot)
{
    fw_init(&t->fw, flash, KIND_TILE, slot);
    clone_init(&t->clone, flash ? flash->mem : NULL, slot);
}

void tile_rx(tile_t *t, uint8_t port, const uint8_t *data, size_t len, uint32_t now)
{
    t->now = now;
    if (cloning(t, port))
        clone_rx(&t->clone, data, len, now);
    else
        node_rx(&t->node, port, data, len, now);
}

void tile_line(const tile_t *t, uint8_t port, tile_line_t *line)
{
    if (cloning(t, port)) {
        line->baud = CLONE_BAUD;
        line->parity = 'e';
        line->swapped = clone_swapped(&t->clone);
    } else {
        line->baud = rate_baud(node_rate(&t->node, port));
        line->parity = 'n';
        line->swapped = node_swapped(&t->node, port);
    }
}

size_t tile_tx(tile_t *t, uint8_t port, uint8_t *wire)
{
    if (cloning(t, port))
        return clone_tx(&t->clone, wire, FRAME_MAX_WIRE);
    return node_tx(&t->node, port, wire);
}

void tile_scan(tile_t *t, uint32_t scan_no, const uint16_t adc[KEYS_N], uint32_t now)
{
    t->now = now;
    memcpy(t->adc, adc, sizeof t->adc);
    keys_scan(&t->keys, scan_no, adc);
}

void tile_tick(tile_t *t, uint32_t now)
{
    t->now = now;
    node_tick(&t->node, now);
    clone_tick(&t->clone, now);
    check_epoch(t);

    if (t->later && reached(now, t->later_at)) {
        t->actions |= t->later;
        t->later = 0;
    }
    /* A new program that nobody confirmed: perhaps it cannot hear. A restart,
     * and the bootloader takes the program before it. */
    if (t->fw.trial && !t->trial_over && since(now, t->started) >= FW_TRIAL_MS) {
        t->trial_over = true;
        t->actions |= TILE_ACT_REBOOT;
    }

    if (t->node.changed || reached(now, t->next_info)) {
        t->node.changed = false;
        t->next_info = now + INFO_PERIOD_MS;
        send_info(t);
    }
    if (reached(now, t->next_state)) {
        t->next_state = now + STATE_PERIOD_MS;
        send_state(t);
    }
    if (reached(now, t->next_again)) {
        /* a POS can be lost on its way, and the key may not move again for a
         * long time: what STATE is for the notes */
        t->next_again = now + POS_AGAIN_MS;
        if (t->keys.param[PARAM_POS_MODE] != 0)
            t->pos_again = KEYS_N;
    }
    if (t->keys.param[PARAM_POS_MODE] != 0 && reached(now, t->next_pos)) {
        t->next_pos = now + (uint32_t)t->keys.param[PARAM_POS_INTERVAL];
        send_pos(t);
    }
    if (t->raw && reached(now, t->next_raw)) {
        t->next_raw = now + (uint32_t)t->keys.param[PARAM_RAW_INTERVAL];
        send_raw(t);
    }
}

unsigned tile_actions(tile_t *t)
{
    unsigned a = t->actions;

    t->actions = 0;
    return a;
}
