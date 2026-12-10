/* store.c and tile.c: one tile, its hub played by hand on the east port. */
#include "flashsim.h"
#include "lut.h"
#include "romsim.h"
#include "t.h"
#include "tile.h"

#define HZ    2000u
#define HUB   0x48554231u
#define FULL  65535

static const uint8_t UID[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};

/* ---- the rig: a tile, the time, where its keys are, what it sent ---- */

typedef struct {
    uint8_t type, len;
    uint8_t pl[FRAME_MAX_PAYLOAD];
} sent_t;

typedef struct {
    tile_t t;
    uint32_t now;               /* ms */
    uint32_t scan;
    uint16_t seq;
    bool hub_there;
    bool hold;                  /* the hub's BEACON says HOLD */
    int x[KEYS_N];
    int add[KEYS_N];            /* ADC counts on top of what a key at x reads */
    sent_t out[256];            /* what came out of the east port, HELLOs left out */
    int nout;
    unsigned hellos[TILE_PORTS];    /* the HELLOs each port sent */

    /* a chip in its ROM behind one port, on a cable that joins pin A to
     * pin A: it hears a port that is turned round. NULL: none */
    romsim_t *rom;
    uint8_t rom_port;
    unsigned raw;               /* bytes sent that were no frames: a ROM's */
} rig_t;

/* What the sensor of a key at travel `x` reads: 2000 at rest, 600 more on
 * the floor (one count less, as the table's last step is never quite taken). */
static uint16_t adc_at(int x)
{
    return (uint16_t)(2000 + 600 * (int)lut_apply(lut_field, (uint16_t)x) / FULL);
}

static void collect(rig_t *r)
{
    uint8_t wire[FRAME_MAX_WIRE];
    size_t w;

    for (uint8_t p = 0; p < TILE_PORTS; p++) {
        tile_line_t line;

        tile_line(&r->t, p, &line);
        while ((w = tile_tx(&r->t, p, wire)) != 0) {
            frame_rx_t rx;
            sent_t s;
            frame_result_t res = FRAME_NONE;

            if (line.parity != 'n') {       /* no cable now: the line to a chip's ROM */
                CHECK(w <= FRAME_MAX_WIRE);
                CHECK_EQ(line.baud, CLONE_BAUD);
                CHECK_EQ(line.parity, 'e');
                r->raw += (unsigned)w;
                if (r->rom && p == r->rom_port && line.swapped)
                    romsim_rx(r->rom, wire, w, line.baud, r->now);
                continue;
            }
            frame_rx_reset(&rx);
            for (size_t i = 0; i < w; i++)
                res = frame_rx_byte(&rx, wire[i], &s.type, s.pl, &s.len);
            CHECK_EQ(res, FRAME_OK);
            if (s.type == FT_HELLO)
                r->hellos[p]++;
            if (p == PORT_E && s.type != FT_HELLO && r->nout < 256)
                r->out[r->nout++] = s;
        }
    }
}

static void inject(rig_t *r, uint8_t type, const uint8_t *pl, uint8_t len)
{
    uint8_t wire[FRAME_MAX_WIRE];
    size_t w = frame_encode(type, pl, len, wire);

    tile_rx(&r->t, PORT_E, wire, w, r->now);
}

/* One millisecond: two scans, a tick, and the hub's HELLO and BEACON when
 * they are due. */
static void ms(rig_t *r)
{
    uint16_t adc[KEYS_N];
    uint8_t pl[BEACON_LEN];

    r->now++;
    if (r->hub_there && r->now % BEACON_PERIOD_MS == 0) {
        put32(pl, HUB);
        put16(pl + 4, ++r->seq);
        pl[6] = 0;
        pl[7] = r->hold ? BEACON_HOLD : 0;
        inject(r, FT_BEACON, pl, BEACON_LEN);
    }
    if (r->hub_there && r->now % HELLO_PERIOD_MS == 1) {
        link_hello_payload(pl, KIND_HUB, HUB, 0);
        inject(r, FT_HELLO, pl, HELLO_LEN);
    }
    for (int s = 0; s < 2; s++) {
        for (int i = 0; i < KEYS_N; i++)
            adc[i] = (uint16_t)(adc_at(r->x[i]) + r->add[i]);
        tile_scan(&r->t, ++r->scan, adc, r->now);
    }
    tile_tick(&r->t, r->now);
    collect(r);
    if (r->rom) {
        uint8_t buf[32];
        tile_line_t line;
        size_t n = romsim_tx(r->rom, buf, sizeof buf, r->now);

        tile_line(&r->t, r->rom_port, &line);
        if (n && line.parity == 'e' && line.swapped)
            tile_rx(&r->t, r->rom_port, buf, n, r->now);
    }
}

static void run(rig_t *r, uint32_t n)
{
    while (n--)
        ms(r);
}

/* Move a key in a straight line over `n` milliseconds. */
static void move(rig_t *r, int key, int to, uint32_t n)
{
    int from = r->x[key];

    for (uint32_t i = 1; i <= n; i++) {
        r->x[key] = from + (int)((int64_t)(to - from) * i / n);
        ms(r);
    }
}

static void rig_init(rig_t *r, const uint8_t *record, size_t len)
{
    memset(r, 0, sizeof *r);
    r->now = 1000;
    tile_init(&r->t, UID, record, len, HZ, r->now);
    r->hub_there = true;
    run(r, 200);                /* warmed up, parent found */
    r->nout = 0;
}

/* The frames of one type among those sent. */
static int count(const rig_t *r, uint8_t type)
{
    int n = 0;

    for (int i = 0; i < r->nout; i++)
        n += r->out[i].type == type;
    return n;
}

static const sent_t *last(const rig_t *r, uint8_t type)
{
    for (int i = r->nout - 1; i >= 0; i--) {
        if (r->out[i].type == type)
            return &r->out[i];
    }
    return NULL;
}

static void cmd_to(rig_t *r, uint32_t target, uint8_t counter, uint8_t op,
                   const uint8_t *arg, uint8_t n)
{
    uint8_t pl[FRAME_MAX_PAYLOAD];

    put32(pl, target);
    pl[4] = counter;
    pl[5] = op;
    if (n)
        memcpy(pl + CMD_HEAD_LEN, arg, n);
    inject(r, FT_CMD, pl, (uint8_t)(CMD_HEAD_LEN + n));
    collect(r);
}

static void cmd(rig_t *r, uint8_t counter, uint8_t op, const uint8_t *arg, uint8_t n)
{
    cmd_to(r, r->t.node.id, counter, op, arg, n);
}

/* Send a command and check the one reply: its counter, status and data length. */
static const sent_t *cmd_reply(rig_t *r, uint8_t counter, uint8_t op, const uint8_t *arg,
                               uint8_t n, uint8_t status, uint8_t data_len)
{
    static sent_t none;
    const sent_t *s;

    r->nout = 0;
    cmd(r, counter, op, arg, n);
    CHECK_EQ(count(r, FT_REPLY), 1);
    s = last(r, FT_REPLY);
    if (s == NULL)
        return &none;
    CHECK_EQ(get32(s->pl), r->t.node.id);
    CHECK_EQ(s->pl[4], counter);
    CHECK_EQ(s->pl[5], status);
    CHECK_EQ(s->len, UP_HEAD_LEN + 2 + data_len);
    return s;
}

/* ---- tests ---- */

static void records(void)
{
    tile_record_t a, b;
    hub_settings_t h = {48, -310, 1181, 3, 1, 100, 12000, -20, 15, 53, 1902, -37, 15, 96, 200, 2750}, g;
    uint8_t img[STORE_TILE_LEN], himg[STORE_HUB_LEN];

    CHECK_EQ(STORE_TILE_LEN, 208);
    memset(&a, 0, sizeof a);
    keys_default_params(a.param);
    a.param[PARAM_SWING] = -777;
    for (int i = 0; i < KEYS_N; i++)
        a.cal[i] = (key_cal_t){(uint16_t)(1000 + i), (uint16_t)(3000 - i)};
    store_tile_pack(&a, img);
    memset(&b, 0xEE, sizeof b);
    CHECK(store_tile_unpack(img, sizeof img, &b));
    CHECK(memcmp(a.param, b.param, sizeof a.param) == 0);
    CHECK(memcmp(a.cal, b.cal, sizeof a.cal) == 0);
    CHECK(store_tile_unpack(img, sizeof img + 100, &b));    /* a sector is longer than a record */

    /* anything wrong with it and it is no record */
    CHECK(!store_tile_unpack(img, sizeof img - 1, &b));
    CHECK(!store_tile_unpack(NULL, 0, &b));
    for (size_t bit = 0; bit < 8 * sizeof img; bit++) {
        img[bit / 8] ^= (uint8_t)(1u << (bit % 8));
        CHECK(!store_tile_unpack(img, sizeof img, &b));
        img[bit / 8] ^= (uint8_t)(1u << (bit % 8));
    }
    uint8_t blank[STORE_TILE_LEN];
    memset(blank, 0xFF, sizeof blank);                      /* erased flash */
    CHECK(!store_tile_unpack(blank, sizeof blank, &b));

    store_hub_pack(&h, himg);
    CHECK(store_hub_unpack(himg, sizeof himg, &g));
    CHECK_EQ(g.base, 48);
    CHECK_EQ(g.step_a, -310);
    CHECK_EQ(g.step_b, 1181);
    CHECK_EQ(g.channel, 3);
    CHECK_EQ(g.aftertouch, 1);
    CHECK_EQ(g.vel1, 100);
    CHECK_EQ(g.vel127, 12000);
    CHECK_EQ(g.bend, -20);
    CHECK_EQ(g.pd_volts, 15);
    CHECK_EQ(g.divisions, 53);
    CHECK_EQ(g.period, 1902);
    CHECK_EQ(g.tune, -37);
    CHECK_EQ(g.mpe, 15);
    CHECK_EQ(g.pitch_range, 96);
    CHECK_EQ(g.at_from, 200);
    CHECK_EQ(g.plain_ma, 2750);
    CHECK_EQ(STORE_HUB_LEN, 36);
    /* A record of an earlier version is no record: not the one before
     * either, as long as this one and whole. Its `plain` may be a default of
     * 500 that nobody set. */
    CHECK_EQ(STORE_HUB_VERSION, 4);
    for (uint16_t v = 0; v <= 5; v++) {
        put16(himg + 4, v);
        put32(himg + STORE_HUB_LEN - 4, crc32_ieee(himg, STORE_HUB_LEN - 4));
        memset(&g, 0xEE, sizeof g);
        CHECK(store_hub_unpack(himg, sizeof himg, &g) == (v == STORE_HUB_VERSION));
    }
    store_hub_pack(&h, himg);
    /* one kind of record is not the other */
    CHECK(!store_hub_unpack(img, sizeof img, &g));
    CHECK(!store_tile_unpack(himg, sizeof himg, &b));
    himg[9] ^= 1;
    CHECK(!store_hub_unpack(himg, sizeof himg, &g));
}

static void info(void)
{
    rig_t r;
    const sent_t *s;

    memset(&r, 0, sizeof r);
    r.now = 5000;
    tile_init(&r.t, UID, NULL, 0, HZ, r.now);
    CHECK_EQ(r.t.node.id, id_from_uid(UID));

    /* alone: nothing to send to anybody */
    run(&r, 1500);
    CHECK_EQ(r.nout, 0);

    /* the hub appears: INFO at once, saying who is where */
    r.hub_there = true;
    run(&r, 60);
    CHECK(count(&r, FT_INFO) >= 1);
    s = last(&r, FT_INFO);
    CHECK(s != NULL);
    if (s) {
        CHECK_EQ(s->len, INFO_LEN);
        CHECK_EQ(get32(s->pl), r.t.node.id);
        CHECK_EQ(get16(s->pl + 4), FW_VERSION);
        CHECK_EQ(s->pl[6], 0);                              /* flags */
        CHECK_EQ(s->pl[7], 8);
        CHECK_EQ(s->pl[8], 5);
        CHECK_EQ(s->pl[9], PORT_E);
        CHECK_EQ(s->pl[10], 0);                             /* the hub itself is the parent */
        CHECK_EQ(get32(s->pl + 11 + 5 * PORT_W), 0);
        CHECK_EQ(get32(s->pl + 11 + 5 * PORT_E), HUB);
        CHECK_EQ(s->pl[11 + 5 * PORT_E + 4], 0);
        CHECK_EQ(get16(s->pl + 31), 1);                     /* seconds since start */
        CHECK_EQ(get16(s->pl + 33), 0);
        CHECK_EQ(get16(s->pl + 35), 0);
        CHECK_EQ(s->pl[37], 0);                             /* every port at 1 Mbaud */
        CHECK_EQ(s->pl[38], SLOW_NBR << (2 * PORT_E));      /* this hub offers no more */
    }

    /* then once a second */
    r.nout = 0;
    run(&r, 5000);
    CHECK_EQ(count(&r, FT_INFO), 5);
    CHECK_EQ(count(&r, FT_STATE), 50);
    s = last(&r, FT_INFO);
    if (s)
        CHECK_NEAR(get16(s->pl + 31), 6, 1);

    /* the hub goes: silence again after the parent times out */
    r.hub_there = false;
    run(&r, PARENT_TIMEOUT_MS + 5);
    r.nout = 0;
    run(&r, 2000);
    CHECK_EQ(r.nout, 0);
}

static void notes_and_state(void)
{
    rig_t r;
    const sent_t *s;

    rig_init(&r, NULL, 0);
    move(&r, 17, FULL, 50);
    CHECK_EQ(count(&r, FT_NOTE), 1);
    s = last(&r, FT_NOTE);
    if (s) {
        CHECK_EQ(s->len, NOTE_LEN);
        CHECK_EQ(get32(s->pl), r.t.node.id);
        CHECK_EQ(s->pl[4], 1);                              /* the first event */
        CHECK_EQ(s->pl[5], 0x80 | 17);
        CHECK_NEAR(get16(s->pl + 6), 2000, 80);
    }
    move(&r, 3, FULL, 100);
    run(&r, 150);
    s = last(&r, FT_STATE);
    CHECK(s != NULL);
    if (s) {
        CHECK_EQ(s->len, STATE_LEN);
        CHECK_EQ(s->pl[4], 2);                              /* two events so far */
        CHECK_EQ(s->pl[5], 1u << 3);
        CHECK_EQ(s->pl[6], 0);
        CHECK_EQ(s->pl[7], 1u << 1);                        /* key 17 */
        CHECK_EQ(s->pl[8], 0);
        CHECK_EQ(s->pl[9], 0);
    }
    r.nout = 0;
    move(&r, 17, 0, 25);
    CHECK_EQ(count(&r, FT_NOTE), 1);
    s = last(&r, FT_NOTE);
    if (s) {
        CHECK_EQ(s->pl[4], 3);
        CHECK_EQ(s->pl[5], 17);
        CHECK_NEAR(get16(s->pl + 6), 4000, 250);
    }

    /* with no hub the events are still counted, so the hub can tell */
    r.hub_there = false;
    run(&r, PARENT_TIMEOUT_MS + 5);
    r.nout = 0;
    move(&r, 3, 0, 50);
    CHECK_EQ(r.nout, 0);
    CHECK_EQ(r.t.events, 4);
}

static void commands(void)
{
    rig_t r;
    const sent_t *s;
    uint8_t arg[8];

    rig_init(&r, NULL, 0);

    cmd_reply(&r, 1, OP_PING, NULL, 0, ST_OK, 0);

    /* GET every parameter */
    static const int32_t want[] = {0, 150, 600, 500, 100, 0, 5, 20, 600, 6};
    CHECK_EQ(sizeof want / sizeof want[0], TILE_PARAMS + 1);
    for (uint8_t p = 1; p <= TILE_PARAMS; p++) {
        arg[0] = p;
        s = cmd_reply(&r, (uint8_t)(10 + p), OP_GET, arg, 1, ST_OK, 4);
        CHECK_EQ((int32_t)get32(s->pl + 6), want[p]);
    }
    arg[0] = 0;
    cmd_reply(&r, 30, OP_GET, arg, 1, ST_UNKNOWN, 0);
    arg[0] = TILE_PARAMS + 1;
    cmd_reply(&r, 31, OP_GET, arg, 1, ST_UNKNOWN, 0);
    cmd_reply(&r, 32, OP_GET, arg, 0, ST_BAD_ARG, 0);

    /* SET: good, out of range, negative, short, unknown */
    arg[0] = PARAM_HI;
    put32(arg + 1, 700);
    cmd_reply(&r, 40, OP_SET, arg, 5, ST_OK, 0);
    CHECK_EQ(r.t.keys.param[PARAM_HI], 700);
    put32(arg + 1, 100);
    cmd_reply(&r, 41, OP_SET, arg, 5, ST_BAD_ARG, 0);
    CHECK_EQ(r.t.keys.param[PARAM_HI], 700);
    arg[0] = PARAM_SWING;
    put32(arg + 1, (uint32_t)-500);
    cmd_reply(&r, 42, OP_SET, arg, 5, ST_OK, 0);
    CHECK_EQ(r.t.keys.param[PARAM_SWING], -500);
    cmd_reply(&r, 43, OP_SET, arg, 4, ST_BAD_ARG, 0);
    arg[0] = 99;
    cmd_reply(&r, 44, OP_SET, arg, 5, ST_UNKNOWN, 0);

    cmd_reply(&r, 50, 0x77, NULL, 0, ST_UNKNOWN, 0);
    arg[0] = 3;
    cmd_reply(&r, 51, OP_CAL, arg, 1, ST_BAD_ARG, 0);
    cmd_reply(&r, 52, OP_CAL, arg, 0, ST_BAD_ARG, 0);
    arg[0] = 2;
    cmd_reply(&r, 53, OP_RAW, arg, 1, ST_BAD_ARG, 0);
    cmd_reply(&r, 54, OP_QUIET, arg, 1, ST_BAD_ARG, 0);

    /* a command for another tile is not run and not answered */
    r.nout = 0;
    cmd_to(&r, 0x12345678u, 60, OP_PING, NULL, 0);
    CHECK_EQ(count(&r, FT_REPLY), 0);
}

/* The reply was lost and the hub asks again: the same answer, nothing done twice. */
static void repeats(void)
{
    rig_t r;
    uint8_t arg[2];

    rig_init(&r, NULL, 0);
    arg[0] = CAL_START;
    cmd_reply(&r, 7, OP_CAL, arg, 1, ST_OK, 0);
    CHECK(r.t.keys.calibrating);
    keys_cal(&r.t.keys, CAL_STOP);                          /* behind its back */
    cmd_reply(&r, 7, OP_CAL, arg, 1, ST_OK, 0);
    CHECK(!r.t.keys.calibrating);                           /* not started again */
    cmd_reply(&r, 8, OP_CAL, arg, 1, ST_OK, 0);             /* a new counter is a new command */
    CHECK(r.t.keys.calibrating);

    /* CAL stop says how many keys were measured */
    move(&r, 0, FULL, 50);
    move(&r, 0, 0, 50);
    move(&r, 1, FULL, 50);
    move(&r, 1, 0, 50);
    arg[0] = CAL_STOP;
    const sent_t *s = cmd_reply(&r, 9, OP_CAL, arg, 1, ST_OK, 1);
    CHECK_EQ(s->pl[6], 2);

    /* for everybody: no reply, run once however often it comes */
    r.nout = 0;
    arg[0] = 1;
    for (int i = 0; i < BCAST_REPEATS; i++) {
        cmd_to(&r, ID_ALL, 20, OP_RAW, arg, 1);
        CHECK(r.t.raw || i > 0);
        r.t.raw = false;
    }
    CHECK(!r.t.raw);
    CHECK_EQ(count(&r, FT_REPLY), 0);
    /* its counter is its own: the same number aimed at the tile is new */
    cmd_reply(&r, 20, OP_RAW, arg, 1, ST_OK, 0);
    CHECK(r.t.raw);
    r.t.raw = false;
    cmd_to(&r, ID_ALL, 21, OP_RAW, arg, 1);
    CHECK(r.t.raw);
}

/* A hub gone long enough to be forgotten: its counters are forgotten with it. */
static void counters_forgotten(void)
{
    rig_t r;
    uint8_t arg[1] = {1};

    rig_init(&r, NULL, 0);
    cmd_reply(&r, 5, OP_RAW, arg, 1, ST_OK, 0);
    r.t.raw = false;

    r.hub_there = false;
    run(&r, PARENT_TIMEOUT_MS + 100);
    r.hub_there = true;
    run(&r, 100);
    cmd_reply(&r, 5, OP_RAW, arg, 1, ST_OK, 0);             /* remembered: a repeat */
    CHECK(!r.t.raw);

    r.hub_there = false;
    run(&r, PARENT_TIMEOUT_MS + SEQ_FORGET_MS + 10);
    r.hub_there = true;
    r.seq = 0;                                              /* a hub that started again */
    run(&r, 100);
    CHECK_EQ(r.t.node.parent, PORT_E);
    cmd_reply(&r, 5, OP_RAW, arg, 1, ST_OK, 0);
    CHECK(r.t.raw);
}

static void save(void)
{
    rig_t r, again;
    uint8_t img[STORE_TILE_LEN], arg[5];

    rig_init(&r, NULL, 0);
    arg[0] = PARAM_LO;
    put32(arg + 1, 222);
    cmd(&r, 1, OP_SET, arg, 5);
    arg[0] = CAL_START;
    cmd(&r, 2, OP_CAL, arg, 1);
    for (int i = 0; i < KEYS_N; i++) {
        move(&r, i, FULL, 10);
        run(&r, 5);                                         /* a finger rests on the floor a moment */
        move(&r, i, 0, 10);
    }
    arg[0] = CAL_STOP;
    cmd(&r, 3, OP_CAL, arg, 1);
    CHECK_EQ(keys_measured(&r.t.keys), KEYS_N);
    CHECK_EQ(tile_actions(&r.t), 0);

    /* SAVE: the port is asked to write; the reply waits for it */
    r.nout = 0;
    cmd(&r, 4, OP_SAVE, NULL, 0);
    CHECK_EQ(count(&r, FT_REPLY), 0);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_SAVE);
    CHECK_EQ(tile_actions(&r.t), 0);                        /* asked once */
    cmd(&r, 4, OP_SAVE, NULL, 0);                           /* the hub asks again meanwhile */
    CHECK_EQ(count(&r, FT_REPLY), 0);
    CHECK_EQ(tile_actions(&r.t), 0);
    cmd_reply(&r, 5, OP_SAVE, NULL, 0, ST_BUSY, 0);         /* another one: not now */
    tile_save_image(&r.t, img);
    r.nout = 0;
    tile_save_done(&r.t, true);
    collect(&r);
    CHECK_EQ(count(&r, FT_REPLY), 1);
    CHECK_EQ(last(&r, FT_REPLY)->pl[4], 4);
    CHECK_EQ(last(&r, FT_REPLY)->pl[5], ST_OK);
    tile_save_done(&r.t, true);                             /* twice does nothing */
    collect(&r);
    CHECK_EQ(count(&r, FT_REPLY), 1);

    /* a write that failed says so; and a repeat afterwards hears it again */
    r.nout = 0;
    cmd(&r, 6, OP_SAVE, NULL, 0);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_SAVE);
    tile_save_done(&r.t, false);
    collect(&r);
    CHECK_EQ(last(&r, FT_REPLY)->pl[5], ST_FAILED);
    cmd_reply(&r, 6, OP_SAVE, NULL, 0, ST_FAILED, 0);
    CHECK_EQ(tile_actions(&r.t), 0);

    /* for everybody: written, not answered */
    r.nout = 0;
    cmd_to(&r, ID_ALL, 9, OP_SAVE, NULL, 0);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_SAVE);
    tile_save_done(&r.t, true);
    collect(&r);
    CHECK_EQ(count(&r, FT_REPLY), 0);

    /* the record, given to a tile that starts, brings it all back */
    memset(&again, 0, sizeof again);
    again.now = 77;
    tile_init(&again.t, UID, img, sizeof img, HZ, again.now);
    CHECK_EQ(again.t.keys.param[PARAM_LO], 222);
    CHECK_EQ(keys_measured(&again.t.keys), KEYS_N);
    for (int i = 0; i < KEYS_N; i++) {
        CHECK_NEAR(again.t.keys.key[i].swing, (adc_at(FULL) - adc_at(0)) * 16, 16);
        CHECK(again.t.keys.key[i].measured);
    }
    again.hub_there = true;
    run(&again, 200);
    CHECK(last(&again, FT_INFO) != NULL);
    if (last(&again, FT_INFO))
        CHECK_EQ(last(&again, FT_INFO)->pl[6], INFO_CALIBRATED);

    /* a record that is damaged: defaults */
    img[20] ^= 4;
    tile_init(&again.t, UID, img, sizeof img, HZ, 0);
    CHECK_EQ(again.t.keys.param[PARAM_LO], 150);
    CHECK_EQ(keys_measured(&again.t.keys), 0);
}

static void reboot_and_bootloader(void)
{
    rig_t r;

    rig_init(&r, NULL, 0);
    cmd_reply(&r, 1, OP_REBOOT, NULL, 0, ST_OK, 0);
    for (uint32_t i = 0; i + 1 < ACTION_DELAY_MS; i++) {
        ms(&r);
        CHECK_EQ(tile_actions(&r.t), 0);
    }
    /* the hub did not hear and asks again: answered again, still one restart */
    cmd_reply(&r, 1, OP_REBOOT, NULL, 0, ST_OK, 0);
    ms(&r);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_REBOOT);
    run(&r, 500);
    CHECK_EQ(tile_actions(&r.t), 0);

    cmd_reply(&r, 2, OP_BOOTLOADER, NULL, 0, ST_OK, 0);
    run(&r, ACTION_DELAY_MS - 1);
    CHECK_EQ(tile_actions(&r.t), 0);
    ms(&r);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_BOOTLOADER);
}

static void quiet(void)
{
    rig_t r;
    uint8_t arg[2];

    rig_init(&r, NULL, 0);
    put16(arg, 400);
    cmd_reply(&r, 1, OP_QUIET, arg, 2, ST_OK, 0);           /* the reply still gets out */
    run(&r, QUIET_LEAD_MS);
    r.nout = 0;
    uint8_t wire[FRAME_MAX_WIRE];
    for (int i = 0; i < 400 - 1; i++) {
        ms(&r);
        for (uint8_t p = 0; p < TILE_PORTS; p++)
            CHECK_EQ(tile_tx(&r.t, p, wire), 0);
    }
    CHECK_EQ(r.nout, 0);
    run(&r, 200);
    CHECK(count(&r, FT_STATE) >= 1);                        /* back */
    CHECK(count(&r, FT_INFO) >= 1);

    /* a bootloader restart ordered before the quiet still happens in it */
    cmd(&r, 2, OP_BOOTLOADER, NULL, 0);
    put16(arg, 5000);
    cmd_to(&r, ID_ALL, 3, OP_QUIET, arg, 2);
    unsigned acts = 0;
    for (uint32_t i = 0; i < ACTION_DELAY_MS + 5; i++) {
        ms(&r);
        acts |= tile_actions(&r.t);
    }
    CHECK_EQ(acts, TILE_ACT_BOOTLOADER);
}

static void positions(void)
{
    rig_t r;
    const sent_t *s;
    uint8_t arg[5];

    rig_init(&r, NULL, 0);
    move(&r, 4, FULL, 50);
    run(&r, POS_AGAIN_MS + 100);
    CHECK_EQ(count(&r, FT_POS), 0);                         /* mode 0: never */

    /* mode 1: how far past `hi` the keys that are on are */
    arg[0] = PARAM_POS_MODE;
    put32(arg + 1, 1);
    cmd(&r, 1, OP_SET, arg, 5);
    r.nout = 0;
    ms(&r);
    ms(&r);
    CHECK_EQ(count(&r, FT_POS), 1);                         /* told at once: the one key that is down */
    s = last(&r, FT_POS);
    if (s) {
        CHECK_EQ(s->len, UP_HEAD_LEN + 2);
        CHECK_EQ(s->pl[4], 4);
        CHECK_EQ(s->pl[5], 255);
    }

    /* While nothing moves: every key once a second, changed or not, so that
     * a POS lost on its way is put right. 40 keys are a frame of 28 and one
     * of 12. */
    r.nout = 0;
    for (int i = 0; i < POS_AGAIN_MS && count(&r, FT_POS) == 0; i++)
        ms(&r);
    CHECK_EQ(count(&r, FT_POS), 1);
    run(&r, 10);
    CHECK_EQ(count(&r, FT_POS), 2);
    CHECK_EQ(r.t.pos_again, 0);
    r.nout = 0;
    run(&r, 3 * POS_AGAIN_MS);
    CHECK_EQ(count(&r, FT_POS), 3 * 2);
    int told[KEYS_N] = {0};
    for (int i = 0; i < r.nout; i++) {
        if (r.out[i].type != FT_POS)
            continue;
        for (int j = UP_HEAD_LEN; j + 1 < r.out[i].len; j += 2) {
            CHECK(r.out[i].pl[j] < KEYS_N);
            told[r.out[i].pl[j] % KEYS_N]++;
            CHECK_EQ(r.out[i].pl[j + 1], r.out[i].pl[j] == 4 ? 255 : 0);
        }
    }
    for (int i = 0; i < KEYS_N; i++)
        CHECK_EQ(told[i], 3);

    r.nout = 0;
    move(&r, 4, FULL * 8 / 10, 100);
    CHECK(count(&r, FT_POS) > 5);
    CHECK(count(&r, FT_POS) <= 100 / 5 + 1);                /* every 5 ms at most */
    run(&r, 10);                                            /* where it stopped is told too */
    s = last(&r, FT_POS);
    if (s)
        CHECK_NEAR(s->pl[5], 127, 4);
    r.nout = 0;
    move(&r, 4, 0, 50);
    run(&r, 20);
    s = last(&r, FT_POS);
    if (s)
        CHECK_EQ(s->pl[5], 0);

    /* mode 2, every key moving: more than fit one frame; all are told in turn */
    put32(arg + 1, 2);
    cmd(&r, 2, OP_SET, arg, 5);
    r.nout = 0;
    for (int step = 1; step <= 40; step++) {
        for (int i = 0; i < KEYS_N; i++)
            r.x[i] = FULL / 80 * step;
        ms(&r);
    }
    run(&r, 30);
    CHECK(count(&r, FT_POS) >= 2);
    bool seen[KEYS_N] = {false};
    for (int i = 0; i < r.nout; i++) {
        if (r.out[i].type != FT_POS)
            continue;
        CHECK(r.out[i].len <= UP_HEAD_LEN + 2 * POS_MAX_PAIRS);
        for (int j = UP_HEAD_LEN; j + 1 < r.out[i].len; j += 2) {
            CHECK(r.out[i].pl[j] < KEYS_N);
            seen[r.out[i].pl[j]] = true;
        }
    }
    for (int i = 0; i < KEYS_N; i++) {
        CHECK(seen[i]);
        CHECK_NEAR(r.t.depth_sent[i], 127, 3);              /* and the hub's picture is current */
    }
}

/* What a key whose sensor is `counts` from rest has for a depth in mode 2. */
static int depth_at(int counts, int swing)
{
    return lut_apply(lut_travel, (uint16_t)(counts * FULL / swing)) >> 8;
}

/* How often the frames sent give a key another depth than the one before
 * (`*depth` to begin with; the last one afterwards), and how often any. */
static int told(const rig_t *r, int key, int *depth, int *pairs)
{
    int n = 0;

    *pairs = 0;
    for (int i = 0; i < r->nout; i++) {
        if (r->out[i].type != FT_POS)
            continue;
        for (int j = UP_HEAD_LEN; j + 1 < r->out[i].len; j += 2) {
            if (r->out[i].pl[j] != key)
                continue;
            ++*pairs;
            n += r->out[i].pl[j + 1] != *depth;
            *depth = r->out[i].pl[j + 1];
        }
    }
    return n;
}

/* Put a key's sensor `counts` from rest just after a POS went, and wait for
 * the next: by then the filter has arrived. How often was the key given
 * another depth? */
static int nudge(rig_t *r, int key, int counts, int *depth)
{
    int pairs;

    do
        ms(r);
    while (r->t.next_pos != r->now + (uint32_t)r->t.keys.param[PARAM_POS_INTERVAL]);
    r->nout = 0;
    r->add[key] = counts;
    run(r, (uint32_t)r->t.keys.param[PARAM_POS_INTERVAL]);
    return told(r, key, depth, &pairs);
}

/* A depth is told when the sensor has moved `pos step` ADC counts from where
 * the last one was told, and not before: the sensors' noise stays at home. */
static void position_steps(void)
{
    rig_t r;
    uint8_t arg[5];
    int d = 0, pairs, frames;

    /* every sensor wavering by less than the step, for longer than a second:
     * nothing but the rounds, and those say 0 */
    rig_init(&r, NULL, 0);
    arg[0] = PARAM_POS_MODE;
    put32(arg + 1, 2);
    cmd(&r, 1, OP_SET, arg, 5);
    run(&r, 10);
    r.nout = 0;
    for (int i = 0; i < POS_AGAIN_MS + 200; i++) {
        for (int k = 0; k < KEYS_N; k++)
            r.add[k] = (i + 3 * k) % 6;
        ms(&r);
    }
    frames = count(&r, FT_POS);
    CHECK(frames == 2 || frames == 4);
    for (int k = 0; k < KEYS_N; k++) {
        CHECK_EQ(told(&r, k, &d, &pairs), 0);
        CHECK_EQ(pairs, frames / 2);
    }

    /* One key, where "up" does not follow it. A count short of the step is
     * not told, a count past it is, and the next step is counted from there,
     * both ways. */
    rig_init(&r, NULL, 0);
    cmd(&r, 1, OP_SET, arg, 5);
    nudge(&r, 7, 100, &d);
    CHECK_NEAR(d, depth_at(100, 600), 1);
    CHECK_EQ(nudge(&r, 7, 105, &d), 0);
    CHECK_EQ(nudge(&r, 7, 107, &d), 1);
    CHECK_NEAR(d, depth_at(107, 600), 1);
    CHECK_EQ(r.t.depth_sent[7], d);
    CHECK_EQ(nudge(&r, 7, 102, &d), 0);
    CHECK_EQ(nudge(&r, 7, 112, &d), 0);
    CHECK(keys_depth(&r.t.keys, 7) != d);

    /* the round says again what was said, not where the key is by now */
    r.nout = 0;
    run(&r, POS_AGAIN_MS + 50);
    CHECK_EQ(told(&r, 7, &d, &pairs), 0);
    CHECK(pairs >= 1);
    CHECK_EQ(nudge(&r, 7, 114, &d), 1);                     /* and the step is still counted from 107 */
    CHECK_NEAR(d, depth_at(114, 600), 1);

    /* `pos step` 0: any change of the depth is told */
    arg[0] = PARAM_POS_STEP;
    put32(arg + 1, 0);
    cmd(&r, 2, OP_SET, arg, 5);
    CHECK_EQ(nudge(&r, 7, 116, &d), 1);
    CHECK_NEAR(d, depth_at(116, 600), 1);

    /* The two ends of the travel are told however near: a key that is on
     * the floor says 255 and one that is up says 0. Short of them, a step is
     * a step. */
    put32(arg + 1, 100);
    cmd(&r, 3, OP_SET, arg, 5);
    CHECK_EQ(nudge(&r, 7, 150, &d), 1);
    CHECK_EQ(nudge(&r, 7, 510, &d), 1);
    CHECK_NEAR(d, depth_at(510, 600), 1);
    CHECK_EQ(nudge(&r, 7, 599, &d), 1);
    CHECK_EQ(d, 255);
    CHECK_EQ(nudge(&r, 7, 590, &d), 0);
    CHECK_EQ(nudge(&r, 7, 80, &d), 1);
    CHECK_NEAR(d, depth_at(80, 600), 1);
    CHECK_EQ(nudge(&r, 7, 0, &d), 1);
    CHECK_EQ(d, 0);

    /* Another mode: the depth of a key that is held is another number, and
     * is told though the sensor has not moved. */
    d = 0;
    CHECK_EQ(nudge(&r, 9, 330, &d), 1);
    CHECK_NEAR(d, depth_at(330, 600), 1);
    CHECK(keys_on(&r.t.keys, 9));
    arg[0] = PARAM_POS_MODE;
    put32(arg + 1, 1);
    cmd(&r, 4, OP_SET, arg, 5);
    run(&r, 6);
    CHECK_NEAR(r.t.depth_sent[9], 137, 2);                  /* 0.815 of the way down, from 0.6 */
    CHECK_EQ(r.t.depth_sent[9], keys_depth(&r.t.keys, 9));
    put32(arg + 1, 2);
    cmd(&r, 5, OP_SET, arg, 5);
    run(&r, 6);
    CHECK_EQ(r.t.depth_sent[9], d);

    /* The same when a calibration is forgotten: the key that was measured
     * to go 300 counts is taken to go 600 again. */
    d = 0;
    arg[0] = CAL_START;
    cmd(&r, 6, OP_CAL, arg, 1);
    nudge(&r, 11, 300, &d);
    nudge(&r, 11, 0, &d);
    arg[0] = CAL_STOP;
    cmd(&r, 7, OP_CAL, arg, 1);
    CHECK(r.t.keys.key[11].measured);
    CHECK_EQ(nudge(&r, 11, 150, &d), 1);
    CHECK_NEAR(d, depth_at(150, 300), 1);
    arg[0] = CAL_FORGET;
    cmd(&r, 8, OP_CAL, arg, 1);
    run(&r, 6);
    CHECK_NEAR(r.t.depth_sent[11], depth_at(150, 600), 1);
}

static void raw(void)
{
    rig_t r;
    uint8_t arg[5];
    int frames = 0;

    rig_init(&r, NULL, 0);
    r.x[25] = FULL;
    arg[0] = 1;
    cmd(&r, 1, OP_RAW, arg, 1);
    r.nout = 0;
    run(&r, 200);
    CHECK_NEAR(count(&r, FT_RAW), 2 * 200 / 20, 2);         /* two frames every 20 ms */
    for (int i = 0; i < r.nout; i++) {
        const sent_t *s = &r.out[i];
        if (s->type != FT_RAW)
            continue;
        CHECK_EQ(s->len, UP_HEAD_LEN + 3 + 40);
        CHECK_EQ(s->pl[5], frames % 2 ? 20 : 0);            /* first key */
        CHECK_EQ(s->pl[6], 20);
        if (frames % 2) {
            CHECK_EQ(s->pl[4], r.out[i - 1].pl[4]);         /* both halves of one scan */
            CHECK_EQ(get16(s->pl + 7 + 2 * 5), adc_at(FULL));   /* key 25, on the floor */
            CHECK_EQ(get16(s->pl + 7), adc_at(0));
        }
        frames++;
    }
    CHECK(last(&r, FT_INFO) != NULL);
    if (last(&r, FT_INFO))
        CHECK_EQ(last(&r, FT_INFO)->pl[6] & INFO_RAW, INFO_RAW);

    arg[0] = 0;
    cmd(&r, 2, OP_RAW, arg, 1);
    r.nout = 0;
    run(&r, 100);
    CHECK_EQ(count(&r, FT_RAW), 0);
}

/* ---- firmware update: the commands, on top of what test_fw.c tries ---- */

static flashsim_t chip;                 /* 256 KB: not for the stack */
static uint8_t image[16384];
#define IMAGE_LEN  6000u

/* A chip with a tile's program in slot A, and one for slot B in image[]. */
static fw_flash_t chip_init(void)
{
    flashsim_init(&chip, 7);
    flashsim_image(image, IMAGE_LEN, KIND_TILE, FW_SLOT_A, FW_VERSION, SIM_ACT_RUN, 1);
    flashsim_put(&chip, FW_SLOT_A, image, IMAGE_LEN);
    flashsim_image(image, IMAGE_LEN, KIND_TILE, FW_SLOT_B, FW_VERSION + 1, SIM_ACT_RUN, 2);
    return flashsim_flash(&chip);
}

static uint8_t info_flags(rig_t *r)
{
    const sent_t *s;

    r->nout = 0;
    run(r, INFO_PERIOD_MS + 1);
    s = last(r, FT_INFO);
    CHECK(s != NULL);
    return s ? s->pl[6] : 0xFF;
}

static void firmware(void)
{
    static rig_t r;
    fw_flash_t flash = chip_init();
    const sent_t *s;
    uint8_t arg[CMD_MAX_ARGS], counter = 0;
    uint32_t at;

    /* a tile that was not given its flash knows none of this */
    rig_init(&r, NULL, 0);
    cmd_reply(&r, ++counter, OP_FW_INFO, NULL, 0, ST_UNKNOWN, 0);
    put32(arg, IMAGE_LEN);
    cmd_reply(&r, ++counter, OP_FW_BEGIN, arg, 4, ST_UNKNOWN, 0);
    cmd_reply(&r, ++counter, OP_FW_CONFIRM, NULL, 0, ST_UNKNOWN, 0);
    CHECK_EQ(info_flags(&r), 0);

    rig_init(&r, NULL, 0);
    tile_set_flash(&r.t, &flash, FW_SLOT_A);
    s = cmd_reply(&r, ++counter, OP_FW_INFO, NULL, 0, ST_OK, FW_INFO_LEN);
    CHECK_EQ(s->pl[6], FW_SLOT_A);
    CHECK_EQ(s->pl[7], FW_NONE);
    CHECK_EQ(s->pl[9], 0);
    CHECK_EQ(get16(s->pl + 10), FW_VERSION);
    CHECK_EQ(get32(s->pl + 12), get32(chip.mem + FW_BOOT_LEN + IMAGE_LEN - 4));
    CHECK_EQ(info_flags(&r), 0);

    /* arguments that are too short */
    cmd_reply(&r, ++counter, OP_FW_BEGIN, arg, 3, ST_BAD_ARG, 0);
    cmd_reply(&r, ++counter, OP_FW_WRITE, arg, 3, ST_BAD_ARG, 0);
    s = cmd_reply(&r, ++counter, OP_FW_WRITE, arg, 4, ST_FAILED, 4);    /* no begin yet */
    CHECK_EQ(chip.erases + chip.programs, 0);

    /* sent to everybody, they do nothing: nobody would hear how it went */
    cmd_to(&r, ID_ALL, 200, OP_FW_BEGIN, arg, 4);
    cmd_to(&r, ID_ALL, 201, OP_FW_CONFIRM, NULL, 0);
    CHECK_EQ(chip.erases + chip.programs, 0);
    CHECK(!r.t.fw.open);

    cmd_reply(&r, ++counter, OP_FW_BEGIN, arg, 4, ST_OK, 0);
    CHECK(r.t.fw.open);
    for (at = 0; at < IMAGE_LEN;) {
        uint8_t n = (uint8_t)(IMAGE_LEN - at < FW_CHUNK ? IMAGE_LEN - at : FW_CHUNK);
        unsigned programs = chip.programs;

        put32(arg, at);
        memcpy(arg + 4, image + at, n);
        s = cmd_reply(&r, ++counter, OP_FW_WRITE, arg, (uint8_t)(4 + n), ST_OK, 4);
        CHECK_EQ(get32(s->pl + 6), at + n);
        CHECK_EQ(chip.programs, programs + 1);

        if (at == 480) {
            /* the reply was lost and the hub says it again: answered again, written once */
            s = cmd_reply(&r, counter, OP_FW_WRITE, arg, (uint8_t)(4 + n), ST_OK, 4);
            CHECK_EQ(get32(s->pl + 6), at + n);
            CHECK_EQ(chip.programs, programs + 1);
            /* the same bytes as a new command: refused, with where the image stands */
            s = cmd_reply(&r, ++counter, OP_FW_WRITE, arg, (uint8_t)(4 + n), ST_BAD_ARG, 4);
            CHECK_EQ(get32(s->pl + 6), at + n);
            /* and a piece from further on likewise */
            put32(arg, at + 2 * FW_CHUNK);
            s = cmd_reply(&r, ++counter, OP_FW_WRITE, arg, (uint8_t)(4 + n), ST_BAD_ARG, 4);
            CHECK_EQ(get32(s->pl + 6), at + n);
            CHECK_EQ(chip.programs, programs + 1);

            s = cmd_reply(&r, ++counter, OP_FW_INFO, NULL, 0, ST_OK, FW_INFO_LEN);
            CHECK_EQ(s->pl[8], FW_PARTIAL);
            CHECK_EQ(s->pl[9], FW_F_OPEN);
            CHECK_EQ(get32(s->pl + 20), at + n);
            /* too early */
            s = cmd_reply(&r, ++counter, OP_FW_COMMIT, NULL, 0, ST_BAD_ARG, 4);
            CHECK_EQ(get32(s->pl + 6), at + n);
        }
        at += n;
    }
    CHECK_EQ(info_flags(&r), 0);
    cmd_reply(&r, ++counter, OP_FW_COMMIT, NULL, 0, ST_OK, 4);
    cmd_reply(&r, counter, OP_FW_COMMIT, NULL, 0, ST_OK, 4);            /* a repeat */
    cmd_reply(&r, ++counter, OP_FW_COMMIT, NULL, 0, ST_OK, 4);          /* asked twice */
    CHECK_EQ(fw_slot_state(chip.mem, FW_SLOT_B), FW_NEW);
    CHECK(memcmp(chip.mem + (FW_SLOT_B_ADDR - FW_FLASH_BASE), image, IMAGE_LEN) == 0);
    s = cmd_reply(&r, ++counter, OP_FW_INFO, NULL, 0, ST_OK, FW_INFO_LEN);
    CHECK_EQ(s->pl[8], FW_NEW);
    CHECK_EQ(s->pl[9], FW_F_OTHER_VALID | FW_F_STAGED);
    CHECK_EQ(get32(s->pl + 16), get32(image + IMAGE_LEN - 4));
    CHECK_EQ(info_flags(&r), INFO_STAGED);
    /* nothing to confirm here, and no harm in it */
    cmd_reply(&r, ++counter, OP_FW_CONFIRM, NULL, 0, ST_OK, 0);
    CHECK_EQ(fw_slot_state(chip.mem, FW_SLOT_A), FW_NONE);
    CHECK_EQ(chip.stray, 0);
    CHECK_EQ(chip.rewrites, 0);

    /* nothing restarts a tile that is not on trial */
    run(&r, FW_TRIAL_MS + 1000);
    CHECK_EQ(tile_actions(&r.t), 0);
}

/* The restart after an update: the bootloader picks the new program, and the
 * tile runs it on trial until it is told that it does well. */
static void firmware_trial(void)
{
    static rig_t r;
    fw_flash_t flash = chip_init();
    uint8_t arg[4], counter = 0;
    bool trial;

    flashsim_put(&chip, FW_SLOT_B, image, IMAGE_LEN);
    flashsim_trailer(&chip, FW_SLOT_B, FW_NEW, 1);
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_B);
    CHECK(trial);

    /* nobody confirms: after a minute it asks for a restart, once */
    rig_init(&r, NULL, 0);
    tile_set_flash(&r.t, &flash, FW_SLOT_B);
    CHECK_EQ(info_flags(&r), INFO_SLOT_B | INFO_TRIAL);
    put32(arg, IMAGE_LEN);
    cmd_reply(&r, ++counter, OP_FW_BEGIN, arg, 4, ST_BUSY, 0);  /* the old program stays */
    CHECK_EQ(chip.erases, 0);
    while (since(r.now, r.t.started) < FW_TRIAL_MS - 1) {
        ms(&r);
        CHECK_EQ(tile_actions(&r.t), 0);
    }
    ms(&r);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_REBOOT);
    run(&r, 5000);
    CHECK_EQ(tile_actions(&r.t), 0);
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_A);
    CHECK(!trial);

    /* A REBOOT in the first second of a trial is the one that started it,
     * said again by a hub that missed the answer: not obeyed, or the tile
     * would be back in its old program. Later it is a REBOOT like any. */
    rig_init(&r, NULL, 0);
    tile_set_flash(&r.t, &flash, FW_SLOT_B);
    cmd_reply(&r, ++counter, OP_REBOOT, NULL, 0, ST_BUSY, 0);
    cmd_to(&r, ID_ALL, 77, OP_REBOOT, NULL, 0);
    while (since(r.now, r.t.started) < FW_GUARD_MS - 1) {
        ms(&r);
        CHECK_EQ(tile_actions(&r.t), 0);
    }
    cmd_reply(&r, ++counter, OP_REBOOT, NULL, 0, ST_BUSY, 0);
    run(&r, ACTION_DELAY_MS + 50);
    CHECK_EQ(tile_actions(&r.t), 0);
    cmd_reply(&r, ++counter, OP_REBOOT, NULL, 0, ST_OK, 0);
    run(&r, ACTION_DELAY_MS - 1);
    CHECK_EQ(tile_actions(&r.t), 0);
    ms(&r);
    CHECK_EQ(tile_actions(&r.t), TILE_ACT_REBOOT);

    /* confirmed in time: it stays, and the next update can come */
    flashsim_trailer(&chip, FW_SLOT_B, FW_TRIED, 1);
    rig_init(&r, NULL, 0);
    tile_set_flash(&r.t, &flash, FW_SLOT_B);
    run(&r, 30000);
    cmd_reply(&r, ++counter, OP_FW_CONFIRM, NULL, 0, ST_OK, 0);
    CHECK_EQ(fw_slot_state(chip.mem, FW_SLOT_B), FW_GOOD);
    r.nout = 0;
    run(&r, 60);
    CHECK_EQ(count(&r, FT_INFO), 1);            /* the hub is told at once */
    CHECK_EQ(info_flags(&r), INFO_SLOT_B);
    run(&r, FW_TRIAL_MS);
    CHECK_EQ(tile_actions(&r.t), 0);
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_B);
    cmd_reply(&r, ++counter, OP_FW_BEGIN, arg, 4, ST_OK, 0);
    CHECK_EQ(chip.stray, 0);
    CHECK_EQ(chip.rewrites, 0);
}

/* ---- a blank tile behind a port: OP_CALL, OP_CLONE, and whose the port is ---- */

static void hold(rig_t *r, bool on)
{
    r->hold = on;
    run(r, 2 * BEACON_PERIOD_MS);
    CHECK_EQ(r->t.node.hold, on);
    memset(r->hellos, 0, sizeof r->hellos);
}

static void calls(void)
{
    static rig_t r;
    uint8_t arg[1];

    /* a tile with a parent looks for neighbours on all its other ports */
    rig_init(&r, NULL, 0);
    memset(r.hellos, 0, sizeof r.hellos);
    run(&r, 1200);
    CHECK(r.hellos[PORT_W] >= 2 && r.hellos[PORT_N] >= 2 && r.hellos[PORT_S] >= 2);

    /* under HOLD on none of them, */
    hold(&r, true);
    run(&r, 1200);
    CHECK_EQ(r.hellos[PORT_W] + r.hellos[PORT_N] + r.hellos[PORT_S], 0);
    CHECK(r.hellos[PORT_E] >= 2);           /* (the link it has lives on) */

    /* until it is told which */
    arg[0] = PORT_N;
    cmd_reply(&r, 1, OP_CALL, arg, 1, ST_OK, 0);
    run(&r, 1200);
    CHECK(r.hellos[PORT_N] >= 2);
    CHECK_EQ(r.hellos[PORT_W] + r.hellos[PORT_S], 0);
    arg[0] = TILE_PORTS;
    cmd_reply(&r, 2, OP_CALL, arg, 1, ST_BAD_ARG, 0);
    cmd_reply(&r, 3, OP_CALL, arg, 0, ST_BAD_ARG, 0);
    arg[0] = PORT_E;                        /* nothing to it: that port is up */
    cmd_reply(&r, 4, OP_CALL, arg, 1, ST_OK, 0);

    hold(&r, false);
    run(&r, 1200);
    CHECK(r.hellos[PORT_W] >= 2 && r.hellos[PORT_N] >= 2 && r.hellos[PORT_S] >= 2);
}

static flashsim_t blank_chip;
static romsim_t rom;

/* r: a tile with a program and a bootloader, under HOLD; behind its north
 * port a chip as it comes from the factory, in its ROM. */
static void clone_rig(rig_t *r, const fw_flash_t *flash)
{
    flashsim_init(&blank_chip, 3);
    romsim_init(&rom, blank_chip.mem);
    rig_init(r, NULL, 0);
    tile_set_flash(&r->t, flash, FW_SLOT_A);
    hold(r, true);
    r->rom = &rom;
    r->rom_port = PORT_N;
}

static void until_cloned(rig_t *r)
{
    for (int i = 0; i < 60000 && clone_running(&r->t.clone); i++)
        ms(r);
    CHECK(!clone_running(&r->t.clone));
}

static void clone_status(rig_t *r, uint8_t counter, uint8_t state, uint8_t port, uint8_t step,
                         uint8_t error)
{
    const sent_t *s = cmd_reply(r, counter, OP_CLONE, NULL, 0, ST_OK, CLONE_INFO_LEN);

    CHECK_EQ(s->pl[6], state);
    CHECK_EQ(s->pl[7], port);
    CHECK_EQ(s->pl[8], step);
    CHECK_EQ(s->pl[9], error);
    CHECK_EQ(get32(s->pl + 10) != 0 && get32(s->pl + 10) == get32(s->pl + 14),
             state == CLONE_DONE);
}

static void clones(void)
{
    static rig_t r;
    fw_flash_t flash = chip_init();
    fw_image_t got;
    tile_line_t line;
    uint8_t arg[1], counter = 0, wire[FRAME_MAX_WIRE], pl[HELLO_LEN];
    size_t w;

    /* a tile that was not given its flash has nothing to give */
    rig_init(&r, NULL, 0);
    hold(&r, true);
    arg[0] = PORT_N;
    cmd_reply(&r, ++counter, OP_CLONE, NULL, 0, ST_UNKNOWN, 0);
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_UNKNOWN, 0);

    /* nor has one whose program was put there with a debugger, with no
     * bootloader in front of it */
    rig_init(&r, NULL, 0);
    tile_set_flash(&r.t, &flash, FW_SLOT_A);
    clone_status(&r, ++counter, CLONE_NEVER, 0, CLONE_AT_NONE, CLONE_ERR_NONE);
    hold(&r, true);
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_FAILED, 0);
    clone_status(&r, ++counter, CLONE_FAILED, PORT_N, CLONE_AT_NONE, CLONE_ERR_IMAGE);
    tile_line(&r.t, PORT_N, &line);
    CHECK_EQ(line.parity, 'n');

    /* with no HOLD every port calls, and a ROM that hears a HELLO takes it
     * for the byte to measure the speed by: no port to clone on */
    flashsim_boot(&chip, FLASHSIM_BOOT_LEN, 5);
    clone_rig(&r, &flash);
    hold(&r, false);
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_BUSY, 0);

    /* under HOLD: not the port the parent is on, not one that calls, not
     * for a command sent to everybody */
    hold(&r, true);
    arg[0] = PORT_E;
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_BUSY, 0);
    arg[0] = TILE_PORTS;
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_BAD_ARG, 0);
    arg[0] = PORT_W;
    cmd_reply(&r, ++counter, OP_CALL, arg, 1, ST_OK, 0);
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_BUSY, 0);
    arg[0] = PORT_N;
    r.nout = 0;
    cmd_to(&r, ID_ALL, ++counter, OP_CLONE, arg, 1);
    CHECK_EQ(count(&r, FT_REPLY), 0);
    CHECK(!clone_running(&r.t.clone));
    CHECK_EQ(r.raw, 0);

    /* a port that is free */
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_OK, 0);
    CHECK(clone_running(&r.t.clone));
    clone_status(&r, ++counter, CLONE_RUNNING, PORT_N, CLONE_AT_SYNC, CLONE_ERR_NONE);
    tile_line(&r.t, PORT_N, &line);
    CHECK_EQ(line.baud, 115200);
    CHECK_EQ(line.parity, 'e');
    tile_line(&r.t, PORT_S, &line);
    CHECK_EQ(line.baud, 1000000);
    CHECK_EQ(line.parity, 'n');

    /* one at a time, and the port is not for neighbours now */
    arg[0] = PORT_S;
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_BUSY, 0);
    cmd_reply(&r, ++counter, OP_CALL, arg, 1, ST_OK, 0);
    arg[0] = PORT_N;
    cmd_reply(&r, ++counter, OP_CALL, arg, 1, ST_BUSY, 0);
    CHECK(!node_calls(&r.t.node, PORT_N));

    /* the tile is a tile meanwhile */
    run(&r, 150);
    cmd_reply(&r, ++counter, OP_PING, NULL, 0, ST_OK, 0);
    r.nout = 0;
    move(&r, 3, FULL, 40);
    move(&r, 3, 0, 40);
    CHECK(count(&r, FT_NOTE) >= 1);
    CHECK(clone_running(&r.t.clone));
    CHECK_EQ(r.hellos[PORT_N], 0);
    CHECK(r.hellos[PORT_S] >= 1);

    until_cloned(&r);
    clone_status(&r, ++counter, CLONE_DONE, PORT_N, CLONE_AT_GO, CLONE_ERR_NONE);
    CHECK(rom.went);
    CHECK(memcmp(blank_chip.mem, chip.mem, FW_BOOT_LEN + IMAGE_LEN) == 0);
    CHECK(fw_image_check(blank_chip.mem, FW_SLOT_A, &got));
    CHECK_EQ(got.version, FW_VERSION);
    CHECK(r.raw > IMAGE_LEN + FLASHSIM_BOOT_LEN);

    /* the port is a cable again, and silent until it is told to call */
    tile_line(&r.t, PORT_N, &line);
    CHECK_EQ(line.baud, 1000000);
    CHECK_EQ(line.parity, 'n');
    r.raw = 0;
    run(&r, 1200);
    CHECK_EQ(r.hellos[PORT_N], 0);
    CHECK_EQ(r.raw, 0);
    cmd_reply(&r, ++counter, OP_CALL, arg, 1, ST_OK, 0);
    memset(r.hellos, 0, sizeof r.hellos);
    run(&r, 1200);
    CHECK(r.hellos[PORT_N] >= 2);

    /* nobody behind the port: four bytes, and the port is the node's again */
    clone_rig(&r, &flash);
    arg[0] = PORT_S;
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_OK, 0);
    until_cloned(&r);
    clone_status(&r, ++counter, CLONE_NOBODY, PORT_S, CLONE_AT_SYNC, CLONE_ERR_SILENCE);
    CHECK_EQ(r.raw, CLONE_SYNC_TRIES);
    CHECK_EQ(rom.commands, 0);
    CHECK_EQ(blank_chip.mem[0], 0xFF);

    /* What a port hears while it is a ROM's line is the ROM's: a frame is
     * so many stray bytes, and no neighbour. */
    link_hello_payload(pl, KIND_TILE, 0x1234, 0);
    w = frame_encode(FT_HELLO, pl, HELLO_LEN, wire);
    arg[0] = PORT_N;
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_OK, 0);
    while (r.t.clone.step != CLONE_AT_WRITE)
        ms(&r);
    tile_rx(&r.t, PORT_N, wire, w, r.now);
    CHECK(!clone_running(&r.t.clone));
    clone_status(&r, ++counter, CLONE_FAILED, PORT_N, CLONE_AT_WRITE, CLONE_ERR_BYTE);
    CHECK(!r.t.node.port[PORT_N].link.up);
    CHECK_EQ(r.hellos[PORT_N], 0);
    /* ... and the same frame after it is a neighbour that calls */
    tile_rx(&r.t, PORT_N, wire, w, r.now);
    run(&r, 5);
    CHECK(r.hellos[PORT_N] >= 1);

    /* HOLD ends in the middle: the clone goes on to its end, and the port
     * calls after it */
    clone_rig(&r, &flash);
    cmd_reply(&r, ++counter, OP_CLONE, arg, 1, ST_OK, 0);
    run(&r, 50);
    hold(&r, false);
    run(&r, 200);
    CHECK(clone_running(&r.t.clone));
    until_cloned(&r);
    CHECK_EQ(r.hellos[PORT_N], 0);
    CHECK(r.hellos[PORT_W] >= 1 && r.hellos[PORT_S] >= 1);
    clone_status(&r, ++counter, CLONE_DONE, PORT_N, CLONE_AT_GO, CLONE_ERR_NONE);
    run(&r, 1200);
    CHECK(r.hellos[PORT_N] >= 2);
}

int main(void)
{
    RUN(records);
    RUN(info);
    RUN(notes_and_state);
    RUN(commands);
    RUN(repeats);
    RUN(counters_forgotten);
    RUN(save);
    RUN(reboot_and_bootloader);
    RUN(quiet);
    RUN(positions);
    RUN(position_steps);
    RUN(raw);
    RUN(firmware);
    RUN(firmware_trial);
    RUN(calls);
    RUN(clones);
    return T_DONE();
}
