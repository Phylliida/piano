/* hub.c, grid.c and console.c: a real hub, and tiles played by hand.
 *
 * The fake tiles send what real ones send (HELLO, INFO, STATE, NOTE) and
 * answer commands the way tile.c does: a repeat of the last command gets
 * the reply again and is not run twice. */
#include "hub.h"
#include "clone.h"
#include "flashsim.h"
#include "t.h"

#include <stdio.h>
#include <stdlib.h>

static const uint8_t UID[12] = {9, 8, 7, 6, 5, 4, 3, 2, 1, 0, 1, 2};

#define MAX_FAKES 40

typedef struct {
    uint32_t id;
    bool alive;                 /* sends STATE and INFO by itself */
    bool root;                  /* on the hub's cable: sends HELLO */
    int deaf;                   /* commands it will still not hear */
    int mute;                   /* replies that will still get lost */
    uint8_t status;             /* what it answers */

    uint8_t events;
    uint8_t bitmap[5];
    uint8_t flags, cols, rows, parent, hops;
    uint32_t nbr_id[TILE_PORTS];
    uint8_t nbr_port[TILE_PORTS];
    bool old;                   /* its program is from before the two rates: short HELLO and INFO */
    uint8_t hello_flags;        /* HELLO's last byte */
    uint8_t rates, slow;        /* INFO's last two */

    int heard;                  /* commands for it that came */
    int runs;                   /* ... and were new, so it ran them */
    int bcast_runs;
    bool have_cmd, have_bcast;
    uint8_t last_cmd, last_bcast;
    uint8_t op, arg[CMD_MAX_ARGS], arg_len;     /* the last command it ran */
    uint8_t reply[2 + REPLY_MAX_DATA], reply_len;

    uint8_t fw_info[FW_INFO_LEN];       /* what it answers OP_FW_INFO with */
    uint32_t fw_next;                   /* ... and a write or a commit */
    uint8_t clone[CLONE_INFO_LEN];      /* ... and OP_CLONE without a port */
} fake_t;

typedef struct {
    uint32_t at, target;
    uint8_t counter, op, arg[CMD_MAX_ARGS], arg_len;
} cmd_t;

static hub_t h;
static uint32_t now;
static fake_t fake[MAX_FAKES];
static int nfake;

static cmd_t cmds[8192];
static int ncmds;
static uint8_t midi[8192][3];
static int nmidi;
static char text[1 << 17];
static size_t ntext;
static int beacons, frames;
static uint32_t last_frame;
static unsigned acts;
static uint32_t act_at;
static bool hold_midi, hold_text;

static void clear(void)
{
    ncmds = nmidi = beacons = frames = 0;
    ntext = 0;
    text[0] = 0;
    acts = 0;
}

/* ---- what the fakes send ---- */

static void up(uint32_t id, uint8_t type, const uint8_t *body, uint8_t n)
{
    uint8_t pl[FRAME_MAX_PAYLOAD], wire[FRAME_MAX_WIRE];

    put32(pl, id);
    if (n)
        memcpy(pl + UP_HEAD_LEN, body, n);
    size_t w = frame_encode(type, pl, (size_t)n + UP_HEAD_LEN, wire);
    hub_rx(&h, wire, w, now);
}

static void send_hello(int i)
{
    uint8_t pl[HELLO_LEN], wire[FRAME_MAX_WIRE];

    link_hello_payload(pl, KIND_TILE, fake[i].id, PORT_E);
    pl[7] = fake[i].hello_flags;
    size_t w = frame_encode(FT_HELLO, pl, fake[i].old ? HELLO_MIN_LEN : HELLO_LEN, wire);
    hub_rx(&h, wire, w, now);
}

static void send_info(int i)
{
    const fake_t *f = &fake[i];
    uint8_t b[INFO_LEN - UP_HEAD_LEN] = {0};

    put16(b, FW_VERSION);
    b[2] = f->flags;
    b[3] = f->cols;
    b[4] = f->rows;
    b[5] = f->parent;
    b[6] = f->hops;
    for (int p = 0; p < TILE_PORTS; p++) {
        put32(b + 7 + 5 * p, f->nbr_id[p]);
        b[7 + 5 * p + 4] = f->nbr_port[p];
    }
    put16(b + 27, 12);
    put16(b + 29, 3);
    put16(b + 31, 4);
    b[33] = f->rates;
    b[34] = f->slow;
    up(f->id, FT_INFO, b, f->old ? INFO_MIN_LEN - UP_HEAD_LEN : sizeof b);
}

static void state_raw(int i, uint8_t counter, const uint8_t bitmap[5])
{
    uint8_t b[STATE_LEN - UP_HEAD_LEN];

    b[0] = counter;
    memcpy(b + 1, bitmap, 5);
    up(fake[i].id, FT_STATE, b, sizeof b);
}

static void send_state(int i)
{
    state_raw(i, fake[i].events, fake[i].bitmap);
}

static void note_raw(int i, uint8_t counter, uint8_t key, bool on, uint16_t speed)
{
    uint8_t b[NOTE_LEN - UP_HEAD_LEN];

    b[0] = counter;
    b[1] = (uint8_t)(key | (on ? 0x80u : 0u));
    put16(b + 2, speed);
    up(fake[i].id, FT_NOTE, b, sizeof b);
}

/* The key moves on the fake; the NOTE frame may or may not get through. */
static void key_moves(int i, uint8_t key, bool on)
{
    fake_t *f = &fake[i];

    f->events++;
    if (on)
        f->bitmap[key >> 3] |= (uint8_t)(1u << (key & 7));
    else
        f->bitmap[key >> 3] &= (uint8_t)~(1u << (key & 7));
}

static void note(int i, uint8_t key, bool on, uint16_t speed)
{
    key_moves(i, key, on);
    note_raw(i, fake[i].events, key, on, speed);
}

/* ---- what the fakes do with commands ---- */

static void fake_cmd(int i, const cmd_t *c)
{
    fake_t *f = &fake[i];

    if (c->target == ID_ALL) {
        if (f->have_bcast && f->last_bcast == c->counter)
            return;
        f->have_bcast = true;
        f->last_bcast = c->counter;
        f->bcast_runs++;
        f->op = c->op;
        memcpy(f->arg, c->arg, sizeof f->arg);
        f->arg_len = c->arg_len;
        return;
    }

    f->heard++;
    if (f->deaf > 0) {
        f->deaf--;
        return;
    }
    if (!(f->have_cmd && f->last_cmd == c->counter)) {
        f->have_cmd = true;
        f->last_cmd = c->counter;
        f->runs++;
        f->op = c->op;
        memcpy(f->arg, c->arg, sizeof f->arg);
        f->arg_len = c->arg_len;

        f->reply[0] = c->counter;
        f->reply[1] = f->status;
        f->reply_len = 2;
        if (f->status == ST_OK && c->op == OP_GET) {
            put32(f->reply + 2, 100u + c->arg[0]);
            f->reply_len = 6;
        } else if (f->status == ST_OK && c->op == OP_CAL && c->arg[0] == CAL_STOP) {
            f->reply[2] = 37;
            f->reply_len = 3;
        } else if (f->status == ST_OK && c->op == OP_FW_INFO) {
            memcpy(f->reply + 2, f->fw_info, FW_INFO_LEN);
            f->reply_len = 2 + FW_INFO_LEN;
        } else if (f->status == ST_OK && c->op == OP_CLONE && c->arg_len == 0) {
            memcpy(f->reply + 2, f->clone, CLONE_INFO_LEN);
            f->reply_len = 2 + CLONE_INFO_LEN;
        } else if (f->status != ST_UNKNOWN && (c->op == OP_FW_WRITE || c->op == OP_FW_COMMIT)) {
            put32(f->reply + 2, f->fw_next);    /* whether it went well or not */
            f->reply_len = 6;
        }
    }
    if (f->mute > 0) {
        f->mute--;
        return;
    }
    up(f->id, FT_REPLY, f->reply, f->reply_len);
}

/* ---- the rig ---- */

/* Take everything the hub has to give: frames for the cable, MIDI, text. */
static void drain(void)
{
    uint8_t wire[FRAME_MAX_WIRE], pl[FRAME_MAX_PAYLOAD], type = 0, len = 0, m[3], buf[256];
    size_t w, n;

    while ((w = hub_tx(&h, wire)) != 0) {
        frame_rx_t rx;
        frame_result_t res = FRAME_NONE;

        frame_rx_reset(&rx);
        for (size_t i = 0; i < w; i++)
            res = frame_rx_byte(&rx, wire[i], &type, pl, &len);
        CHECK_EQ(res, FRAME_OK);
        frames++;
        last_frame = now;
        if (type == FT_BEACON)
            beacons++;
        if (type != FT_CMD || len < CMD_HEAD_LEN || ncmds >= 8192)
            continue;

        cmd_t *c = &cmds[ncmds++];
        memset(c, 0, sizeof *c);
        c->at = now;
        c->target = get32(pl);
        c->counter = pl[4];
        c->op = pl[5];
        c->arg_len = (uint8_t)(len - CMD_HEAD_LEN);
        memcpy(c->arg, pl + CMD_HEAD_LEN, c->arg_len > sizeof c->arg ? sizeof c->arg : c->arg_len);
        for (int i = 0; i < nfake; i++) {
            if (fake[i].alive && (c->target == ID_ALL || c->target == fake[i].id))
                fake_cmd(i, c);
        }
    }
    while (!hold_midi && nmidi < 8192 && hub_midi_get(&h, m))
        memcpy(midi[nmidi++], m, 3);
    while (!hold_text && (n = hub_console_read(&h, buf, sizeof buf)) != 0) {
        if (ntext + n < sizeof text) {
            memcpy(text + ntext, buf, n);
            ntext += n;
            text[ntext] = 0;
        }
    }
    unsigned a = hub_actions(&h);
    if (a) {
        acts |= a;
        act_at = now;
    }
}

static void step(void)
{
    now++;
    for (int i = 0; i < nfake; i++) {
        if (!fake[i].alive)
            continue;
        if (fake[i].root && now % HELLO_PERIOD_MS == 0)
            send_hello(i);
        if ((now + 7u * (unsigned)i) % STATE_PERIOD_MS == 3)
            send_state(i);
        if ((now + 13u * (unsigned)i) % INFO_PERIOD_MS == 500)
            send_info(i);
    }
    hub_tick(&h, now);
    drain();
}

static void run(uint32_t ms)
{
    while (ms--)
        step();
}

/* Fake i's port pi is cabled to fake j's port pj. */
static void cable(int i, uint8_t pi, int j, uint8_t pj)
{
    fake[i].nbr_id[pi] = fake[j].id;
    fake[i].nbr_port[pi] = pj;
    fake[j].nbr_id[pj] = fake[i].id;
    fake[j].nbr_port[pj] = pi;
}

/* The hub's cable goes to fake i's east port. */
static void set_root(int i)
{
    for (int k = 0; k < nfake; k++) {
        if (fake[k].root) {
            fake[k].root = false;
            fake[k].nbr_id[PORT_E] = ID_NONE;
        }
    }
    fake[i].root = true;
    fake[i].nbr_id[PORT_E] = h.node.id;
    fake[i].nbr_port[PORT_E] = 0;
    fake[i].parent = PORT_E;
    fake[i].hops = 0;
}

/* A hub that just started and n tiles nobody has cabled together yet. */
static void start(int n)
{
    memset(fake, 0, sizeof fake);
    nfake = n;
    hold_midi = hold_text = false;
    now = 1000;
    hub_init(&h, UID, NULL, 0, now);
    for (int i = 0; i < n; i++) {
        fake_t *f = &fake[i];
        /* IDs in no particular order */
        f->id = 0x51000000u + (uint32_t)((i * 37 + 11) % 64) * 0x101u;
        f->alive = true;
        f->cols = KEYS_COLS;
        f->rows = KEYS_ROWS;
        f->parent = PORT_NONE;
        f->hops = 0xFF;
        f->old = true;          /* most tests are not about rates */
    }
    if (n)
        set_root(0);
    clear();
}

/* Everybody says who they are; the hub lays them out. Table index = fake index. */
static void settle(void)
{
    for (int i = 0; i < nfake; i++) {
        if (!fake[i].alive)
            continue;
        if (fake[i].root)
            send_hello(i);
        send_info(i);
        send_state(i);
    }
    run(3);
    clear();
}

static hub_tile_t *T(int i)
{
    return hub_find(&h, fake[i].id);
}

/* Type a line. Everything has to be taken at once. */
static void type(const char *line)
{
    size_t n = strlen(line);

    drain();
    clear();
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)line, n, now), n);
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)"\n", 1, now), 1);
    drain();
}

static void wait_done(void)
{
    for (int i = 0; i < 10000 && (h.job.kind != JOB_NONE || h.bcast_left); i++)
        step();
    step();
}

/* Type a line and wait for its `ok` or `error`. */
static void say(const char *line)
{
    type(line);
    wait_done();
}

static bool said(const char *what)
{
    return strstr(text, what) != NULL;
}

static int times_said(const char *what)
{
    int n = 0;

    for (const char *p = text; (p = strstr(p, what)) != NULL; p += strlen(what))
        n++;
    return n;
}

/* The text ends with this line. */
static bool ends(const char *line)
{
    size_t n = strlen(line);

    return ntext >= n + 2 && !memcmp(text + ntext - n - 2, line, n) &&
           !memcmp(text + ntext - 2, "\r\n", 2);
}

#define CHECK_MIDI(i, s, a, b) do { \
        CHECK((i) < nmidi); \
        if ((i) < nmidi) { \
            CHECK_EQ(midi[i][0], s); \
            CHECK_EQ(midi[i][1], a); \
            CHECK_EQ(midi[i][2], b); \
        } \
    } while (0)

static int used(void)
{
    int n = 0;

    for (int i = 0; i < HUB_MAX_TILES; i++)
        n += h.tile[i].used;
    return n;
}

static int placed(void)
{
    int n = 0;

    for (int i = 0; i < HUB_MAX_TILES; i++)
        n += h.tile[i].used && h.tile[i].placed;
    return n;
}

/* ------------------------------------------------------------- the table --- */

static void table(void)
{
    uint8_t none[5] = {0};

    start(1);
    CHECK_EQ(used(), 0);

    /* a tile is known from its first frame, whatever that is */
    send_state(0);
    CHECK_EQ(used(), 1);
    CHECK(T(0) != NULL && T(0) == &h.tile[0]);
    CHECK(!T(0)->have_info);
    CHECK(!T(0)->placed);

    /* frames from nobody, everybody or the hub itself are not tiles */
    uint8_t b[STATE_LEN - UP_HEAD_LEN] = {0};
    up(ID_NONE, FT_STATE, b, sizeof b);
    up(ID_ALL, FT_STATE, b, sizeof b);
    up(h.node.id, FT_STATE, b, sizeof b);
    CHECK_EQ(used(), 1);

    settle();
    CHECK(T(0)->have_info);
    CHECK(T(0)->placed);
    CHECK_EQ(T(0)->version, FW_VERSION);
    CHECK_EQ(T(0)->uptime, 12);
    CHECK_EQ(T(0)->crc_drops, 3);
    CHECK_EQ(T(0)->queue_drops, 4);

    /* silent for 500 ms: its notes stop */
    note(0, 0, true, 1000);
    CHECK_EQ(nmidi, 0);
    drain();
    CHECK_EQ(nmidi, 1);
    fake[0].alive = false;
    uint32_t last = T(0)->last_heard;
    clear();
    while (now - last < TILE_SILENT_MS - 1)
        step();
    CHECK(!T(0)->silent);
    CHECK_EQ(nmidi, 0);
    step();
    CHECK(T(0)->silent);
    CHECK_EQ(h.stats.silent, 1);
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x80, 48, 64);
    CHECK_EQ(h.held[48], 0);

    /* its link went down meanwhile, and with it every tile's place */
    CHECK(!T(0)->placed);
    send_hello(0);
    step();
    CHECK(T(0)->placed);

    /* heard again: not silent, and the key it still holds comes back */
    state_raw(0, fake[0].events, fake[0].bitmap);
    CHECK(!T(0)->silent);
    state_raw(0, fake[0].events, fake[0].bitmap);
    drain();
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(1, 0x90, 48, notes_velocity_mid(&h.set));
    state_raw(0, fake[0].events, none);
    state_raw(0, fake[0].events, none);

    /* not heard for 3 s: forgotten */
    last = T(0)->last_heard;
    while (now - last < TILE_FORGET_MS - 1)
        step();
    CHECK_EQ(used(), 1);
    step();
    CHECK_EQ(used(), 0);
    CHECK_EQ(h.stats.silent, 2);

    /* 32 tiles fit, the 33rd is counted and left out */
    start(0);
    for (uint32_t i = 0; i < HUB_MAX_TILES + 1; i++)
        up(0x100 + i, FT_STATE, b, sizeof b);
    CHECK_EQ(used(), HUB_MAX_TILES);
    CHECK_EQ(h.stats.no_room, 1);
    CHECK(hub_find(&h, 0x100 + HUB_MAX_TILES) == NULL);
    up(0x100 + HUB_MAX_TILES, FT_STATE, b, sizeof b);
    CHECK_EQ(h.stats.no_room, 2);

    /* short frames do no harm */
    start(1);
    settle();
    up(fake[0].id, FT_NOTE, b, 3);
    up(fake[0].id, FT_STATE, b, 5);
    up(fake[0].id, FT_INFO, b, 6);
    up(fake[0].id, FT_REPLY, b, 1);
    up(fake[0].id, FT_POS, b, 1);
    up(fake[0].id, FT_RAW, b, 2);
    up(fake[0].id, 0x2F, b, 6);
    drain();
    CHECK_EQ(nmidi, 0);
    CHECK_EQ(ntext, 0);
    CHECK(T(0)->placed);
}

/* --------------------------------------------------------------- the grid --- */

static void grid_line(void)
{
    start(3);
    cable(0, PORT_W, 1, PORT_E);
    cable(1, PORT_W, 2, PORT_E);
    settle();

    CHECK_EQ(hub_root(&h), fake[0].id);
    CHECK_EQ(placed(), 3);
    CHECK_EQ(T(0)->u, 2);
    CHECK_EQ(T(1)->u, 1);
    CHECK_EQ(T(2)->u, 0);
    CHECK_EQ(T(0)->v + T(1)->v + T(2)->v, 0);
    CHECK_EQ(h.width, 3);
    CHECK_EQ(h.height, 1);
    CHECK_EQ(h.nproblems, 0);

    /* a column, the hub's tile at the top */
    start(3);
    cable(0, PORT_S, 1, PORT_N);
    cable(1, PORT_S, 2, PORT_N);
    settle();
    CHECK_EQ(T(0)->v, 2);
    CHECK_EQ(T(1)->v, 1);
    CHECK_EQ(T(2)->v, 0);
    CHECK_EQ(h.width, 1);
    CHECK_EQ(h.height, 3);

    /* a tile that is not cabled to anything placed has no place */
    start(2);
    settle();
    CHECK(T(0)->placed);
    CHECK(!T(1)->placed);
    CHECK_EQ(h.width, 1);
    CHECK_EQ(h.height, 1);
    /* ... until its cable is in */
    cable(0, PORT_N, 1, PORT_S);
    send_info(0);
    send_info(1);
    run(2);
    CHECK(T(1)->placed);
    CHECK_EQ(T(1)->u, 0);
    CHECK_EQ(T(1)->v, 1);
    CHECK_EQ(h.height, 2);
    /* ... and out again */
    fake[0].nbr_id[PORT_N] = ID_NONE;
    fake[1].nbr_id[PORT_S] = ID_NONE;
    send_info(0);
    send_info(1);
    run(2);
    CHECK(!T(1)->placed);
    CHECK_EQ(h.height, 1);
}

/* Nine tiles in a square, every neighbour cabled: twelve cables, four loops. */
static void grid_3x3(void)
{
    start(9);
    for (int y = 0; y < 3; y++) {
        for (int x = 0; x < 3; x++) {
            if (x < 2)
                cable(x + 3 * y, PORT_E, x + 1 + 3 * y, PORT_W);
            if (y < 2)
                cable(x + 3 * y, PORT_N, x + 3 * (y + 1), PORT_S);
        }
    }
    set_root(5);                /* the right-hand tile of the middle row */
    settle();

    CHECK_EQ(hub_root(&h), fake[5].id);
    CHECK_EQ(placed(), 9);
    for (int i = 0; i < 9; i++) {
        CHECK_EQ(T(i)->u, i % 3);
        CHECK_EQ(T(i)->v, i / 3);
    }
    CHECK_EQ(h.width, 3);
    CHECK_EQ(h.height, 3);
    CHECK_EQ(h.nproblems, 0);

    say("grid");
    CHECK(said("hub on tile 5\r\n3 x 3\r\n  6  7  8\r\n  3  4  5\r\n  0  1  2\r\n"
               "slow: the hub to tile 5 port E, 1 Mbaud: tile 5 offers no more\r\nok\r\n"));

    /* the hub's cable moves to the bottom left tile: same picture */
    set_root(0);
    for (int i = 0; i < 9; i++)
        send_info(i);
    run(150);
    CHECK_EQ(hub_root(&h), fake[0].id);
    for (int i = 0; i < 9; i++) {
        CHECK_EQ(T(i)->u, i % 3);
        CHECK_EQ(T(i)->v, i / 3);
    }
    say("grid");
    CHECK(said("hub on tile 0\r\n3 x 3\r\n"));
}

static void grid_problems(void)
{
    /* a north port cabled to a north port: no telling where that tile is */
    start(2);
    cable(0, PORT_N, 1, PORT_N);
    settle();
    CHECK(T(0)->placed);
    CHECK(!T(1)->placed);
    CHECK_EQ(h.nproblems, 1);
    CHECK_EQ(h.problem[0].what, PROBLEM_PORTS);
    CHECK(h.problem[0].a < h.problem[0].b);
    CHECK_EQ(h.problem[0].a_port, PORT_N);
    CHECK_EQ(h.problem[0].b_port, PORT_N);
    say("grid");
    CHECK(said("unplaced: 1\r\n"));
    CHECK(said(" port N is cabled to "));
    CHECK(!said("contradict"));

    /* three tiles in a row and a cable from the first to the last that says
     * the last is above the first: one problem, reported once though both
     * ends see it */
    start(3);
    cable(0, PORT_W, 1, PORT_E);
    cable(1, PORT_W, 2, PORT_E);
    cable(0, PORT_N, 2, PORT_S);
    settle();
    CHECK_EQ(placed(), 3);
    CHECK_EQ(h.nproblems, 1);
    CHECK_EQ(h.problem[0].what, PROBLEM_PLACE);
    /* the hub's tile's own cables are believed first */
    CHECK_EQ(T(0)->u, 1);
    CHECK_EQ(T(0)->v, 0);
    CHECK_EQ(T(1)->u, 0);
    CHECK_EQ(T(1)->v, 0);
    CHECK_EQ(T(2)->u, 1);
    CHECK_EQ(T(2)->v, 1);
    say("grid");
    CHECK_EQ(times_said("problem:"), 1);
    CHECK(said("which the other cables contradict"));

    /* two tiles cabled into the same place: one gets it */
    start(5);
    cable(0, PORT_W, 1, PORT_E);
    cable(0, PORT_N, 2, PORT_S);
    cable(1, PORT_N, 3, PORT_S);
    cable(2, PORT_W, 4, PORT_E);
    settle();
    CHECK_EQ(placed(), 4);
    CHECK(T(3)->placed != T(4)->placed);
    CHECK_EQ(h.nproblems, 1);
    CHECK_EQ(h.problem[0].what, PROBLEM_PLACE);

    /* a tile with another key layout is known but not laid out */
    start(2);
    cable(0, PORT_N, 1, PORT_S);
    fake[1].cols = 4;
    settle();
    CHECK(!T(1)->placed);
    CHECK_EQ(h.nproblems, 0);
    say("tiles");
    CHECK(said("(4 x 5 keys: not supported)"));

    /* nobody on the hub's cable: no tile has a place */
    start(2);
    cable(0, PORT_N, 1, PORT_S);
    settle();
    CHECK_EQ(placed(), 2);
    fake[0].alive = fake[1].alive = false;
    run(LINK_UP_MS + 5);
    CHECK_EQ(hub_root(&h), ID_NONE);
    CHECK_EQ(used(), 2);
    CHECK_EQ(placed(), 0);
    CHECK_EQ(h.width, 0);
    CHECK_EQ(h.height, 0);
    say("grid");
    CHECK(said("hub: no tile on its cable\r\n0 x 0\r\nunplaced: 0 1\r\nok\r\n"));

    /* a tile that claims to be its own neighbour, or the hub's */
    start(2);
    cable(0, PORT_W, 0, PORT_E);
    fake[1].nbr_id[PORT_S] = h.node.id;
    settle();
    CHECK_EQ(placed(), 1);
    CHECK_EQ(h.nproblems, 0);
}

/* ------------------------------------------------------------------ notes --- */

static void notes(void)
{
    start(2);
    settle();                   /* tile 1 is not cabled: it has no place */

    note(0, 0, true, 1000);
    note(0, 7, true, 3000);
    note(0, 0, false, 500);
    drain();
    CHECK_EQ(nmidi, 3);
    CHECK_MIDI(0, 0x90, 48, notes_velocity(&h.set, 1000));
    CHECK_MIDI(1, 0x90, 66, notes_velocity(&h.set, 3000));
    CHECK_MIDI(2, 0x80, 48, notes_velocity(&h.set, 500));
    CHECK(midi[0][2] > 1 && midi[0][2] < midi[1][2] && midi[1][2] < 127);
    CHECK_EQ(h.held[66], 1);
    CHECK_EQ(h.held[48], 0);

    /* the same frame again, and an older one: counted, not played */
    clear();
    note_raw(0, fake[0].events, 0, false, 500);
    note_raw(0, (uint8_t)(fake[0].events - 2), 0, true, 1000);
    drain();
    CHECK_EQ(nmidi, 0);
    CHECK_EQ(h.stats.notes_old, 2);
    CHECK_EQ(h.stats.notes_lost, 0);

    /* a gap in the counter: two frames never came; this one is played */
    fake[0].events += 2;
    note(0, 7, false, 700);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x80, 66, notes_velocity(&h.set, 700));
    CHECK_EQ(h.stats.notes_lost, 2);

    /* a key that does not exist */
    clear();
    note_raw(0, (uint8_t)(fake[0].events + 1), 40, true, 1000);
    note_raw(0, (uint8_t)(fake[0].events + 1), 0x7F, true, 1000);
    drain();
    CHECK_EQ(nmidi, 0);

    /* the counter wraps */
    fake[0].events = 0xFE;
    state_raw(0, 0xFE, fake[0].bitmap);
    state_raw(0, 0xFE, fake[0].bitmap);
    T(0)->events = 0xFE;
    clear();
    note(0, 1, true, 1000);     /* 0xFF */
    note(0, 1, false, 1000);    /* 0x00 */
    note(0, 1, true, 1000);     /* 0x01 */
    drain();
    CHECK_EQ(nmidi, 3);
    CHECK_EQ(h.stats.notes_lost, 2);
    CHECK_EQ(h.stats.notes_old, 2);
    note(0, 1, false, 1000);
    drain();

    /* another channel */
    h.set.channel = 5;
    clear();
    note(0, 2, true, 1000);
    note(0, 2, false, 1000);
    drain();
    CHECK_MIDI(0, 0x95, 48 + 14, notes_velocity(&h.set, 1000));
    CHECK_MIDI(1, 0x85, 48 + 14, notes_velocity(&h.set, 1000));
    h.set.channel = 0;

    /* a tile without a place has no notes; its keys are still followed */
    clear();
    note(1, 3, true, 1000);
    drain();
    CHECK_EQ(nmidi, 0);
    CHECK(KEY_BIT(T(1)->on, 3));
    note(1, 3, false, 1000);
    drain();
    CHECK_EQ(nmidi, 0);
    CHECK(!KEY_BIT(T(1)->on, 3));

    /* a note off the end of MIDI's range is not played */
    h.set.base = 127;
    clear();
    note(0, 0, true, 1000);     /* 127 */
    note(0, 1, true, 1000);     /* 134 */
    note(0, 0, false, 1000);
    note(0, 1, false, 1000);
    drain();
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(0, 0x90, 127, notes_velocity(&h.set, 1000));
    CHECK_MIDI(1, 0x80, 127, notes_velocity(&h.set, 1000));

    /* an on for a key that is on already: its off was lost */
    h.set.base = 48;
    clear();
    note(0, 5, true, 1000);
    fake[0].events++;           /* the off, lost */
    note(0, 5, true, 2000);
    drain();
    CHECK_EQ(nmidi, 3);
    CHECK_MIDI(1, 0x80, midi[0][1], 64);
    CHECK_MIDI(2, 0x90, midi[0][1], notes_velocity(&h.set, 2000));
    CHECK_EQ(h.held[midi[0][1]], 1);
}

/* Keys 4 and 38 of one tile are the same note. */
static void same_pitch(void)
{
    start(1);
    settle();
    CHECK_EQ(notes_note(&h.set, 0, 0, 4), 76);
    CHECK_EQ(notes_note(&h.set, 0, 0, 38), 76);

    note(0, 4, true, 1000);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x90, 76, notes_velocity(&h.set, 1000));

    note(0, 38, true, 2000);    /* struck again */
    drain();
    CHECK_EQ(nmidi, 3);
    CHECK_MIDI(1, 0x80, 76, 64);
    CHECK_MIDI(2, 0x90, 76, notes_velocity(&h.set, 2000));

    note(0, 4, false, 500);     /* the other key still holds it */
    drain();
    CHECK_EQ(nmidi, 3);

    note(0, 38, false, 600);
    drain();
    CHECK_EQ(nmidi, 4);
    CHECK_MIDI(3, 0x80, 76, notes_velocity(&h.set, 600));
    CHECK_EQ(h.held[76], 0);
}

static void state_heals(void)
{
    uint8_t mid;

    start(1);
    settle();
    fake[0].alive = false;      /* its STATEs by hand from here */
    mid = notes_velocity_mid(&h.set);
    CHECK(mid > 50 && mid < 80);

    /* a note on that got lost */
    key_moves(0, 3, true);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 0);         /* once is not enough: the NOTE may be on its way */
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x90, notes_note(&h.set, 0, 0, 3), mid);
    CHECK_EQ(h.stats.healed_on, 1);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 1);

    /* its note off arrives: played; the hub knows one frame was lost */
    note(0, 3, false, 900);
    drain();
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(1, 0x80, notes_note(&h.set, 0, 0, 3), notes_velocity(&h.set, 900));
    CHECK_EQ(h.stats.notes_lost, 1);

    /* a note off that got lost */
    clear();
    note(0, 9, true, 1000);
    key_moves(0, 9, false);
    send_state(0);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(1, 0x80, notes_note(&h.set, 0, 0, 9), 64);
    CHECK_EQ(h.stats.healed_off, 1);

    /* a STATE that overtook its NOTE: the NOTE is played as it is, and
     * nothing is put right */
    clear();
    key_moves(0, 5, true);
    send_state(0);
    note_raw(0, fake[0].events, 5, true, 4000);
    send_state(0);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x90, notes_note(&h.set, 0, 0, 5), notes_velocity(&h.set, 4000));
    CHECK_EQ(h.stats.healed_on, 1);
    CHECK_EQ(h.stats.notes_old, 0);

    /* one old STATE (from before the key went down) changes nothing */
    uint8_t none[5] = {0};
    clear();
    state_raw(0, (uint8_t)(fake[0].events - 1), none);
    send_state(0);
    state_raw(0, (uint8_t)(fake[0].events - 1), none);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 0);
    CHECK_EQ(h.stats.healed_off, 1);

    /* The tile started again: it counts from 0 and holds nothing. Two
     * STATEs to believe it, one more to be sure about the key. */
    fake[0].events = 0;
    memset(fake[0].bitmap, 0, 5);
    T(0)->events = 100;         /* far enough along that 0 looks old */
    send_state(0);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 0);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x80, notes_note(&h.set, 0, 0, 5), 64);
    clear();
    note(0, 6, true, 1000);     /* its first note is not taken for an old one */
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_EQ(h.stats.notes_old, 0);

    /* two keys wrong at once, in different bytes */
    start(1);
    settle();
    fake[0].alive = false;
    key_moves(0, 0, true);
    key_moves(0, 39, true);
    send_state(0);
    send_state(0);
    drain();
    CHECK_EQ(nmidi, 2);
    CHECK_EQ(h.stats.healed_on, 2);
    CHECK(KEY_BIT(T(0)->on, 0) && KEY_BIT(T(0)->on, 39));

    /* bits past key 39 in the last byte mean nothing */
    uint8_t odd[5];
    memcpy(odd, fake[0].bitmap, 5);
    clear();
    state_raw(0, fake[0].events, odd);
    state_raw(0, fake[0].events, odd);
    drain();
    CHECK_EQ(nmidi, 0);
}

static void aftertouch(void)
{
    uint8_t pos[4] = {3, 200, 9, 100};

    start(1);
    settle();
    note(0, 3, true, 1000);
    drain();
    clear();

    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    CHECK_EQ(nmidi, 0);         /* not wanted */

    h.set.aftertouch = 1;
    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    CHECK_EQ(nmidi, 1);         /* key 9 is not on: nothing to press harder */
    CHECK_MIDI(0, 0xA0, notes_note(&h.set, 0, 0, 3), 100);

    uint8_t odd[3] = {3, 255, 44};      /* half a pair at the end; a key too many */
    clear();
    up(fake[0].id, FT_POS, odd, sizeof odd);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0xA0, notes_note(&h.set, 0, 0, 3), 127);
}

/* -------------------------------------------------------------------- MPE --- */

/* What tells a synth the zone: so many member channels, and their pitch
 * bend range. Returns the index of the message after those. */
static int zone_at(int i, uint8_t members, uint8_t range)
{
    CHECK_MIDI(i, 0xB0, 121, 0);
    CHECK_MIDI(i + 1, 0xB0, 100, 6);
    CHECK_MIDI(i + 2, 0xB0, 101, 0);
    CHECK_MIDI(i + 3, 0xB0, 6, members);
    CHECK_MIDI(i + 4, 0xB0, 100, 127);
    CHECK_MIDI(i + 5, 0xB0, 101, 127);
    i += 6;
    for (uint8_t c = 1; c <= members; c++, i += 7) {
        CHECK_MIDI(i, 0xB0 | c, 100, 0);
        CHECK_MIDI(i + 1, 0xB0 | c, 101, 0);
        CHECK_MIDI(i + 2, 0xB0 | c, 6, range);
        CHECK_MIDI(i + 3, 0xB0 | c, 38, 0);
        CHECK_MIDI(i + 4, 0xB0 | c, 100, 127);
        CHECK_MIDI(i + 5, 0xB0 | c, 101, 127);
        CHECK_MIDI(i + 6, 0xB0 | c, 123, 0);
    }
    return i;
}

/* A note on in MPE, on channel index `c`: its bend, no pressure, the note. */
#define CHECK_ON(i, c, bend, n, vel) do { \
        CHECK_MIDI(i, 0xE0 | (c), (bend) & 0x7F, (bend) >> 7); \
        CHECK_MIDI((i) + 1, 0xD0 | (c), 0, 0); \
        CHECK_MIDI((i) + 2, 0x90 | (c), n, vel); \
    } while (0)

static void press(uint8_t key, bool on)
{
    note(0, key, on, on ? 1000 : 500);
    drain();
}

static void mpe_zone(void)
{
    start(1);
    settle();
    clear();
    hub_midi_listener(&h);
    drain();
    CHECK_EQ(nmidi, 0);                 /* without MPE there is nothing to tell */
    CHECK_EQ(hub_midi_main(&h), 0);
    h.set.channel = 5;
    CHECK_EQ(hub_midi_main(&h), 5);

    say("set mpe 15");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(nmidi, 6 + 15 * 7);
    CHECK_EQ(zone_at(0, 15, 48), nmidi);
    CHECK_EQ(hub_midi_main(&h), 0);     /* the master channel, whatever `channel` says */
    say("get mpe");
    CHECK(said("mpe = 15"));

    /* somebody new listens: the same again */
    clear();
    hub_midi_listener(&h);
    drain();
    CHECK_EQ(nmidi, 111);
    CHECK_EQ(zone_at(0, 15, 48), nmidi);

    say("set pitchbend 12");
    CHECK_EQ(nmidi, 111);
    CHECK_EQ(zone_at(0, 15, 12), nmidi);
    say("set mpe 3");
    CHECK_EQ(zone_at(0, 3, 12), nmidi);
    CHECK_EQ(nmidi, 27);
    say("set mpe 3");                   /* nothing new: nothing said */
    CHECK_EQ(nmidi, 0);
    say("set channel 9");               /* means nothing in MPE */
    CHECK_EQ(nmidi, 0);
    say("set tune 30");
    CHECK_EQ(nmidi, 0);

    /* and off: a zone of no channels */
    say("set mpe 0");
    CHECK_EQ(nmidi, 6);
    CHECK_MIDI(0, 0xB0, 121, 0);
    CHECK_MIDI(1, 0xB0, 100, 6);
    CHECK_MIDI(2, 0xB0, 101, 0);
    CHECK_MIDI(3, 0xB0, 6, 0);
    CHECK_MIDI(4, 0xB0, 100, 127);
    CHECK_MIDI(5, 0xB0, 101, 127);
    CHECK_EQ(hub_midi_main(&h), 8);
}

static void mpe_channels(void)
{
    char want[64];
    uint8_t v, off;

    start(1);
    settle();
    say("set mpe 3");
    say("events on");
    v = notes_velocity(&h.set, 1000);
    off = notes_velocity(&h.set, 500);
    clear();

    /* three notes, a channel each: 2, 3, 4 as musicians count */
    press(0, true);
    CHECK_EQ(nmidi, 3);
    CHECK_ON(0, 1, 8192, 48, v);
    snprintf(want, sizeof want, "ev 0 0 on 1000 48 %u 2 8192 at 0,0\r\n", v);
    CHECK(!strcmp(text, want));
    press(1, true);
    press(5, true);
    CHECK_EQ(nmidi, 9);
    CHECK_ON(3, 2, 8192, 55, v);
    CHECK_ON(6, 3, 8192, 52, v);
    CHECK_EQ(h.voice[0].count + h.voice[1].count + h.voice[2].count, 3);
    CHECK_EQ(h.held[48] + h.held[55] + h.held[52], 0);  /* that count is for one channel */

    /* a note ends on its channel */
    clear();
    press(0, false);
    press(1, false);
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(0, 0x81, 48, off);
    CHECK_MIDI(1, 0x82, 55, off);
    CHECK(said("ev 0 0 off 500 48\r\n"));

    /* the same note again takes the channel it had, though another has
     * been free longer; a new note takes that one */
    clear();
    press(1, true);
    press(2, true);
    CHECK_EQ(nmidi, 6);
    CHECK_ON(0, 2, 8192, 55, v);
    CHECK_ON(3, 1, 8192, 62, v);

    /* no channel is free. Twelve to the octave needs no bend, so any
     * channel will do: the one whose note is oldest takes a second */
    clear();
    press(10, true);
    CHECK_EQ(nmidi, 3);
    CHECK_ON(0, 3, 8192, notes_note(&h.set, 0, 0, 10), v);
    CHECK_EQ(h.voice[2].count, 2);
    CHECK(said(" 4 8192 at 0,0\r\n"));
    /* each of the two ends by itself */
    clear();
    press(5, false);
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x83, 52, off);
    CHECK_EQ(h.voice[2].count, 1);
    /* now every channel has one note, and channel 3's is the oldest */
    press(5, true);
    CHECK_EQ(nmidi, 4);
    CHECK_ON(1, 2, 8192, 52, v);
    press(1, false);
    press(5, false);
    press(2, false);
    press(10, false);
    CHECK_EQ(nmidi, 8);
    CHECK_EQ(h.voice[0].count + h.voice[1].count + h.voice[2].count, 0);

    /* Two keys with one note, and a channel each: both sound. */
    CHECK_EQ(notes_note(&h.set, 0, 0, 4), 76);
    CHECK_EQ(notes_note(&h.set, 0, 0, 38), 76);
    clear();
    press(4, true);
    press(38, true);
    CHECK_EQ(nmidi, 6);
    CHECK_EQ(midi[2][1], 76);
    CHECK_EQ(midi[5][1], 76);
    CHECK(midi[2][0] != midi[5][0]);
    press(4, false);
    press(38, false);
    CHECK_EQ(nmidi, 8);
    CHECK_EQ(midi[6][0], midi[2][0] - 0x10);
    CHECK_EQ(midi[7][0], midi[5][0] - 0x10);

    /* ... and on one channel: struck again, and it sounds until the last
     * key lets go, as without MPE */
    say("set mpe 1");
    clear();
    press(4, true);
    CHECK_EQ(nmidi, 3);
    press(38, true);
    CHECK_EQ(nmidi, 7);
    CHECK_MIDI(3, 0x81, 76, 64);
    CHECK_ON(4, 1, 8192, 76, v);
    press(4, false);
    CHECK_EQ(nmidi, 7);
    press(38, false);
    CHECK_EQ(nmidi, 8);
    CHECK_MIDI(7, 0x81, 76, off);
    CHECK_EQ(h.voice[0].count, 0);

    /* a tile that goes takes its notes along */
    say("set mpe 2");
    press(0, true);
    press(1, true);
    clear();
    fake[0].alive = false;
    run(3000);
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(0, 0x81, 48, 64);
    CHECK_MIDI(1, 0x82, 55, 64);
    CHECK_EQ(h.voice[0].count + h.voice[1].count, 0);
}

static void mpe_tuning(void)
{
    char want[64];
    uint8_t v, off;

    start(1);
    settle();
    say("set base 60");
    say("set divisions 31");            /* harmonic: 10 and 18 steps */
    say("set mpe 2");
    say("events on");
    v = notes_velocity(&h.set, 1000);
    off = notes_velocity(&h.set, 500);
    clear();

    press(0, true);
    press(1, true);                     /* 18 steps: 696.8 cents, G 3.2 cents flat */
    CHECK_EQ(nmidi, 6);
    CHECK_ON(0, 1, 8192, 60, v);
    CHECK_ON(3, 2, 8192 - 6, 67, v);
    snprintf(want, sizeof want, "ev 0 1 on 1000 67 %u 3 8186 at 0,0\r\n", v);
    CHECK(said(want));

    /* A third note, and no channel has its bend: it may not share one, or
     * one of the two would be out of tune. The older note ends. */
    clear();
    press(5, true);                     /* 10 steps: 387.1 cents, E 12.9 cents flat */
    CHECK_EQ(nmidi, 4);
    CHECK_MIDI(0, 0x81, 60, 64);
    CHECK_ON(1, 1, 8192 - 22, 64, v);
    CHECK_EQ(T(0)->note[0], 0xFF);
    CHECK_EQ(h.voice[0].count, 1);
    /* its key is still down, and nothing more comes of it */
    clear();
    run(350);
    press(0, false);
    CHECK_EQ(nmidi, 0);
    CHECK(said("ev 0 0 off 500 -1\r\n"));
    press(1, false);
    press(5, false);
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(0, 0x82, 67, off);
    CHECK_MIDI(1, 0x81, 64, off);

    /* An octave apart is the same bend: those two can share. */
    say("layout fifths");               /* straight up is an octave */
    say("set mpe 1");
    clear();
    press(5, true);
    press(6, true);
    CHECK_EQ(nmidi, 6);
    CHECK_ON(0, 1, 8192 - 6, 67, v);
    CHECK_ON(3, 1, 8192 - 6, 79, v);
    CHECK_EQ(h.voice[0].count, 2);
    press(0, true);                     /* and this one takes the channel from both */
    CHECK_EQ(nmidi, 11);
    CHECK_MIDI(6, 0x81, 67, 64);
    CHECK_MIDI(7, 0x81, 79, 64);
    CHECK_ON(8, 1, 8192, 60, v);
    CHECK_EQ(h.voice[0].count, 1);
    press(5, false);
    press(6, false);
    CHECK_EQ(nmidi, 11);
    press(0, false);
    CHECK_EQ(nmidi, 12);
    CHECK_EQ(h.voice[0].count, 0);

    /* The tuning changes under a held key: its note ends as it began. */
    say("set mpe 2");
    press(5, true);
    say("set tune 40");
    say("set divisions 19");
    say("set base 30");
    CHECK_EQ(nmidi, 0);
    press(5, false);
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x81, 67, off);
    press(0, true);                     /* 30.4: note 30, 40 cents up */
    CHECK_ON(1, 2, 8192 + 68, 30, v);
    press(0, false);

    /* The pitch bend range changes: what sounds would move, so it ends;
     * and the synth is told the range. */
    press(1, true);
    say("set pitchbend 2");
    CHECK_EQ(nmidi, 1 + 6 + 2 * 7);
    CHECK_EQ(midi[0][0] & 0xF0, 0x80);
    CHECK_EQ(zone_at(1, 2, 2), nmidi);
    CHECK_EQ(T(0)->note[1], 0xFF);
    clear();
    press(0, true);
    CHECK_ON(0, 1, 8192 + 1638, 30, v); /* 40 of 200 cents */
    press(0, false);

    /* out of MPE with a key down: its note off on its channel, then no zone */
    press(0, true);
    say("set mpe 0");
    CHECK_EQ(nmidi, 7);
    CHECK_MIDI(0, 0x80 | (midi[0][0] & 0x0F), 30, 64);
    CHECK(midi[0][0] != 0x80);
    CHECK_MIDI(4, 0xB0, 6, 0);
    run(350);                           /* STATE still shows the key: nothing starts */
    CHECK_EQ(nmidi, 7);
    press(0, false);
    CHECK_EQ(nmidi, 7);
    /* and now the synth has the tuning: a note number to a step */
    press(1, true);
    CHECK_EQ(nmidi, 8);
    CHECK_MIDI(7, 0x90, 30 + h.set.step_b, v);
}

static void mpe_pressure(void)
{
    uint8_t pos[4] = {3, 200, 9, 100}, one[2] = {3, 255};
    uint8_t n3, n9, off;

    start(1);
    settle();
    say("set mpe 2");
    n3 = (uint8_t)notes_note(&h.set, 0, 0, 3);
    n9 = (uint8_t)notes_note(&h.set, 0, 0, 9);
    off = notes_velocity(&h.set, 500);
    press(3, true);
    press(9, true);
    clear();

    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    CHECK_EQ(nmidi, 0);                 /* not wanted */
    say("set aftertouch 1");
    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    /* the pressure of each note's channel: polyphonic key pressure is not for MPE */
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(0, 0xD1, 100, 0);
    CHECK_MIDI(1, 0xD2, 50, 0);
    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    CHECK_EQ(nmidi, 2);                 /* nothing new */
    up(fake[0].id, FT_POS, one, sizeof one);
    drain();
    CHECK_EQ(nmidi, 3);
    CHECK_MIDI(2, 0xD1, 127, 0);

    /* none of it is left when the note ends, or for the next note there */
    clear();
    press(3, false);
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(0, 0xD1, 0, 0);
    CHECK_MIDI(1, 0x81, n3, off);
    up(fake[0].id, FT_POS, one, sizeof one);
    drain();
    CHECK_EQ(nmidi, 2);                 /* the key is not on */
    press(9, false);
    CHECK_EQ(nmidi, 4);
    CHECK_MIDI(2, 0xD2, 0, 0);
    CHECK_MIDI(3, 0x82, n9, off);

    /* Two notes on one channel: the pressure is the newer one's key's. */
    say("set mpe 1");
    press(3, true);
    press(9, true);
    clear();
    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0xD1, 50, 0);
    press(9, false);
    CHECK_EQ(nmidi, 3);
    CHECK_MIDI(1, 0xD1, 0, 0);
    CHECK_MIDI(2, 0x81, n9, off);
    up(fake[0].id, FT_POS, pos, sizeof pos);
    drain();
    CHECK_EQ(nmidi, 3);                 /* and nobody's after that */
    press(3, false);
    CHECK_EQ(nmidi, 4);
    CHECK_MIDI(3, 0x81, n3, off);

    /* A channel that is taken away has its pressure taken first. */
    say("set divisions 31");
    press(0, true);
    one[0] = 0;
    up(fake[0].id, FT_POS, one, sizeof one);
    drain();
    CHECK_EQ(h.voice[0].press, 127);
    clear();
    press(1, true);
    CHECK_EQ(nmidi, 5);
    CHECK_MIDI(0, 0xD1, 0, 0);
    CHECK_MIDI(1, 0x81, 48, 64);
    CHECK_EQ(midi[4][0], 0x91);
    press(0, false);
    press(1, false);

    /* Depths counted from the top of a key's travel (`posmode 2`): no
     * pressure down to where `atfrom` says. */
    say("set divisions 12");
    say("set atfrom 153");
    press(3, true);
    clear();
    one[0] = 3;
    one[1] = 153;
    up(fake[0].id, FT_POS, one, sizeof one);
    drain();
    CHECK_EQ(nmidi, 0);
    one[1] = 204;
    up(fake[0].id, FT_POS, one, sizeof one);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0xD1, 64, 0);
    /* and without MPE the same curve */
    say("set mpe 0");
    press(3, false);
    press(3, true);
    clear();
    up(fake[0].id, FT_POS, one, sizeof one);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0xA0, n3, 64);
}

static void mpe_panic(void)
{
    start(1);
    settle();
    say("set mpe 2");
    press(0, true);
    press(1, true);
    press(5, true);                     /* shares a channel */
    h.voice[1].count = 7;               /* a count that is off is put right */

    say("panic");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(nmidi, 3 + 1 + 6 + 2 * 7);
    CHECK_MIDI(0, 0x81, 48, 64);
    CHECK_MIDI(1, 0x82, 55, 64);
    CHECK_MIDI(2, 0x81, 52, 64);
    CHECK_MIDI(3, 0xB0, 123, 0);        /* on the master channel, for the zone */
    CHECK_EQ(zone_at(4, 2, 48), nmidi); /* and the zone again, for a synth started since */
    CHECK_EQ(h.voice[0].count + h.voice[1].count, 0);
    run(350);
    CHECK_EQ(nmidi, 3 + 1 + 6 + 2 * 7);
    press(0, false);
    press(0, true);
    CHECK_EQ(nmidi, 24 + 3);
}

/* ---------------------------------------------------------------- console --- */

static void console_basics(void)
{
    char want[160];

    start(3);
    cable(0, PORT_W, 1, PORT_E);
    fake[1].flags = INFO_CALIBRATED | INFO_RAW;
    fake[1].parent = PORT_E;
    fake[1].hops = 1;
    settle();

    say("help");
    CHECK(said("tiles | grid | info <tile>"));
    CHECK(said("bridge <baud>"));
    CHECK(ends("ok"));

    say("version");
    snprintf(want, sizeof want, "piano hub, firmware 0003, protocol 1, id %08x\r\nok\r\n",
             (unsigned)h.node.id);
    CHECK(!strcmp(text, want));

    say("frobnicate");
    CHECK(!strcmp(text, "error: no such command (try help)\r\n"));

    /* an empty line says nothing; neither do spaces */
    say("");
    CHECK_EQ(ntext, 0);
    say("   ");
    CHECK_EQ(ntext, 0);

    /* CR LF is one line end, not two commands */
    clear();
    hub_console_rx(&h, (const uint8_t *)"version\r\n", 9, now);
    drain();
    CHECK_EQ(times_said("piano hub"), 1);
    CHECK_EQ(times_said("ok"), 1);

    /* backspace and delete */
    say("versiox\bn");
    CHECK(said("piano hub"));
    say("x\x7f\x7f\x7fversion");
    CHECK(said("piano hub"));

    /* extra spaces */
    say("  get    base  ");
    CHECK(!strcmp(text, "base = 48\r\nok\r\n"));

    /* the longest line, and one longer */
    char line[HUB_LINE_MAX + 2];
    memset(line, 'a', sizeof line);
    line[HUB_LINE_MAX] = 0;
    say(line);
    CHECK(said("no such command"));
    line[HUB_LINE_MAX] = 'a';
    line[HUB_LINE_MAX + 1] = 0;
    say(line);
    CHECK(!strcmp(text, "error: line too long\r\n"));
    say("version");             /* and the next line is a fresh one */
    CHECK(said("piano hub"));

    /* characters that are not text are dropped */
    say("ver\x01sion\t");
    CHECK(said("piano hub"));

    say("tiles");
    snprintf(want, sizeof want, "0 %08x at 1,0 parent E hops 0 fw 0003\r\n", (unsigned)fake[0].id);
    CHECK(said(want));
    snprintf(want, sizeof want, "1 %08x at 0,0 parent E hops 1 fw 0003 calibrated raw\r\n",
             (unsigned)fake[1].id);
    CHECK(said(want));
    snprintf(want, sizeof want, "2 %08x unplaced parent - fw 0003\r\n", (unsigned)fake[2].id);
    CHECK(said(want));
    CHECK(ends("ok"));
    CHECK(said("3 tiles\r\n"));

    say("grid");
    CHECK(!strcmp(text, "hub on tile 0\r\n2 x 1\r\n  1  0\r\nunplaced: 2\r\n"
                        "slow: the hub to tile 0 port E, 1 Mbaud: tile 0 offers no more\r\nok\r\n"));

    note(0, 3, true, 1000);
    say("info 0");
    snprintf(want, sizeof want, "tile 0 id %08x at 1,0\r\n", (unsigned)fake[0].id);
    CHECK(said(want));
    CHECK(said(" ms ago, 1 keys down\r\n"));
    CHECK(said("keys down: 0000000008\r\n"));
    CHECK(said("firmware 0003, 8 x 5 keys, not calibrated\r\n"));
    CHECK(said("to the hub: port E, 0 tiles between\r\n"));
    CHECK(said("W: tile 1 port E\r\nN: nobody\r\nE: the hub\r\nS: nobody\r\n"));
    CHECK(said("up 12 s, 3 bad frames, 4 frames dropped from a full queue\r\nok\r\n"));

    /* a tile by its place, and by its ID */
    say("info 0,0");
    CHECK(said("tile 1 id "));
    CHECK(said("8 x 5 keys, calibrated raw\r\n"));
    CHECK(said("E: tile 0 port W\r\n"));
    snprintf(want, sizeof want, "info %08x", (unsigned)fake[2].id);
    say(want);
    CHECK(said("tile 2 id "));
    CHECK(said("unplaced\r\n"));
    CHECK(said("no way to the hub\r\n"));

    say("info");
    CHECK(!strcmp(text, "error: usage: info <tile>\r\n"));
    say("info 7");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    say("info 5,5");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    say("info -1");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    say("info 99999999999");
    CHECK(!strcmp(text, "error: no such tile\r\n"));

    say("stats");
    CHECK(said("notes: 0 late, 0 lost, 0 started and 0 stopped by STATE\r\n"));
    CHECK(ends("ok"));

    /* a tile with no INFO yet */
    start(1);
    send_state(0);
    say("tiles");
    CHECK(said("unplaced (no info yet)\r\n1 tile\r\nok\r\n"));
    say("info 0");
    CHECK(said("no info yet\r\nok\r\n"));

    /* the hub says nothing unless asked: three seconds of playing */
    start(2);
    cable(0, PORT_N, 1, PORT_S);
    settle();
    for (int i = 0; i < 30; i++) {
        note(i & 1, (uint8_t)i, true, 1000);
        run(50);
        note(i & 1, (uint8_t)i, false, 1000);
        run(50);
    }
    uint8_t log[5] = {'h', 'e', 'l', 'l', 'o'};
    up(fake[0].id, FT_LOG, log, sizeof log);
    drain();
    CHECK_EQ(ntext, 0);
    CHECK_EQ(nmidi, 60);
}

/* What the hub knows and says about the cables' rates. */
static void rates(void)
{
    const uint8_t at4 = RATE_4M << 2;
    const link_t *l = &h.node.port[0].link;

    /* tile 2 - tile 1 - tile 0 - hub. Tile 2 has an old program. */
    start(3);
    cable(0, PORT_W, 1, PORT_E);
    cable(1, PORT_W, 2, PORT_E);
    fake[1].parent = fake[2].parent = PORT_E;
    fake[1].hops = 1;
    fake[2].hops = 2;
    fake[0].old = fake[1].old = false;
    settle();
    CHECK(T(0)->have_rates && T(1)->have_rates && !T(2)->have_rates);
    CHECK_EQ(hub_rate(&h), RATE_1M);

    /* The tile on the cable asks for more: the hub says GO, waits to be
     * called at the new rate, answers, and is told that it was heard. */
    fake[0].hello_flags = RATE_4M | HELLO_ASK;
    send_hello(0);
    drain();
    CHECK_EQ(hub_rate(&h), RATE_4M);
    CHECK(link_holds(l));
    fake[0].hello_flags = at4 | RATE_4M | HELLO_ASK;
    send_hello(0);
    drain();
    CHECK(link_holds(l));
    fake[0].hello_flags = at4 | RATE_4M;
    send_hello(0);
    drain();
    CHECK(!link_holds(l));
    CHECK_EQ(hub_rate(&h), RATE_4M);

    /* 0 to 1: tried four times. 1 to 2: tile 2 offers no more. */
    fake[0].rates = RATE_4M << (2 * PORT_E);
    fake[0].slow = SLOW_GAVE_UP << (2 * PORT_W);
    fake[1].slow = (SLOW_GAVE_UP << (2 * PORT_E)) | (SLOW_NBR << (2 * PORT_W));
    for (int i = 0; i < 3; i++)
        send_info(i);
    run(3);

    say("stats");
    CHECK(said("cable: 0 bad frames, 0 dropped from a full queue, 4 Mbaud\r\n"));
    say("info 0");
    CHECK(said("W: tile 1 port E, 1 Mbaud: 4 tries at more failed\r\nN: nobody\r\n"
               "E: the hub, 4 Mbaud\r\nS: nobody\r\n"));
    say("info 1");
    CHECK(said("W: tile 2 port E, 1 Mbaud: tile 2 offers no more\r\nN: nobody\r\n"
               "E: tile 0 port W, 1 Mbaud: 4 tries at more failed\r\nS: nobody\r\n"));
    say("info 2");
    CHECK(said("W: nobody\r\nN: nobody\r\nE: tile 1 port W\r\nS: nobody\r\n"));
    say("tiles");
    CHECK(said(" parent E hops 0 fw 0003 W at 1 Mbaud\r\n"));
    CHECK(said(" parent E hops 1 fw 0003 W at 1 Mbaud E at 1 Mbaud\r\n"));
    CHECK(said(" parent E hops 2 fw 0003\r\n"));
    /* each cable once; of two ends that say the same, one speaks */
    say("grid");
    CHECK_EQ(times_said("slow: "), 2);
    CHECK(said("slow: tile 0 port W to tile 1 port E, 1 Mbaud: 4 tries at more failed\r\n"));
    CHECK(said("slow: tile 1 port W to tile 2 port E, 1 Mbaud: tile 2 offers no more\r\n"));

    /* ... and of two that do not, the one that knows more */
    fake[0].slow = SLOW_NBR << (2 * PORT_W);
    fake[1].slow = SLOW_RETRY << (2 * PORT_E);
    fake[1].rates = RATE_4M << (2 * PORT_W);
    send_info(0);
    send_info(1);
    run(3);
    say("grid");
    CHECK_EQ(times_said("slow: "), 1);
    CHECK(said("slow: tile 1 port E to tile 0 port W, 1 Mbaud: a try at more failed, "
               "the next is to come\r\n"));

    /* The hub's own cable. It says GO, and nobody calls. */
    start(1);
    fake[0].old = false;
    settle();
    fake[0].hello_flags = RATE_4M | HELLO_ASK;
    send_hello(0);
    fake[0].hello_flags = RATE_4M;
    drain();
    CHECK_EQ(hub_rate(&h), RATE_4M);
    run(RATE_TRY_MS + 2);
    CHECK_EQ(hub_rate(&h), RATE_1M);
    CHECK(l->up);
    say("stats");
    CHECK(said("from a full queue, 1 Mbaud: a try at more failed, the next is to come\r\n"));
    say("grid");
    CHECK(said("  0\r\nslow: the hub to tile 0 port E, 1 Mbaud: a try at more failed, "
               "the next is to come\r\nok\r\n"));
    /* the tile knows more */
    fake[0].slow = SLOW_GAVE_UP << (2 * PORT_E);
    send_info(0);
    run(3);
    say("grid");
    CHECK(said("  0\r\nslow: tile 0 port E to the hub, 1 Mbaud: 4 tries at more failed\r\nok\r\n"));
}

static void settings(void)
{
    start(1);
    settle();

    say("get");
    CHECK(!strcmp(text, "base = 48\r\nstepa = 4\r\nstepb = 7\r\ndivisions = 12\r\n"
                        "period = 1200\r\ntune = 0\r\nchannel = 1\r\nmpe = 0\r\n"
                        "pitchbend = 48\r\nvel1 = 100\r\nvel127 = 12000\r\nbend = 0\r\n"
                        "aftertouch = 0\r\natfrom = 0\r\npd = 15\r\nplain = 0\r\nok\r\n"));
    say("set base 60");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.set.base, 60);
    say("set base -500");
    CHECK_EQ(h.set.base, -500);
    say("get base");
    CHECK(!strcmp(text, "base = -500\r\nok\r\n"));
    say("set base 501");
    CHECK(!strcmp(text, "error: out of range\r\n"));
    CHECK_EQ(h.set.base, -500);
    say("set base");
    CHECK(!strcmp(text, "error: usage: set <name> <number>\r\n"));
    say("set base 1x");
    CHECK(said("usage"));
    say("set base -");
    CHECK(said("usage"));
    say("set nosuch 1");
    CHECK(!strcmp(text, "error: no such setting\r\n"));
    say("get nosuch");
    CHECK(!strcmp(text, "error: no such setting\r\n"));

    say("set channel 16");
    CHECK_EQ(h.set.channel, 15);
    say("get channel");
    CHECK(said("channel = 16"));
    say("set channel 0");
    CHECK(said("out of range"));
    say("set channel 17");
    CHECK(said("out of range"));

    say("set vel127 50");
    CHECK(!strcmp(text, "error: vel127 has to be above vel1\r\n"));
    CHECK_EQ(h.set.vel127, 12000);
    say("set vel1 12000");
    CHECK(said("vel127 has to be above vel1"));
    say("set vel1 300");
    CHECK_EQ(h.set.vel1, 300);
    say("set bend -100");
    CHECK_EQ(h.set.bend, -100);
    say("set bend 101");
    CHECK(said("out of range"));
    say("set aftertouch 1");
    CHECK_EQ(h.set.aftertouch, 1);
    say("set aftertouch 2");
    CHECK(said("out of range"));
    say("set stepa -1200");
    CHECK_EQ(h.set.step_a, -1200);
    say("set stepb 1201");
    CHECK(said("out of range"));
    say("set tune -100");
    CHECK_EQ(h.set.tune, -100);
    say("set tune 101");
    CHECK(said("out of range"));
    say("set atfrom 153");
    CHECK_EQ(h.set.at_from, 153);
    say("set atfrom 255");
    CHECK(said("out of range"));
    say("set pitchbend 0");
    CHECK(said("out of range"));
    say("set pitchbend 97");
    CHECK(said("out of range"));
    say("set pitchbend 2");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.set.pitch_range, 2);
    CHECK_EQ(nmidi, 0);                 /* no zone: nobody to tell */
    say("set mpe 16");
    CHECK(said("out of range"));

    /* the charger: 20 V is more than the board takes */
    say("set pd 9");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.set.pd_volts, 9);
    CHECK_EQ(h.power.pd_set, 9);
    say("set pd 7");
    CHECK(!strcmp(text, "error: pd is 5, 9, 12 or 15\r\n"));
    say("set pd 20");
    CHECK(said("out of range"));
    CHECK_EQ(h.set.pd_volts, 9);
    CHECK_EQ(h.power.pd_set, 9);
    /* ... and what a supply that says nothing is trusted with */
    CHECK_EQ(h.power.plain_ma, 0);              /* not set: with nothing */
    say("set plain 2000");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.set.plain_ma, 2000);
    CHECK_EQ(h.power.plain_ma, 2000);
    say("set plain -1");
    CHECK(said("out of range"));
    say("set plain 5001");
    CHECK(said("out of range"));
    CHECK_EQ(h.set.plain_ma, 2000);
    CHECK_EQ(h.power.plain_ma, 2000);
    say("set plain 5000");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.set.plain_ma, PWR_PLAIN_MAX_MA);
    CHECK_EQ(h.power.plain_ma, 5000);
    say("set plain 100");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.power.plain_ma, 100);
    say("set plain 3000");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.power.plain_ma, 3000);
    say("set plain 0");                         /* and not set again */
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.set.plain_ma, 0);
    CHECK_EQ(h.power.plain_ma, 0);

    /* layouts */
    start(1);
    settle();
    say("layout");
    CHECK(!strcmp(text, "harmonic 4 7\r\nok\r\n"));
    say("layout janko");
    CHECK_EQ(h.set.step_a, 1);
    CHECK_EQ(h.set.step_b, 2);
    say("layout");
    CHECK(said("janko 1 2"));
    say("layout fifths");
    CHECK_EQ(h.set.step_a, 7);
    CHECK_EQ(h.set.step_b, 12);
    say("layout custom 3 -5");
    CHECK_EQ(h.set.step_a, 3);
    CHECK_EQ(h.set.step_b, -5);
    say("layout");
    CHECK(said("custom 3 -5"));
    say("layout custom 1201 1");
    CHECK(said("out of range"));
    say("layout custom -1200 1200");
    CHECK_EQ(h.set.step_a, -1200);
    CHECK_EQ(h.set.step_b, 1200);
    say("layout custom 3");
    CHECK(said("usage: layout custom <a> <b>"));
    say("layout nosuch");
    CHECK(!strcmp(text, "error: no such layout\r\n"));
    say("layout harmonic");
    say("set stepa 4");
    say("layout");
    CHECK(said("harmonic 4 7"));

    /* another tuning: a layout with a name is that layout there too, and
     * `set` says what it has become */
    say("set divisions 31");
    CHECK(!strcmp(text, "harmonic 10 18\r\nok\r\n"));
    CHECK_EQ(h.set.divisions, 31);
    CHECK_EQ(h.set.step_a, 10);
    CHECK_EQ(h.set.step_b, 18);
    say("layout janko");
    say("layout");
    CHECK(said("janko 3 5"));
    say("layout wicki");
    CHECK_EQ(h.set.step_a, 18);
    CHECK_EQ(h.set.step_b, 5);
    say("layout bosanquet");
    CHECK_EQ(h.set.step_a, 3);
    CHECK_EQ(h.set.step_b, 5);
    say("set divisions 53");
    CHECK(!strcmp(text, "janko 4 9\r\nok\r\n"));
    say("layout fifths");
    CHECK_EQ(h.set.step_a, 31);
    CHECK_EQ(h.set.step_b, 53);
    say("set period 2400");             /* 53 steps to two octaves: a fifth is 16 of them */
    CHECK(!strcmp(text, "fifths 16 27\r\nok\r\n"));
    CHECK_EQ(h.set.period, 2400);
    say("set period 1200");
    say("layout custom 3 -5");          /* one without a name stays as it is */
    say("set divisions 19");
    CHECK(!strcmp(text, "custom 3 -5\r\nok\r\n"));
    say("set divisions 12");
    say("layout harmonic");
    /* a step is a cent or more */
    say("set divisions 1201");
    CHECK(said("out of range"));
    say("set divisions 1200");
    CHECK(!strcmp(text, "harmonic 386 702\r\nok\r\n"));
    say("set period 1199");
    CHECK(!strcmp(text, "error: a step of the tuning is a cent or more: divisions cannot be "
                        "above period\r\n"));
    CHECK_EQ(h.set.period, 1200);
    CHECK_EQ(h.set.step_b, 702);
    say("set period 4800");
    CHECK(!strcmp(text, "harmonic 97 175\r\nok\r\n"));
    say("set period 4801");
    CHECK(said("out of range"));
    say("set period 99");
    CHECK(said("out of range"));
    say("set divisions 12");
    say("set period 1200");
    CHECK(!strcmp(text, "harmonic 4 7\r\nok\r\n"));

    /* A key is held while the base changes: its note off is for the note
     * that was started. */
    note(0, 0, true, 1000);
    say("set base 60");
    CHECK_EQ(nmidi, 0);
    note(0, 0, false, 1000);
    drain();
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x80, 48, notes_velocity(&h.set, 1000));
    note(0, 0, true, 1000);
    drain();
    CHECK_MIDI(1, 0x90, 60, notes_velocity(&h.set, 1000));
    note(0, 0, false, 1000);

    /* A key is held while the channel changes: the note stops on the old
     * channel and does not start by itself on the new one. */
    note(0, 2, true, 1000);
    say("set channel 3");
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0x80, 60 + 14, 64);
    CHECK_EQ(h.held[74], 0);
    run(350);                   /* three STATEs that still show the key down */
    CHECK_EQ(nmidi, 1);
    CHECK_EQ(h.stats.healed_on, 0);
    note(0, 2, false, 1000);
    drain();
    CHECK_EQ(nmidi, 1);
    note(0, 2, true, 1000);
    drain();
    CHECK_EQ(nmidi, 2);
    CHECK_MIDI(1, 0x92, 74, notes_velocity(&h.set, 1000));

    /* panic: every note off, and the controller that says so */
    note(0, 9, true, 1000);
    say("panic");
    CHECK_EQ(nmidi, 3);
    CHECK_MIDI(0, 0x82, 74, 64);
    CHECK_MIDI(1, 0x82, notes_note(&h.set, 0, 0, 9), 64);
    CHECK_MIDI(2, 0xB2, 123, 0);
    CHECK(!strcmp(text, "ok\r\n"));
    run(350);
    CHECK_EQ(nmidi, 3);
    say("panic");
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0xB2, 123, 0);
}

/* --------------------------------------------------------------- commands --- */

static void commands(void)
{
    start(3);
    settle();

    /* one command to every tile, one after another */
    say("tset all lo 200");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 3);
    for (int i = 0; i < 3 && i < ncmds; i++) {
        CHECK_EQ(cmds[i].target, fake[i].id);
        CHECK_EQ(cmds[i].op, OP_SET);
        CHECK_EQ(cmds[i].arg_len, 5);
        CHECK_EQ(cmds[i].arg[0], PARAM_LO);
        CHECK_EQ(get32(cmds[i].arg + 1), 200);
        CHECK_EQ(fake[i].runs, 1);
    }
    CHECK(cmds[0].counter != cmds[1].counter && cmds[1].counter != cmds[2].counter);

    /* a negative value */
    say("tset 1 swing -600");
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[1].id);
    CHECK_EQ(cmds[0].arg[0], PARAM_SWING);
    CHECK_EQ((int32_t)get32(cmds[0].arg + 1), -600);

    /* the tile misses the command twice: three copies 100 ms apart, the
     * same counter, run once */
    fake[0].deaf = 2;
    fake[0].runs = 0;
    say("tset 0 hi 700");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 3);
    CHECK_EQ(cmds[1].at - cmds[0].at, CMD_RETRY_MS);
    CHECK_EQ(cmds[2].at - cmds[1].at, CMD_RETRY_MS);
    CHECK(cmds[0].counter == cmds[1].counter && cmds[1].counter == cmds[2].counter);
    CHECK_EQ(fake[0].runs, 1);

    /* the reply gets lost: the repeat is answered and not run again */
    fake[0].mute = 1;
    fake[0].runs = 0;
    say("tset 0 hi 650");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 2);
    CHECK_EQ(fake[0].heard, 6);
    CHECK_EQ(fake[0].runs, 1);

    /* nobody answers: five copies, then the hub gives up and says so */
    fake[0].deaf = 1000;
    uint32_t t0 = now;
    say("tset 0 hi 600");
    CHECK(!strcmp(text, "tile 0: no answer\r\nerror: 1 failed\r\n"));
    CHECK_EQ(ncmds, CMD_TRIES);
    CHECK_EQ(cmds[CMD_TRIES - 1].at - cmds[0].at, (CMD_TRIES - 1) * CMD_RETRY_MS);
    CHECK_NEAR(now - t0, CMD_TRIES * CMD_RETRY_MS, 3);
    CHECK_EQ(h.stats.no_answer, 1);

    /* with all: the others still get theirs */
    fake[1].runs = fake[2].runs = 0;
    say("tset all release 400");
    CHECK(!strcmp(text, "tile 0: no answer\r\nerror: 1 failed\r\n"));
    CHECK_EQ(fake[1].runs, 1);
    CHECK_EQ(fake[2].runs, 1);
    fake[0].deaf = 0;

    /* reading a parameter */
    say("tget 0 hi");
    CHECK(!strcmp(text, "tile 0: hi = 102\r\nok\r\n"));
    CHECK_EQ(cmds[0].op, OP_GET);
    CHECK_EQ(cmds[0].arg_len, 1);
    CHECK_EQ(cmds[0].arg[0], PARAM_HI);
    say("tget all swing");
    CHECK(!strcmp(text, "tile 0: swing = 108\r\ntile 1: swing = 108\r\ntile 2: swing = 108\r\nok\r\n"));

    /* a tile that says no */
    fake[1].status = ST_BAD_ARG;
    say("tset 1 lo 5");
    CHECK(!strcmp(text, "tile 1: value not allowed\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_UNKNOWN;
    say("tset 1 lo 5");
    CHECK(said("tile 1: does not know that"));
    fake[1].status = ST_FAILED;
    say("save 1");
    CHECK(said("tile 1: failed"));
    fake[1].status = ST_BUSY;
    say("save 1");
    CHECK(said("tile 1: busy"));
    fake[1].status = 77;
    say("ping 1");
    CHECK(said("tile 1: odd reply"));
    fake[1].status = ST_OK;

    /* calibration */
    say("cal start");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 3);
    CHECK_EQ(cmds[0].op, OP_CAL);
    CHECK_EQ(cmds[0].arg[0], CAL_START);
    say("cal stop");
    CHECK(!strcmp(text, "tile 0: 37 of 40 keys measured\r\ntile 1: 37 of 40 keys measured\r\n"
                        "tile 2: 37 of 40 keys measured\r\nok\r\n"));
    CHECK_EQ(cmds[0].arg[0], CAL_STOP);
    say("cal forget 2");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[2].id);
    CHECK_EQ(cmds[0].arg[0], CAL_FORGET);
    say("cal");
    CHECK(said("usage: cal start|stop|forget [tile|all]"));
    say("cal maybe");
    CHECK(said("usage"));

    /* ping */
    say("ping");
    CHECK_EQ(times_said(" ms\r\n"), 3);
    CHECK(said("tile 2: "));
    CHECK(ends("ok"));
    CHECK_EQ(cmds[0].op, OP_PING);
    CHECK_EQ(cmds[0].arg_len, 0);
    say("ping 1");
    CHECK_EQ(times_said(" ms\r\n"), 1);

    /* things that cannot be asked */
    say("tset 9 lo 1");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    say("tset 0 nosuch 1");
    CHECK(!strcmp(text, "error: no such parameter\r\n"));
    say("tget 0 nosuch");
    CHECK(!strcmp(text, "error: no such parameter\r\n"));
    say("tset 0 lo");
    CHECK(said("usage: tset <tile|all> <name> <number>"));
    say("tget 0");
    CHECK(said("usage: tget <tile|all> <name>"));
    CHECK_EQ(ncmds, 0);

    /* While a command is out, typing waits: the caller keeps the rest. */
    const char *two = "ping 0\nversion\n";
    clear();
    size_t took = hub_console_rx(&h, (const uint8_t *)two, strlen(two), now);
    CHECK_EQ(took, 7);
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)two + took, strlen(two) - took, now), 0);
    wait_done();
    CHECK(said("tile 0: "));
    CHECK(!said("piano hub"));
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)two + took, strlen(two) - took, now),
             strlen(two) - took);
    drain();
    CHECK(said("piano hub"));

    /* a tile that goes away while its command is out */
    fake[2].alive = false;
    run(TILE_FORGET_MS - 300);
    type("ping all");
    run(600);
    wait_done();
    CHECK(said("tile 0: "));
    CHECK(said("tile 1: "));
    CHECK(said(": gone\r\n") || said("tile 2: no answer\r\n"));
    CHECK(ends("error: 1 failed"));

    /* no tiles at all */
    start(0);
    say("ping");
    CHECK(!strcmp(text, "error: no tiles\r\n"));
    say("cal start");
    CHECK(!strcmp(text, "error: no tiles\r\n"));
    say("ping 0");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
}

/* The counter of a new command is never the one the tile saw last. */
static void counters(void)
{
    start(2);
    settle();

    for (int i = 0; i < 600; i++)
        say("ping 0");
    CHECK_EQ(fake[0].runs, 600);
    CHECK_EQ(fake[0].heard, 600);

    /* 255 commands to somebody else in between: the counter has come round */
    fake[0].runs = 0;
    say("ping 0");
    uint8_t first = cmds[0].counter;
    for (int i = 0; i < 255; i++)
        say("ping 1");
    say("ping 0");
    CHECK(cmds[0].counter != first);
    CHECK_EQ(fake[0].runs, 2);

    /* the same for the commands that go to everybody */
    say("adc off");
    first = cmds[0].counter;
    for (int i = 0; i < 255; i++)
        say("ping 1");
    say("adc off");
    CHECK(cmds[0].counter != first);
    CHECK_EQ(fake[0].bcast_runs, 2);
    CHECK_EQ(fake[1].bcast_runs, 2);
}

static void broadcast(void)
{
    start(3);
    settle();

    /* three copies, 5 ms apart, one counter; every tile runs it once */
    say("reboot all");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, BCAST_REPEATS);
    for (int i = 0; i < BCAST_REPEATS && i < ncmds; i++) {
        CHECK_EQ(cmds[i].target, ID_ALL);
        CHECK_EQ(cmds[i].op, OP_REBOOT);
        CHECK_EQ(cmds[i].arg_len, 0);
        CHECK_EQ(cmds[i].counter, cmds[0].counter);
        if (i)
            CHECK_EQ(cmds[i].at - cmds[i - 1].at, BCAST_GAP_MS);
    }
    for (int i = 0; i < 3; i++)
        CHECK_EQ(fake[i].bcast_runs, 1);
    CHECK_EQ(fake[0].runs, 0);
    uint8_t before = cmds[0].counter;

    /* quiet: the tiles are told, and the hub keeps quiet itself */
    say("quiet 300");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, BCAST_REPEATS);
    CHECK_EQ(cmds[0].op, OP_QUIET);
    CHECK_EQ(cmds[0].arg_len, 2);
    CHECK_EQ(get16(cmds[0].arg), 300);
    CHECK(cmds[0].counter != before);
    CHECK_EQ(fake[1].bcast_runs, 2);
    /* the hub's own quiet starts no later than any tile's */
    uint32_t from = h.node.quiet_from, until = h.node.quiet_until;
    CHECK_EQ(until - from, 300);
    CHECK(from >= cmds[0].at && from <= cmds[0].at + QUIET_LEAD_MS);
    CHECK(from >= cmds[BCAST_REPEATS - 1].at);  /* every copy is out by then */

    say("ping 0");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));
    say("reboot all");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));
    say("adc off");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));
    say("quiet 5");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));

    CHECK(now < from);
    while (now < from)
        step();
    clear();
    while (now < until - 1)
        step();
    CHECK_EQ(frames, 0);        /* not a beacon, not a hello */
    run(120);
    CHECK(beacons >= 1 && beacons <= 3);
    say("ping 0");
    CHECK(ends("ok"));

    say("quiet");
    CHECK(said("usage: quiet <ms>, 1 to 65535"));
    say("quiet 0");
    CHECK(said("usage"));
    say("quiet 65536");
    CHECK(said("usage"));
    say("reboot");
    CHECK(said("usage: reboot hub|all|<tile>"));

    /* one tile only */
    say("reboot 1");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[1].id);
    CHECK_EQ(cmds[0].op, OP_REBOOT);
}

/* ------------------------------------------------------- flash and restart --- */

static void save(void)
{
    uint8_t image[STORE_HUB_LEN];
    hub_settings_t s;
    hub_t h2;

    start(2);
    settle();
    say("set base 36");
    say("layout janko");
    say("set channel 4");
    say("set vel1 200");
    say("set vel127 9000");
    say("set bend -30");
    say("set aftertouch 1");
    say("set pd 12");
    say("set divisions 31");
    say("set period 1902");
    say("set tune -40");
    say("set mpe 7");
    say("set pitchbend 24");
    say("set atfrom 153");
    say("set plain 900");

    /* the hub's own settings */
    type("save");
    run(3);
    CHECK_EQ(acts, HUB_ACT_SAVE);
    CHECK_EQ(ntext, 0);         /* not done yet */
    CHECK_EQ(ncmds, 0);
    hub_save_image(&h, image);
    CHECK(store_hub_unpack(image, sizeof image, &s));
    CHECK(!memcmp(&s, &h.set, sizeof s));
    CHECK_EQ(s.base, 36);
    CHECK_EQ(s.step_a, 5);      /* janko, in that tuning */
    CHECK_EQ(s.channel, 3);
    CHECK_EQ(s.pd_volts, 12);
    CHECK_EQ(s.divisions, 31);
    CHECK_EQ(s.period, 1902);
    CHECK_EQ(s.tune, -40);
    CHECK_EQ(s.mpe, 7);
    CHECK_EQ(s.pitch_range, 24);
    CHECK_EQ(s.at_from, 153);
    CHECK_EQ(s.plain_ma, 900);
    run(500);
    CHECK_EQ(ntext, 0);
    hub_save_done(&h, true);
    run(2);
    CHECK(!strcmp(text, "ok\r\n"));

    /* a hub that starts with that record has those settings */
    hub_init(&h2, UID, image, sizeof image, 5);
    CHECK(!memcmp(&h2.set, &h.set, sizeof s));
    CHECK_EQ(h2.power.pd_set, 12);
    CHECK_EQ(h2.power.plain_ma, 900);
    /* ... with a damaged one, or none, the defaults */
    image[9] ^= 1;
    hub_init(&h2, UID, image, sizeof image, 5);
    settings_default(&s);
    CHECK(!memcmp(&h2.set, &s, sizeof s));
    hub_init(&h2, UID, image, 3, 5);
    CHECK(!memcmp(&h2.set, &s, sizeof s));
    hub_init(&h2, UID, NULL, 0, 5);
    CHECK(!memcmp(&h2.set, &s, sizeof s));
    /* ... and with a whole record of values it cannot use, the defaults too */
    hub_settings_t bad = h.set;
    bad.pd_volts = 20;
    store_hub_pack(&bad, image);
    hub_init(&h2, UID, image, sizeof image, 5);
    CHECK(!memcmp(&h2.set, &s, sizeof s));
    /* ... and with one an earlier program saved: its `plain` may be a 500
     * that nobody set, and a silent supply on PWR is not to be used for it */
    bad = s;
    bad.plain_ma = 500;
    store_hub_pack(&bad, image);
    hub_init(&h2, UID, image, sizeof image, 5);
    CHECK_EQ(h2.power.plain_ma, 500);
    put16(image + 4, STORE_HUB_VERSION - 1);
    put32(image + STORE_HUB_LEN - 4, crc32_ieee(image, STORE_HUB_LEN - 4));
    hub_init(&h2, UID, image, sizeof image, 5);
    CHECK(!memcmp(&h2.set, &s, sizeof s));
    CHECK_EQ(h2.power.plain_ma, 0);

    /* the flash fails */
    type("save hub");
    run(3);
    CHECK_EQ(acts, HUB_ACT_SAVE);
    hub_save_done(&h, false);
    run(2);
    CHECK(!strcmp(text, "hub: flash failed\r\nerror: 1 failed\r\n"));

    /* the port never says how it went */
    type("save");
    run(1999);
    CHECK_EQ(ntext, 0);
    run(5);
    CHECK(!strcmp(text, "hub: flash failed\r\nerror: 1 failed\r\n"));
    hub_save_done(&h, true);    /* too late: nothing waits for it */
    run(5);
    CHECK(!strcmp(text, "hub: flash failed\r\nerror: 1 failed\r\n"));

    /* everything: the tiles first, then the hub */
    type("save all");
    run(10);
    CHECK_EQ(ncmds, 2);
    CHECK_EQ(cmds[0].op, OP_SAVE);
    CHECK_EQ(cmds[0].target, fake[0].id);
    CHECK_EQ(cmds[1].target, fake[1].id);
    CHECK_EQ(acts, HUB_ACT_SAVE);
    CHECK(act_at >= cmds[1].at);
    CHECK_EQ(ntext, 0);
    hub_save_done(&h, true);
    run(2);
    CHECK(!strcmp(text, "ok\r\n"));

    /* a tile that cannot: the hub still saves its own, and says what failed */
    fake[1].status = ST_FAILED;
    type("save all");
    run(10);
    hub_save_done(&h, true);
    run(2);
    CHECK(!strcmp(text, "tile 1: failed\r\nerror: 1 failed\r\n"));
    CHECK_EQ(acts, HUB_ACT_SAVE);
    fake[1].status = ST_OK;

    /* one tile: the hub's flash is left alone */
    say("save 1");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[1].id);
    CHECK_EQ(acts, 0);

    /* no tiles: `save all` is the hub alone */
    start(0);
    type("save all");
    run(3);
    CHECK_EQ(acts, HUB_ACT_SAVE);
    hub_save_done(&h, true);
    run(2);
    CHECK(!strcmp(text, "ok\r\n"));
}

static void bootloader_flow(void)
{
    start(2);
    settle();

    /* the tile is told; when it has answered, everybody is told to keep quiet */
    type("bootloader 0 500");
    wait_done();
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1 + BCAST_REPEATS);
    CHECK_EQ(cmds[0].target, fake[0].id);
    CHECK_EQ(cmds[0].op, OP_BOOTLOADER);
    for (int i = 1; i < 1 + BCAST_REPEATS && i < ncmds; i++) {
        CHECK_EQ(cmds[i].target, ID_ALL);
        CHECK_EQ(cmds[i].op, OP_QUIET);
        CHECK_EQ(get16(cmds[i].arg), 500);
    }
    CHECK(h.node.quiet != QUIET_OFF);
    CHECK_EQ(fake[1].bcast_runs, 1);
    uint32_t from = h.node.quiet_from, until = h.node.quiet_until;
    CHECK_EQ(until - from, 500);
    CHECK(from >= cmds[BCAST_REPEATS].at && from <= cmds[1].at + QUIET_LEAD_MS);
    CHECK(now < from);
    while (now < from)
        step();
    clear();
    while (now < until - 1)
        step();
    CHECK_EQ(frames, 0);
    run(100);
    CHECK(frames > 0);
    CHECK_EQ(h.node.quiet, QUIET_OFF);

    /* how long, if nobody says */
    run(500);
    type("bootloader 1");
    wait_done();
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(get16(cmds[1].arg), HUB_QUIET_MS);
    CHECK_EQ(cmds[0].target, fake[1].id);

    /* the tile does not answer: nobody is told to keep quiet */
    start(2);
    settle();
    fake[0].deaf = 1000;
    say("bootloader 0 500");
    CHECK(!strcmp(text, "tile 0: no answer\r\nerror: 1 failed\r\n"));
    CHECK_EQ(ncmds, CMD_TRIES);
    CHECK_EQ(h.node.quiet, QUIET_OFF);
    CHECK_EQ(fake[1].bcast_runs, 0);
    fake[0].deaf = 0;

    say("bootloader");
    CHECK(!strcmp(text, "error: usage: bootloader hub|<tile> [quiet ms]\r\n"));
    say("bootloader all");
    CHECK(said("usage"));
    say("bootloader 0 0");
    CHECK(!strcmp(text, "error: quiet ms: 1 to 65535\r\n"));
    say("bootloader 0 70000");
    CHECK(said("quiet ms"));
    say("bootloader 5");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    CHECK_EQ(ncmds, 0);

    /* the hub itself: after its `ok` has had time to leave */
    type("bootloader hub");
    CHECK(!strcmp(text, "ok\r\n"));
    uint32_t t = now;
    run(ACTION_DELAY_MS - 1);
    CHECK_EQ(acts, 0);
    run(2);
    CHECK_EQ(acts, HUB_ACT_BOOTLOADER);
    CHECK_NEAR(act_at - t, ACTION_DELAY_MS, 1);

    type("reboot hub");
    CHECK(!strcmp(text, "ok\r\n"));
    run(ACTION_DELAY_MS - 1);
    CHECK_EQ(acts, 0);
    run(2);
    CHECK_EQ(acts, HUB_ACT_REBOOT);
}

static void bridge(void)
{
    start(2);
    cable(0, PORT_N, 1, PORT_S);
    settle();
    note(0, 0, true, 1000);
    drain();

    say("bridge 100");
    CHECK(!strcmp(text, "error: usage: bridge <baud> [n|e|o] [straight|swapped]\r\n"));
    say("bridge");
    CHECK(said("usage"));
    say("bridge 9600 x");
    CHECK(said("usage"));
    say("bridge 2000000");
    CHECK(said("usage"));
    CHECK(!h.bridging);
    CHECK_EQ(acts, 0);

    /* the serial port becomes a UART on the cable; the protocol stops */
    bool way = hub_swapped(&h);
    type("bridge 115200");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK(h.bridging);
    CHECK_EQ(acts, HUB_ACT_BRIDGE);
    CHECK_EQ(h.bridge.baud, 115200);
    CHECK_EQ(h.bridge.parity, 'e');
    CHECK_EQ(h.bridge.swapped, way);
    CHECK_EQ(nmidi, 1);         /* the note that sounded */
    CHECK_MIDI(0, 0x80, 48, 64);

    clear();
    uint32_t heard = T(0)->last_heard;
    run(700);
    CHECK_EQ(frames, 0);
    CHECK_EQ(hub_swapped(&h), way);     /* no searching meanwhile */
    CHECK_EQ(T(0)->last_heard, heard);  /* what comes in is not the protocol's */
    /* what is typed is for the other end, not for the console */
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)"version\n", 8, now), 8);
    run(5);
    CHECK_EQ(ntext, 0);
    CHECK_EQ(nmidi, 0);

    /* over: the console is back, and so is the protocol */
    hub_bridge_end(&h, now);
    CHECK(!h.bridging);
    run(200);
    CHECK(beacons >= 2);
    CHECK_EQ(hub_root(&h), fake[0].id);
    say("version");
    CHECK(said("piano hub"));
    say("ping 1");
    CHECK(ends("ok"));
    hub_bridge_end(&h, now);    /* twice does no harm */

    /* the options */
    type("bridge 57600 n swapped");
    CHECK_EQ(h.bridge.baud, 57600);
    CHECK_EQ(h.bridge.parity, 'n');
    CHECK(h.bridge.swapped);
    hub_bridge_end(&h, now);
    type("bridge 1200 straight o");
    CHECK_EQ(h.bridge.baud, 1200);
    CHECK_EQ(h.bridge.parity, 'o');
    CHECK(!h.bridge.swapped);
    hub_bridge_end(&h, now);

    /* A bridge inside the quiet that `bootloader` asked for (flashing a
     * tile): the bridge's end is not the quiet's. The tile's ROM is
     * listening and a HELLO would be noise to it. A second bridge, the
     * other way round, can follow. */
    start(2);
    cable(0, PORT_N, 1, PORT_S);
    settle();
    type("bootloader 0 2000");
    wait_done();
    CHECK(!strcmp(text, "ok\r\n"));
    uint32_t until = h.node.quiet_until;
    run(100);
    type("bridge 115200 e straight");
    CHECK(!strcmp(text, "ok\r\n"));
    run(300);
    clear();
    hub_bridge_end(&h, now);
    CHECK(!h.bridging);
    run(200);
    CHECK_EQ(frames, 0);
    say("version");             /* the console is back all the same */
    CHECK(said("piano hub"));
    say("ping all");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));
    type("bridge 115200 e swapped");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK(h.bridging);
    CHECK(h.bridge.swapped);
    run(300);
    hub_bridge_end(&h, now);
    clear();
    CHECK(now < until);
    while (now < until - 1)
        step();
    CHECK_EQ(frames, 0);
    run(300);
    CHECK(beacons >= 2);
    CHECK_EQ(h.node.quiet, QUIET_OFF);
    say("ping 1");
    CHECK(ends("ok"));

    /* what follows `bridge` in the same lump of typing is thrown away too */
    const char *two = "bridge 115200\nversion\n";
    clear();
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)two, strlen(two), now), strlen(two));
    drain();
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK(h.bridging);
}

/* ---------------------------------------------------------------- streams --- */

/* A key's line says where its tile is as it goes down. A tile that joins
 * in the west or the south moves every other one, and the first key after
 * that says the new place: whoever reads the lines needs no `tiles` first. */
static void events_say_the_place(void)
{
    char want[160];
    unsigned v;

    start(3);
    cable(0, PORT_N, 1, PORT_S);
    settle();
    say("events on");
    v = notes_velocity(&h.set, 1000);
    CHECK(!T(2)->placed);
    clear();
    note(0, 3, true, 1000);
    note(1, 4, true, 1000);
    note(2, 5, true, 1000);
    drain();
    snprintf(want, sizeof want,
             "ev 0 3 on 1000 %d %u at 0,0\r\nev 1 4 on 1000 %d %u at 0,1\r\n"
             "ev 2 5 on 1000 -1 %u\r\n",
             notes_note(&h.set, 0, 0, 3), v, notes_note(&h.set, 0, 1, 4), v, v);
    CHECK(!strcmp(text, want));

    /* the third tile, west of the hub's: the two that were there are one
     * to the east now, and so are their notes */
    cable(2, PORT_E, 0, PORT_W);
    send_info(0);
    send_info(2);
    run(2);
    CHECK_EQ(T(2)->u, 0);
    CHECK_EQ(T(0)->u, 1);
    clear();
    note(0, 6, true, 1000);
    note(0, 3, false, 800);             /* a key that was down ends the note it began */
    note(1, 4, false, 800);
    note(2, 5, false, 800);             /* and one that had none has none */
    note(1, 4, true, 1000);
    note(2, 5, true, 1000);
    drain();
    snprintf(want, sizeof want,
             "ev 0 6 on 1000 %d %u at 1,0\r\nev 0 3 off 800 %d\r\nev 1 4 off 800 %d\r\n"
             "ev 2 5 off 800 -1\r\nev 1 4 on 1000 %d %u at 1,1\r\n"
             "ev 2 5 on 1000 %d %u at 0,0\r\n",
             notes_note(&h.set, 1, 0, 6), v, notes_note(&h.set, 0, 0, 3),
             notes_note(&h.set, 0, 1, 4), notes_note(&h.set, 1, 1, 4), v,
             notes_note(&h.set, 0, 0, 5), v);
    CHECK(!strcmp(text, want));
    CHECK(notes_note(&h.set, 1, 0, 6) != notes_note(&h.set, 0, 0, 6));

    /* in MPE the place comes after the channel and its bend, and a note
     * that is no MIDI note still has a place */
    say("set mpe 15");
    say("events on");
    clear();
    note(0, 7, true, 1000);
    drain();
    snprintf(want, sizeof want, "ev 0 7 on 1000 %d %u 2 8192 at 1,0\r\n",
             notes_note(&h.set, 1, 0, 7), v);
    CHECK(!strcmp(text, want));
    say("set mpe 0");
    say("set base 127");
    CHECK_EQ(notes_note(&h.set, 1, 0, 8), -1);
    clear();
    note(0, 8, true, 1000);
    drain();
    snprintf(want, sizeof want, "ev 0 8 on 1000 -1 %u at 1,0\r\n", v);
    CHECK(!strcmp(text, want));
}

static void streams(void)
{
    char want[160];
    uint8_t raw[3 + 2 * 20];

    start(2);
    cable(0, PORT_N, 1, PORT_S);
    settle();

    say("events on");
    CHECK(!strcmp(text, "ok\r\n"));
    clear();
    note(0, 3, true, 1000);
    drain();
    snprintf(want, sizeof want, "ev 0 3 on 1000 %d %u at 0,0\r\n", notes_note(&h.set, 0, 0, 3),
             notes_velocity(&h.set, 1000));
    CHECK(!strcmp(text, want));
    clear();
    note(0, 3, false, 800);
    drain();
    snprintf(want, sizeof want, "ev 0 3 off 800 %d\r\n", notes_note(&h.set, 0, 0, 3));
    CHECK(!strcmp(text, want));
    clear();
    note(1, 3, true, 1000);
    note(1, 3, false, 800);
    drain();
    snprintf(want, sizeof want, "ev 1 3 on 1000 %d %u at 0,1\r\nev 1 3 off 800 %d\r\n",
             notes_note(&h.set, 0, 1, 3), notes_velocity(&h.set, 1000),
             notes_note(&h.set, 0, 1, 3));
    CHECK(!strcmp(text, want));

    /* a key of a tile without a place: no note, but the key shows */
    fake[0].nbr_id[PORT_N] = ID_NONE;
    fake[1].nbr_id[PORT_S] = ID_NONE;
    send_info(0);
    send_info(1);
    run(2);
    clear();
    note(1, 8, true, 1000);
    note(1, 8, false, 1000);
    drain();
    snprintf(want, sizeof want, "ev 1 8 on 1000 -1 %u\r\nev 1 8 off 1000 -1\r\n",
             notes_velocity(&h.set, 1000));
    CHECK(!strcmp(text, want));
    CHECK_EQ(nmidi, 0);

    /* what a tile logs */
    uint8_t log[6] = {'h', 'e', 'l', 'l', 'o', 1};
    clear();
    up(fake[1].id, FT_LOG, log, sizeof log);
    drain();
    CHECK(!strcmp(text, "log 1 hello.\r\n"));

    say("events off");
    clear();
    note(0, 3, true, 1000);
    up(fake[1].id, FT_LOG, log, sizeof log);
    drain();
    CHECK_EQ(ntext, 0);
    say("events");
    CHECK(said("usage: events on|off"));
    say("events maybe");
    CHECK(said("usage"));

    /* one tile's ADC values */
    say("adc 1 on");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[1].id);
    CHECK_EQ(cmds[0].op, OP_RAW);
    CHECK_EQ(cmds[0].arg_len, 1);
    CHECK_EQ(cmds[0].arg[0], 1);
    CHECK_EQ(h.stream_adc, fake[1].id);

    raw[0] = 7;
    raw[1] = 20;
    raw[2] = 20;
    for (int i = 0; i < 20; i++)
        put16(raw + 3 + 2 * i, (uint16_t)(2000 + i));
    clear();
    up(fake[1].id, FT_RAW, raw, sizeof raw);
    up(fake[0].id, FT_RAW, raw, sizeof raw);    /* not the tile asked about */
    drain();
    CHECK(!strcmp(text, "adc 1 7 20 2000 2001 2002 2003 2004 2005 2006 2007 2008 2009 2010 2011 "
                        "2012 2013 2014 2015 2016 2017 2018 2019\r\n"));
    /* a frame that says it holds more than it does */
    raw[2] = 21;
    clear();
    up(fake[1].id, FT_RAW, raw, sizeof raw);
    drain();
    CHECK_EQ(ntext, 0);
    raw[2] = 20;

    say("adc 1 off");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(cmds[0].arg[0], 0);
    CHECK_EQ(h.stream_adc, 0);
    clear();
    up(fake[1].id, FT_RAW, raw, sizeof raw);
    drain();
    CHECK_EQ(ntext, 0);

    /* `adc off` goes to every tile, known or not */
    say("adc 0 on");
    say("adc off");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, BCAST_REPEATS);
    CHECK_EQ(cmds[0].target, ID_ALL);
    CHECK_EQ(cmds[0].op, OP_RAW);
    CHECK_EQ(cmds[0].arg[0], 0);
    CHECK_EQ(h.stream_adc, 0);

    /* a tile that does not take the command is not streamed */
    fake[0].deaf = 1000;
    say("adc 0 on");
    CHECK(ends("error: 1 failed"));
    fake[0].deaf = 0;

    say("adc");
    CHECK(said("usage: adc <tile> on|off, or adc off"));
    say("adc 0 maybe");
    CHECK(said("usage"));
    say("adc 9 on");
    CHECK(!strcmp(text, "error: no such tile\r\n"));

    /* the tile being streamed is forgotten: so is the stream */
    say("adc 1 on");
    CHECK_EQ(h.stream_adc, fake[1].id);
    fake[1].alive = false;
    run(TILE_FORGET_MS + 100);
    CHECK_EQ(h.stream_adc, 0);
}

/* ---- the `depth` stream ---- */

static int seen[2][KEYS_N];     /* what the `depth` lines said of each key last */
static int told[2][KEYS_N];     /* ... and how often they said anything of it */

/* Read the `depth` lines of the text into those. Every one of them has to be
 * whole: a tile, and pairs of a key and its depth. Returns how many there were. */
static int depth_lines(void)
{
    int lines = 0;

    for (const char *p = text, *end; *p; p = end + 2) {
        end = strstr(p, "\r\n");
        CHECK(end != NULL);
        if (!end)
            break;
        if (strncmp(p, "depth ", 6))
            continue;

        char *q;
        long tile = strtol(p + 6, &q, 10);
        bool in_line[KEYS_N] = { false }, good = q != p + 6 && q < end && tile >= 0 && tile < 2;

        while (good && q < end) {
            char *r, *e;
            long key = strtol(q + 1, &r, 10);
            long d = strtol(r + 1, &e, 10);

            good = *q == ' ' && r != q + 1 && *r == ' ' && e != r + 1 && e <= end &&
                   key >= 0 && key < KEYS_N && d >= 0 && d <= 255 && !in_line[key];
            if (!good)
                break;
            in_line[key] = true;
            seen[tile][key] = (int)d;
            told[tile][key]++;
            q = e;
        }
        CHECK(good);
        lines++;
    }
    return lines;
}

/* Every key of both tiles somewhere else than the last time. */
static void all_move(int round)
{
    uint8_t body[2 * 20];

    for (int i = 0; i < 2; i++) {
        for (int half = 0; half < 2; half++) {
            for (int k = 0; k < 20; k++) {
                body[2 * k] = (uint8_t)(20 * half + k);
                body[2 * k + 1] = (uint8_t)(1 + (7 * round + 3 * i + 20 * half + k) % 255);
            }
            up(fake[i].id, FT_POS, body, sizeof body);
        }
    }
}

static void depths(void)
{
    uint8_t pos[4] = {3, 200, 9, 100};

    start(2);
    cable(0, PORT_N, 1, PORT_S);
    settle();

    /* nobody asked: kept, and not printed */
    up(fake[0].id, FT_POS, pos, sizeof pos);
    run(3);
    CHECK_EQ(ntext, 0);
    CHECK_EQ(nmidi, 0);         /* aftertouch is another matter */
    CHECK_EQ(T(0)->depth[3], 200);
    CHECK_EQ(T(0)->depth[9], 100);
    CHECK_EQ(T(0)->deep, 2);

    /* asked: the keys that are down first; every other key is at 0 */
    say("depth on");
    CHECK(!strcmp(text, "ok\r\ndepth 0 3 200 9 100\r\n"));

    /* a key that moved; one that did not is not said again */
    uint8_t moved[4] = {3, 210, 9, 100};
    clear();
    up(fake[0].id, FT_POS, moved, sizeof moved);
    step();
    CHECK(!strcmp(text, "depth 0 3 210\r\n"));
    clear();
    up(fake[0].id, FT_POS, moved, sizeof moved);        /* the tile's once-a-second round */
    step();
    CHECK_EQ(ntext, 0);

    /* two tiles, and several frames between two looks: a line a tile, the newest depths */
    uint8_t a[4] = {0, 1, 39, 255}, b[2] = {39, 254}, c[4] = {9, 0, 12, 7};
    up(fake[1].id, FT_POS, a, sizeof a);
    up(fake[0].id, FT_POS, c, sizeof c);
    up(fake[1].id, FT_POS, b, sizeof b);
    step();
    CHECK(!strcmp(text, "depth 0 9 0 12 7\r\ndepth 1 0 1 39 254\r\n"));
    CHECK_EQ(T(0)->deep, 2);
    CHECK_EQ(T(1)->deep, 2);

    /* a key too many, and half a pair at the end */
    uint8_t odd[5] = {44, 9, 3, 211, 12};
    clear();
    up(fake[0].id, FT_POS, odd, sizeof odd);
    step();
    CHECK(!strcmp(text, "depth 0 3 211\r\n"));

    /* aftertouch beside it, as ever: of the keys that sound, at half the scale */
    uint8_t harder[4] = {3, 220, 12, 8};
    h.set.aftertouch = 1;
    note(0, 3, true, 1000);
    drain();
    clear();
    up(fake[0].id, FT_POS, harder, sizeof harder);
    step();
    CHECK(!strcmp(text, "depth 0 3 220 12 8\r\n"));
    CHECK_EQ(nmidi, 1);
    CHECK_MIDI(0, 0xA0, notes_note(&h.set, 0, 0, 3), 110);
    h.set.aftertouch = 0;
    note(0, 3, false, 1000);

    /* A tile that says no POS any more (`pos mode` is 0 now, or it started
     * again): its keys are up. One that says only the same again is there. */
    clear();
    run(POS_STALE_MS - 10);
    CHECK_EQ(ntext, 0);
    up(fake[1].id, FT_POS, b, sizeof b);
    run(20);
    CHECK(!strcmp(text, "depth 0 3 0 12 0\r\n"));
    CHECK_EQ(T(0)->deep, 0);
    CHECK_EQ(T(1)->deep, 2);

    /* a tile that is not heard at all */
    fake[1].alive = false;
    clear();
    run(TILE_SILENT_MS + 10);
    CHECK(!strcmp(text, "depth 1 0 0 39 0\r\n"));
    CHECK_EQ(T(1)->deep, 0);
    fake[1].alive = true;
    settle();

    /* off, and on again: what happened meanwhile is not told, what is so now is */
    uint8_t back[2] = {9, 0};
    say("depth off");
    CHECK(!strcmp(text, "ok\r\n"));
    clear();
    up(fake[0].id, FT_POS, pos, sizeof pos);
    run(3);
    up(fake[0].id, FT_POS, back, sizeof back);
    run(3);
    CHECK_EQ(ntext, 0);
    say("depth on");
    CHECK(!strcmp(text, "ok\r\ndepth 0 3 200\r\n"));
    say("depth on");            /* asked again: told again */
    CHECK(!strcmp(text, "ok\r\ndepth 0 3 200\r\n"));
    say("depth");
    CHECK(!strcmp(text, "error: usage: depth on|off\r\n"));
    say("depth maybe");
    CHECK(said("usage"));
    CHECK(h.stream_depth);

    /* A computer that does not read. The lines stop while half the room is
     * still there for the rest of the console, and nothing is lost: what
     * could not be said waits. */
    memset(seen, 0, sizeof seen);
    memset(told, 0, sizeof told);
    seen[0][3] = 200;
    clear();
    hold_text = true;
    for (int n = 1; n <= 300; n++) {
        all_move(n);
        step();
        CHECK(h.out_count <= HUB_OUT_LEN - HUB_OUT_KEEP);
    }
    CHECK(h.out_count > HUB_OUT_LEN - HUB_OUT_KEEP - 17);      /* not a pair more would go */
    CHECK(h.depth_due);
    CHECK_EQ(hub_console_rx(&h, (const uint8_t *)"version\n", 8, now), 8);
    step();
    CHECK(h.out_count > HUB_OUT_LEN - HUB_OUT_KEEP);            /* a command's answer does go */

    /* It reads a little at a time and the keys go on moving: every line is
     * whole, and no key and no tile waits long for its turn. */
    for (int n = 301; n <= 600; n++) {
        ntext += hub_console_read(&h, (uint8_t *)text + ntext, 80);
        text[ntext] = 0;
        all_move(n);
        step();
    }
    hold_text = false;
    run(5);                     /* and then it reads everything: the picture is right */
    CHECK(!h.depth_due);
    CHECK_EQ(h.stats.out_lost, 0);
    CHECK(said("piano hub"));
    CHECK(depth_lines() > 300);
    for (int i = 0; i < 2; i++) {
        for (int k = 0; k < KEYS_N; k++) {
            CHECK_EQ(seen[i][k], 1 + (7 * 600 + 3 * i + k) % 255);
            CHECK_EQ(seen[i][k], T(i)->depth[k]);
            CHECK(told[i][k] >= 25);
        }
    }

    /* A bridge: the serial port is not the console's. The tiles are not
     * heard and then forgotten, so their keys are up; that is said when the
     * bridge is over, of the places in the table the tiles had. */
    type("bridge 115200");
    CHECK(!strcmp(text, "ok\r\n"));
    clear();
    run(TILE_FORGET_MS + 100);
    CHECK(T(0) == NULL && T(1) == NULL);
    CHECK_EQ(ntext, 0);
    CHECK_EQ(h.out_count, 0);
    hub_bridge_end(&h, now);
    step();
    CHECK_EQ(depth_lines(), 2);
    for (int i = 0; i < 2; i++) {
        for (int k = 0; k < KEYS_N; k++)
            CHECK_EQ(seen[i][k], 0);
    }
    CHECK(!h.depth_due);
}

static void power_console(void)
{
    power_in_t in;
    power_out_t out;

    start(0);
    say("power");
    CHECK(said("state: off\r\n"));
    CHECK(said("tiles: 0 mV\r\n"));
    CHECK(said("charger: 0 mV, 0 mA, asked for 15 V\r\n"));
    CHECK(said("pd chip: not found (it is powered by the charger)\r\n"));
    CHECK(said("computer: 0 mV, 0 mA, offers 500 mA (cc 0 and 0 mV), limit 0.5 A\r\n"));
    CHECK(said("tiles may draw: 450 mA from the computer\r\n"));
    CHECK(said("usb: not configured\r\n"));
    CHECK(!said("last fault"));
    CHECK(ends("ok"));

    /* the computer feeds the tiles */
    memset(&in, 0, sizeof in);
    memset(&out, 0, sizeof out);
    in.vhost_mv = 5000;
    in.usb_configured = true;
    in.cc1_mv = 900;
    for (int i = 0; i < 300; i++) {
        now++;
        in.vin_mv = out.en_host && i > 5 ? 4950 : 0;
        power_step(&h.power, &in, now, &out);
        hub_tick(&h, now);
    }
    in.ihost_ma = 420;
    power_step(&h.power, &in, now, &out);
    CHECK(out.en_host);
    say("power");
    CHECK(said("state: host\r\n"));
    CHECK(said("tiles: 4950 mV\r\n"));
    CHECK(said("computer: 5000 mV, 420 mA, offers 1500 mA (cc 900 and 0 mV), limit 1.43 A\r\n"));
    CHECK(said("tiles may draw: 1430 mA from the computer\r\n"));     /* 1450, and the eFuse */
    CHECK(said("usb: configured\r\n"));
    CHECK(!said("the tiles stay"));

    /* a charger that has less than they draw: they stay where they are */
    in.vpd_mv = 5100;
    in.pd_offer_ma = 300;
    for (int i = 0; i < 5000; i++)
        power_step(&h.power, &in, ++now, &out);
    CHECK(out.en_host && !out.en_pd);
    say("power");
    CHECK(said("state: host\r\n"));
    CHECK(said("tiles may draw: 300 mA from the charger, 1430 mA from the computer\r\n"));
    CHECK(said("the tiles stay on the computer: the charger has less than they draw\r\n"));
    in.vpd_mv = 0;
    in.pd_offer_ma = 0;
    power_step(&h.power, &in, ++now, &out);
    say("power");
    CHECK(!said("the tiles stay"));

    /* the PD chip, as the port's polling found it */
    h.pd.addr = 0x22;
    h.pd.status = 0x08;
    h.pd.max_ma = 3000;
    h.pd.errors = 2;
    say("power");
    CHECK(said("pd chip: at 0x22, status 0x08, charger offers 3000 mA, 2 errors\r\n"));

    say("power off");
    CHECK(!strcmp(text, "ok\r\n"));
    power_step(&h.power, &in, ++now, &out);
    CHECK(!out.en_host && !out.en_pd);
    say("power");
    CHECK(said("state: manual off\r\n"));
    say("power auto");
    power_step(&h.power, &in, ++now, &out);
    CHECK(out.en_host);
    say("power retry");
    CHECK(!strcmp(text, "ok\r\n"));
    say("power maybe");
    CHECK(!strcmp(text, "error: usage: power [auto|off|retry|cycle [ms]]\r\n"));

    /* a short: the fault shows */
    in.vin_mv = 300;
    for (int i = 0; i < 200; i++)
        power_step(&h.power, &in, ++now, &out);
    say("power");
    CHECK(said("state: retry\r\n"));
    CHECK(said("last fault: output low on the computer path, 1 in a row, at 420 mA "
               "(the computer has 1450 mA for the tiles)\r\n"));

    /* more than the computer has for the tiles */
    in.vin_mv = 4950;
    in.cc1_mv = 0;
    in.ihost_ma = 480;
    for (int i = 0; i < 2000; i++)
        power_step(&h.power, &in, ++now, &out);
    CHECK(!out.en_host);
    say("power");
    CHECK(said("state: locked\r\n"));
    CHECK(said("computer: 5000 mV, 480 mA, offers 500 mA (cc 0 and 0 mV), limit 0.5 A\r\n"));
    CHECK(said("tiles may draw: 450 mA from the computer\r\n"));
    CHECK(said("last fault: the tiles drew 480 mA, give or take 15 %, and the computer has 450 mA "
               "for them\r\n"));

    /* a supply on the charger's socket that says nothing: nobody knows what
     * it has, and the tiles are not put on it */
    in.vpd_mv = 5100;
    for (int i = 0; i < 6000; i++) {
        in.ipd_ma = out.en_pd ? 480 : 0;
        in.ihost_ma = out.en_host ? 480 : 0;
        power_step(&h.power, &in, ++now, &out);
        CHECK(!out.en_pd);
    }
    say("power");
    CHECK(said("state: locked\r\n"));
    CHECK(said("tiles may draw: nothing from the charger (no word of what it has: set plain), "
               "450 mA from the computer\r\n"));
    CHECK(said("last fault: the tiles drew 480 mA, give or take 15 %, and the computer has 450 mA "
               "for them\r\n"));
    /* ... until `set plain` says what it has: too little for what the tiles
     * drew, and they are not put on it either, */
    say("set plain 400");
    for (int i = 0; i < 100; i++) {
        power_step(&h.power, &in, ++now, &out);
        CHECK(!out.en_pd && !out.en_host);
    }
    say("power");
    CHECK(said("state: locked\r\n"));
    CHECK(said("tiles may draw: 400 mA from the charger (it gave no number: plain), "
               "450 mA from the computer\r\n"));
    CHECK(said("last fault: the tiles drew 480 mA, give or take 15 %, and the computer has 450 mA "
               "for them\r\n"));
    /* ... or enough */
    say("set plain 1000");
    for (int i = 0; i < 100; i++) {
        in.ipd_ma = out.en_pd ? 480 : 0;
        power_step(&h.power, &in, ++now, &out);
    }
    CHECK(out.en_pd);
    say("power");
    CHECK(said("state: pd\r\n"));
    CHECK(said("tiles may draw: 1000 mA from the charger (it gave no number: plain), "
               "450 mA from the computer\r\n"));
    /* ... one that says what it has */
    in.pd_offer_ma = 3000;
    power_step(&h.power, &in, ++now, &out);
    say("power");
    CHECK(said("tiles may draw: 1670 mA from the charger, 450 mA from the computer\r\n"));
    CHECK(!said("taken back"));
    in.pd_offer_ma = 1200;
    power_step(&h.power, &in, ++now, &out);
    say("power");
    CHECK(said("tiles may draw: 1200 mA from the charger, 450 mA from the computer\r\n"));
    /* ... one that says so no more: nothing from then on, and the tiles
     * would be the computer's, who has too little */
    in.pd_offer_ma = 0;
    in.ipd_ma = 0;
    power_step(&h.power, &in, ++now, &out);
    CHECK(!out.en_pd && !out.en_host);
    say("power");
    CHECK(said("state: locked\r\n"));
    CHECK(said("tiles may draw: nothing from the charger (it said what it has, and says so no more), "
               "450 mA from the computer\r\n"));
    CHECK(said("charger's number: taken back 1 time since the hub started, last because it said so "
               "no more\r\n"));
    CHECK(said("last fault: the tiles drew 489 mA, give or take 15 %, and the computer has 450 mA "
               "for them\r\n"));
    /* ... it says it again, and has the tiles; then its voltage goes
     * somewhere else, unasked */
    in.pd_offer_ma = 3000;
    for (int i = 0; i < 11000; i++) {
        in.ipd_ma = out.en_pd ? 480 : 0;
        power_step(&h.power, &in, ++now, &out);
    }
    CHECK(out.en_pd);
    in.vpd_mv = 9000;
    for (int i = 0; i < 20; i++) {
        in.ipd_ma = out.en_pd ? 270 : 0;
        power_step(&h.power, &in, ++now, &out);
    }
    CHECK(!out.en_pd && !out.en_host);
    say("power");
    CHECK(said("tiles may draw: nothing from the charger (its voltage changed, unasked: what it has "
               "there it has not said yet), 450 mA from the computer\r\n"));
    CHECK(said("charger's number: taken back 2 times since the hub started, last because its voltage "
               "changed, unasked\r\n"));
    /* ... says what it has there, less and then more again: for a while
     * that may be the old voltage's number, and the least holds */
    in.pd_offer_ma = 1200;
    for (int i = 0; i < 600; i++)
        power_step(&h.power, &in, ++now, &out);
    in.pd_offer_ma = 3000;
    for (int i = 0; i < 100; i++)
        power_step(&h.power, &in, ++now, &out);
    say("power");
    CHECK(said("tiles may draw: 1200 mA from the charger (the least it said since the change), "
               "450 mA from the computer\r\n"));
    /* ... and the PD chip takes its PG away */
    in.pd_good = true;
    for (int i = 0; i < 2000; i++) {
        in.vin_mv = out.en_pd ? 8900 : 0;
        in.ipd_ma = out.en_pd ? 270 : 0;
        power_step(&h.power, &in, ++now, &out);
    }
    CHECK(out.en_pd);
    say("power");
    CHECK(said("charger: 9000 mV, 270 mA, asked for 9 V, agreed\r\n"));
    CHECK(said("tiles may draw: 1670 mA from the charger, 450 mA from the computer\r\n"));
    in.pd_good = false;
    for (int i = 0; i < 20; i++)
        power_step(&h.power, &in, ++now, &out);
    CHECK(!out.en_pd && !out.en_host);
    say("power");
    CHECK(said("tiles may draw: nothing from the charger (the PD chip's PG went: what it has now "
               "it has not said yet), 450 mA from the computer\r\n"));
    CHECK(said("charger's number: taken back 3 times since the hub started, last because the PD chip's "
               "PG went\r\n"));
    /* ... and a charger that raised its voltage and gave no number: what
     * the settings say, as watts */
    in.vpd_mv = 0;
    in.pd_offer_ma = 0;
    in.ihost_ma = 0;
    in.ipd_ma = 0;
    power_step(&h.power, &in, ++now, &out);
    say("power auto");
    /* (one that is just in, and says a number already: of a voltage that
     * has not stood still that is no word) */
    in.vpd_mv = 15000;
    in.pd_offer_ma = 3000;
    for (int i = 0; i < 10; i++)
        power_step(&h.power, &in, ++now, &out);
    CHECK(!out.en_pd && !out.en_host);
    say("power");
    CHECK(said("state: pd wait\r\n"));
    CHECK(said("tiles may draw: nothing from the charger (its voltage has just changed: what it has "
               "there it has not said yet), 450 mA from the computer\r\n"));
    in.vpd_mv = 0;
    in.pd_offer_ma = 0;
    power_step(&h.power, &in, ++now, &out);
    in.vpd_mv = 12000;
    for (int i = 0; i < 2700; i++) {
        in.vin_mv = out.en_pd ? 11900 : out.en_host ? 4950 : 0;
        in.ipd_ma = out.en_pd ? 200 : 0;
        power_step(&h.power, &in, ++now, &out);
    }
    CHECK(out.en_pd);
    say("power");
    CHECK(said("tiles may draw: 416 mA from the charger (it gave no number: plain), "
               "450 mA from the computer\r\n"));
    /* a fault there: what the path carried, and what the charger has */
    in.flt_pd = true;
    in.vin_mv = 11000;
    for (int i = 0; i < 50; i++)
        power_step(&h.power, &in, ++now, &out);
    in.flt_pd = false;
    CHECK(!out.en_pd);
    say("power");
    CHECK(said("state: retry\r\n"));
    CHECK(said("last fault: eFuse flag on the charger path, 1 in a row, at 200 mA "
               "(the charger has 416 mA for the tiles)\r\n"));
    for (int i = 0; i < 1500; i++) {
        in.vin_mv = out.en_pd ? 11900 : 0;
        power_step(&h.power, &in, ++now, &out);
    }
    CHECK(out.en_pd);

    /* a supply that gave way three times */
    for (int round = 0; round < 3; round++) {
        in.vpd_mv = 0;
        in.pd_offer_ma = 0;
        in.ipd_ma = 0;
        for (int i = 0; i < 300; i++)
            power_step(&h.power, &in, ++now, &out);
        in.vpd_mv = 15000;
        in.pd_offer_ma = 3000;
        for (int i = 0; i < 300 && round < 2; i++) {
            in.vin_mv = out.en_pd ? 14900 : 0;
            in.ipd_ma = out.en_pd ? 160 : 0;
            power_step(&h.power, &in, ++now, &out);
        }
        CHECK(round == 2 || out.en_pd);
        power_step(&h.power, &in, ++now, &out);
    }
    say("power");
    CHECK(said("state: locked\r\n"));
    CHECK(said("last fault: the charger gave way under the load, 3 times in a row (it went away and "
               "came back, changed its voltage or took back what it said)\r\n"));

    /* a number taken back because the hub asked for another voltage: that
     * one is as it should be, and counted with the rest */
    for (int i = 0; i < 200; i++)
        power_step(&h.power, &in, ++now, &out);
    say("set pd 12");
    in.vpd_mv = 12000;
    for (int i = 0; i < 20; i++)
        power_step(&h.power, &in, ++now, &out);
    say("power");
    CHECK(said("charger's number: taken back 4 times since the hub started, last because its voltage "
               "changed while it was asked for one\r\n"));
}

/* ---- a blank tile's first program: what the hub does for it ---- */

/* The hub's board the way hub/main.c runs it: the power policy is stepped
 * with every tick, and the tiles' supply follows the eFuse. */
static power_in_t board_in;
static power_out_t board_out;

static void board_step(void)
{
    board_in.vin_mv = board_out.en_host ? 4950 : 0;
    power_step(&h.power, &board_in, now + 1, &board_out);
    step();
}

static void board_run(uint32_t ms)
{
    while (ms--)
        board_step();
}

/* A computer is plugged in and feeds the tiles. */
static void board_on(void)
{
    memset(&board_in, 0, sizeof board_in);
    memset(&board_out, 0, sizeof board_out);
    board_in.vhost_mv = 5000;
    board_in.usb_configured = true;
    board_run(50);
    CHECK_EQ(h.power.path, PWR_HOST);
}

/* Steps until the tiles' power is on (or off); how many it took. */
static uint32_t until_power(bool on)
{
    uint32_t n = 0;

    while ((h.power.path != PWR_NONE) != on && n < 20000) {
        board_step();
        n++;
    }
    return n;
}

static uint32_t until_done(void)
{
    uint32_t n = 0;

    while (h.job.kind != JOB_NONE && n < 20000) {
        board_step();
        n++;
    }
    return n;
}

static void power_cycle(void)
{
    start(2);
    cable(0, PORT_W, 1, PORT_E);
    settle();

    /* nothing to take away */
    say("power cycle");
    CHECK(!strcmp(text, "error: the tiles have no power\r\n"));
    board_on();
    settle();
    CHECK_EQ(used(), 2);

    say("power cycle 49");
    CHECK(!strcmp(text, "error: usage: power cycle [ms], 50 to 5000\r\n"));
    say("power cycle 5001");
    CHECK(!strcmp(text, "error: usage: power cycle [ms], 50 to 5000\r\n"));
    say("power cycle soon");
    CHECK(!strcmp(text, "error: usage: power cycle [ms], 50 to 5000\r\n"));
    CHECK_EQ(h.power.path, PWR_HOST);

    /* The power has been on for a moment only. A blank tile's capacitor
     * would not be full yet: the hub waits before it cuts. */
    say("hold on");
    say("call hub");
    CHECK(h.node.called);
    uint32_t on = h.power.on_since;
    type("power cycle");
    CHECK_EQ(ntext, 0);
    until_power(false);
    CHECK(since(now, on) >= HUB_CYCLE_CHARGE_MS);
    CHECK(since(now, on) < HUB_CYCLE_CHARGE_MS + 5);
    CHECK_EQ(h.power.hold, PWR_MANUAL);
    board_step();                       /* the policy's next step takes it to the eFuses */
    CHECK(!board_out.en_host && !board_out.en_pd);

    /* every tile is forgotten, and so is the hub's call */
    CHECK_EQ(used(), 0);
    CHECK_EQ(h.node.called, 0);
    CHECK(!h.node.port[0].link.up);
    CHECK(h.node.hold);
    fake[0].alive = fake[1].alive = false;

    /* 300 ms without, unless told */
    uint32_t off = until_power(true);
    CHECK(off >= HUB_CYCLE_MS && off < HUB_CYCLE_MS + 5);
    CHECK_EQ(h.power.hold, PWR_GO);
    CHECK_EQ(ntext, 0);

    /* `ok` once the ROMs have had the time to start listening */
    uint32_t back = until_done();
    CHECK(back >= HUB_CYCLE_BACK_MS && back < HUB_CYCLE_BACK_MS + 5);
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK(board_out.en_host);

    /* Not a byte from the hub while nobody tells it to call: what is out
     * there may be a ROM measuring a speed. */
    clear();
    board_run(2000);
    CHECK_EQ(frames, 0);
    say("call hub");
    board_run(100);
    CHECK(frames > 0);

    /* the time without power, as told; no waiting when the power has been
     * on long enough */
    board_run(HUB_CYCLE_CHARGE_MS);
    type("power cycle 1000");
    CHECK(until_power(false) <= 2);
    off = until_power(true);
    CHECK(off >= 1000 && off < 1005);
    until_done();
    CHECK(!strcmp(text, "ok\r\n"));
    type("power cycle 50");
    until_power(false);
    off = until_power(true);
    CHECK(off >= 50 && off < 55);
    until_done();
    CHECK(!strcmp(text, "ok\r\n"));
    type("power cycle 5000");
    until_power(false);
    off = until_power(true);
    CHECK(off >= 5000 && off < 5005);
    until_done();
    CHECK(!strcmp(text, "ok\r\n"));

    /* the computer goes while the hub waits for the capacitors */
    type("power cycle");
    board_run(100);
    CHECK(h.job.kind != JOB_NONE);
    board_in.vhost_mv = 0;
    until_done();
    CHECK(!strcmp(text, "power: the tiles' power went off\r\nerror: 1 failed\r\n"));
    CHECK_EQ(h.power.hold, PWR_GO);        /* nothing was switched off by hand */

    /* ... or while the power is off: the hub gives up, and leaves the
     * policy free to switch on when there is something to switch */
    board_in.vhost_mv = 5000;
    board_run(3000);
    CHECK_EQ(h.power.path, PWR_HOST);
    type("power cycle");
    until_power(false);
    board_in.vhost_mv = 0;
    uint32_t gone = until_done();
    CHECK(gone >= HUB_CYCLE_MS + HUB_CYCLE_WAIT_MS && gone < HUB_CYCLE_MS + HUB_CYCLE_WAIT_MS + 5);
    CHECK(!strcmp(text, "power: did not come back\r\nerror: 1 failed\r\n"));
    CHECK_EQ(h.power.hold, PWR_GO);
    board_in.vhost_mv = 5000;
    board_run(50);
    CHECK_EQ(h.power.path, PWR_HOST);

    /* with hold off the hub looks for its tiles again by itself */
    say("hold off");
    board_run(3000);
    type("power cycle");
    until_done();
    CHECK(!strcmp(text, "ok\r\n"));
    clear();
    board_run(600);
    CHECK(frames > 0);
}

static void blank_console(void)
{
    static const char *const state[] = { "never", "running", "done", "nobody", "failed", "?" };
    static const char *const stage[] = {
        "none", "sync", "id", "erase", "write", "check", "last", "go", "?",
    };
    static const char *const error[] = {
        "none", "silence", "nack", "byte", "differs", "image", "?",
    };
    char line[128];

    start(3);
    cable(0, PORT_W, 1, PORT_E);
    cable(1, PORT_W, 2, PORT_E);
    settle();

    /* hold */
    say("hold");
    CHECK(!strcmp(text, "hold off\r\nok\r\n"));
    say("hold on");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK(h.node.hold);
    say("hold");
    CHECK(!strcmp(text, "hold on\r\nok\r\n"));
    say("hold maybe");
    CHECK(!strcmp(text, "error: usage: hold [on|off]\r\n"));
    CHECK(h.node.hold);
    say("hold off");
    CHECK(!h.node.hold);

    /* call */
    static const char *const bad_call[] = { "call", "call all w", "call 1", "call 1 x",
                                            "call 1 ww", "call 1 4" };
    for (size_t i = 0; i < sizeof bad_call / sizeof bad_call[0]; i++) {
        say(bad_call[i]);
        CHECK(!strcmp(text, "error: usage: call hub, or call <tile> <w|n|e|s>\r\n"));
    }
    say("call 9 w");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    CHECK_EQ(ncmds, 0);
    CHECK_EQ(h.node.called, 0);
    say("call hub");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(h.node.called, 1);
    CHECK_EQ(ncmds, 0);

    for (uint8_t p = 0; p < TILE_PORTS; p++) {
        int runs = fake[1].runs;

        sprintf(line, "call 1 %c", "wnes"[p]);
        say(line);
        CHECK(!strcmp(text, "ok\r\n"));
        CHECK_EQ(fake[1].runs, runs + 1);
        CHECK_EQ(fake[1].op, OP_CALL);
        CHECK_EQ(fake[1].arg_len, 1);
        CHECK_EQ(fake[1].arg[0], p);
        sprintf(line, "call 2 %c", "WNES"[p]);
        say(line);
        CHECK_EQ(fake[2].op, OP_CALL);
        CHECK_EQ(fake[2].arg[0], p);
    }
    fake[1].status = ST_BUSY;           /* a clone runs on that port */
    say("call 1 w");
    CHECK(!strcmp(text, "tile 1: busy\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_OK;

    /* clone: start */
    static const char *const bad_clone[] = { "clone", "clone all", "clone all e", "clone 1 q",
                                             "clone 1 east" };
    for (size_t i = 0; i < sizeof bad_clone / sizeof bad_clone[0]; i++) {
        say(bad_clone[i]);
        CHECK(!strcmp(text, "error: usage: clone <tile> [w|n|e|s]\r\n"));
    }
    say("clone 7 e");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    for (uint8_t p = 0; p < TILE_PORTS; p++) {
        int runs = fake[1].runs;

        sprintf(line, "clone 1 %c", "wnes"[p]);
        say(line);
        CHECK(!strcmp(text, "ok\r\n"));
        CHECK_EQ(fake[1].runs, runs + 1);
        CHECK_EQ(fake[1].op, OP_CLONE);
        CHECK_EQ(fake[1].arg_len, 1);
        CHECK_EQ(fake[1].arg[0], p);
    }
    fake[1].status = ST_BUSY;           /* the port has a neighbour, or a clone runs */
    say("clone 1 e");
    CHECK(!strcmp(text, "tile 1: busy\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_UNKNOWN;        /* a program from before all this */
    say("clone 1 e");
    CHECK(!strcmp(text, "tile 1: does not know that\r\nerror: 1 failed\r\n"));
    say("clone 1");
    CHECK(!strcmp(text, "tile 1: does not know that\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_OK;

    /* clone: how far */
    fake[1].clone[0] = CLONE_RUNNING;
    fake[1].clone[1] = PORT_E;
    fake[1].clone[2] = CLONE_AT_WRITE;
    fake[1].clone[3] = CLONE_ERR_NONE;
    put32(fake[1].clone + 4, 4096);
    put32(fake[1].clone + 8, 41288);
    say("clone 1");
    CHECK(!strcmp(text, "tile 1: clone running port E step write error none 4096 41288\r\nok\r\n"));
    CHECK_EQ(fake[1].op, OP_CLONE);
    CHECK_EQ(fake[1].arg_len, 0);
    say("clone 2");                     /* it never ran one */
    CHECK(!strcmp(text, "tile 2: clone never port W step none error none 0 0\r\nok\r\n"));

    /* every word, and numbers no word is known for */
    for (uint8_t i = 0; i < 6; i++) {
        fake[1].clone[0] = i;
        say("clone 1");
        sprintf(line, "tile 1: clone %s port E step write", state[i]);
        CHECK(said(line));
    }
    fake[1].clone[0] = CLONE_FAILED;
    for (uint8_t i = 0; i < 9; i++) {
        fake[1].clone[2] = i;
        say("clone 1");
        sprintf(line, "clone failed port E step %s error none", stage[i]);
        CHECK(said(line));
    }
    for (uint8_t i = 0; i < 7; i++) {
        fake[1].clone[3] = i;
        say("clone 1");
        sprintf(line, "step ? error %s 4096 41288\r\n", error[i]);
        CHECK(said(line));
    }
    fake[1].clone[1] = 9;
    say("clone 1");
    CHECK(said(" port - "));

    /* not while the cable is quiet */
    say("quiet 1000");
    say("clone 1 e");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));
    say("call 1 e");
    CHECK(!strcmp(text, "error: the cable is quiet\r\n"));
}

/* Nobody takes the MIDI or reads the console: the oldest is kept, the rest
 * counted. */
/* `fw <who> write <offset> <hex>` */
static void write_line(char *out, const char *who, uint32_t offset, const uint8_t *data, uint32_t n)
{
    int at = sprintf(out, "fw %s write %u ", who, (unsigned)offset);

    for (uint32_t i = 0; i < n; i++)
        at += sprintf(out + at, "%02x", data[i]);
}

static void firmware(void)
{
    char line[HUB_LINE_MAX + 40], who[16];
    uint8_t data[FW_CHUNK + 4];

    start(3);
    settle();
    for (size_t i = 0; i < sizeof data; i++)
        data[i] = (uint8_t)(0xA0 + 7 * i);

    /* what runs where */
    uint8_t *d = fake[0].fw_info;
    d[0] = FW_SLOT_A;
    d[1] = FW_GOOD;
    d[2] = FW_NEW;
    d[3] = FW_F_OTHER_VALID | FW_F_STAGED;
    put16(d + 4, 0x0001);
    put32(d + 6, 0x1a2b3c4d);
    put32(d + 10, 0x55667788);
    d = fake[1].fw_info;
    d[0] = FW_SLOT_B;
    d[1] = FW_TRIED;
    d[2] = FW_PARTIAL;
    d[3] = FW_F_OPEN;
    put16(d + 4, 0x0102);
    put32(d + 6, 0x0badf00d);
    put32(d + 10, 0x12345678);          /* not valid: not shown */
    put32(d + 14, 4800);

    say("fw 0");
    CHECK(!strcmp(text, "tile 0: runs a good 0001 1a2b3c4d, other new 55667788, staged\r\nok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[0].id);
    CHECK_EQ(cmds[0].op, OP_FW_INFO);
    CHECK_EQ(cmds[0].arg_len, 0);
    say("fw all");
    CHECK(!strcmp(text, "tile 0: runs a good 0001 1a2b3c4d, other new 55667788, staged\r\n"
                        "tile 1: runs b tried 0102 0badf00d, other partial -, receiving at 4800\r\n"
                        "tile 2: runs a none 0000 00000000, other none -\r\nok\r\n"));
    CHECK_EQ(ncmds, 3);

    /* a new program: how long it is */
    say("fw 1 begin 15120");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[1].id);
    CHECK_EQ(cmds[0].op, OP_FW_BEGIN);
    CHECK_EQ(cmds[0].arg_len, 4);
    CHECK_EQ(get32(cmds[0].arg), 15120);

    /* a piece of it. The longest line there is: a tile by its ID, the
     * last piece of the largest image */
    snprintf(who, sizeof who, "%08x", (unsigned)fake[1].id);
    write_line(line, who, FW_IMAGE_MAX - FW_CHUNK, data, FW_CHUNK);
    CHECK_EQ(strlen(line), 121);
    CHECK(strlen(line) <= HUB_LINE_MAX);
    fake[1].fw_next = FW_IMAGE_MAX;
    say(line);
    snprintf(line, sizeof line, "tile 1: at %u\r\nok\r\n", (unsigned)FW_IMAGE_MAX);
    CHECK(!strcmp(text, line));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[1].id);
    CHECK_EQ(cmds[0].op, OP_FW_WRITE);
    CHECK_EQ(cmds[0].arg_len, 4 + FW_CHUNK);
    CHECK_EQ(get32(cmds[0].arg), FW_IMAGE_MAX - FW_CHUNK);
    CHECK(!memcmp(cmds[0].arg + 4, data, FW_CHUNK));
    CHECK(!memcmp(fake[1].arg + 4, data, FW_CHUNK));

    /* the shortest; capital letters will do */
    fake[1].fw_next = 52;
    say("fw 1 write 48 DEadBEef");
    CHECK(!strcmp(text, "tile 1: at 52\r\nok\r\n"));
    CHECK_EQ(cmds[0].arg_len, 8);
    CHECK_EQ(get32(cmds[0].arg), 48);
    CHECK_EQ(get32(cmds[0].arg + 4), 0xefbeadde);

    /* the tile does not take it: it says where it is */
    fake[1].status = ST_BAD_ARG;
    fake[1].fw_next = 96;
    say("fw 1 write 48 00112233");
    CHECK(!strcmp(text, "tile 1: value not allowed, at 96\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_FAILED;
    fake[1].fw_next = 0;
    say("fw 1 write 96 00112233");
    CHECK(!strcmp(text, "tile 1: failed, at 0\r\nerror: 1 failed\r\n"));
    /* a tile that knows nothing of all this sends no place */
    fake[1].status = ST_UNKNOWN;
    say("fw 1 write 96 00112233");
    CHECK(!strcmp(text, "tile 1: does not know that\r\nerror: 1 failed\r\n"));
    say("fw 1");
    CHECK(!strcmp(text, "tile 1: does not know that\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_BUSY;
    say("fw 1 begin 15120");
    CHECK(!strcmp(text, "tile 1: busy\r\nerror: 1 failed\r\n"));

    /* a piece that gets lost on the way, and its reply too: sent again
     * with the same counter, written once */
    fake[1].status = ST_OK;
    fake[1].fw_next = 100;
    fake[1].deaf = 1;
    fake[1].mute = 1;
    fake[1].runs = 0;
    say("fw 1 write 96 00112233");
    CHECK(!strcmp(text, "tile 1: at 100\r\nok\r\n"));
    CHECK_EQ(ncmds, 3);
    CHECK(cmds[0].counter == cmds[1].counter && cmds[1].counter == cmds[2].counter);
    CHECK_EQ(cmds[2].arg_len, 8);
    CHECK_EQ(fake[1].runs, 1);

    /* all of it is there */
    fake[1].fw_next = 0;
    say("fw 1 commit");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].op, OP_FW_COMMIT);
    CHECK_EQ(cmds[0].arg_len, 0);
    /* ... or not */
    fake[1].status = ST_BAD_ARG;
    fake[1].fw_next = 4800;
    say("fw 1 commit");
    CHECK(!strcmp(text, "tile 1: value not allowed, at 4800\r\nerror: 1 failed\r\n"));
    fake[1].status = ST_OK;

    /* the new program runs and is to stay */
    say("fw 2 confirm");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(ncmds, 1);
    CHECK_EQ(cmds[0].target, fake[2].id);
    CHECK_EQ(cmds[0].op, OP_FW_CONFIRM);
    CHECK_EQ(cmds[0].arg_len, 0);
    fake[0].status = ST_FAILED;
    say("fw all confirm");
    CHECK(!strcmp(text, "tile 0: failed\r\nerror: 1 failed\r\n"));
    CHECK_EQ(ncmds, 3);
    CHECK_EQ(cmds[2].op, OP_FW_CONFIRM);
    fake[0].status = ST_OK;

    /* what cannot be asked: nothing goes out */
    static const char *const bad[] = {
        "fw", "fw 1 frob", "fw 1 begin", "fw 1 begin x", "fw 1 begin -4", "fw 1 write",
        "fw 1 write 0", "fw 1 write x 00112233", "fw 1 write -4 00112233",
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        say(bad[i]);
        CHECK(!strcmp(text, "error: usage: fw <tile|all|hub> [begin <length> | "
                            "write <offset> <hex> | commit | confirm]\r\n"));
        CHECK_EQ(ncmds, 0);
    }
    write_line(line, "1", 0, data, FW_CHUNK + 4);
    static const char *const odd[] = {
        "fw 1 write 0 001122", "fw 1 write 0 0011223", "fw 1 write 0 0011223g",
        "fw 1 write 0 00112233445566", "fw 1 write 0 0x112233",
    };
    for (size_t i = 0; i <= sizeof odd / sizeof odd[0]; i++) {
        say(i < sizeof odd / sizeof odd[0] ? odd[i] : line);
        CHECK(!strcmp(text, "error: write takes 4 to 48 bytes, a multiple of 4, as hex digits\r\n"));
        CHECK_EQ(ncmds, 0);
    }
    say("fw all begin 15120");
    CHECK(!strcmp(text, "error: a new program goes to one tile at a time\r\n"));
    say("fw all write 0 00112233");
    CHECK(!strcmp(text, "error: a new program goes to one tile at a time\r\n"));
    say("fw all commit");
    CHECK(!strcmp(text, "error: a new program goes to one tile at a time\r\n"));
    say("fw 9");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    say("fw 9 commit");
    CHECK(!strcmp(text, "error: no such tile\r\n"));
    CHECK_EQ(ncmds, 0);

    /* what the tiles say of themselves */
    fake[0].flags = INFO_CALIBRATED | INFO_SLOT_B | INFO_TRIAL;
    fake[1].flags = INFO_STAGED;
    settle();
    say("tiles");
    CHECK(said(" fw 0003 calibrated trial\r\n"));
    CHECK(said(" fw 0003 staged\r\n"));
    say("info 0");
    CHECK(said("firmware 0003, 8 x 5 keys, calibrated trial\r\n"));

    /* no tiles */
    start(0);
    say("fw all");
    CHECK(!strcmp(text, "error: no tiles\r\n"));
}

static flashsim_t chip;
static uint8_t image[8192];

/* Send image[0..length) to the hub itself, in pieces of `piece` bytes. */
static void send_hub_image(uint32_t length, uint32_t piece)
{
    char line[HUB_LINE_MAX + 1], want[64];

    for (uint32_t at = 0; at < length; at += piece) {
        uint32_t n = length - at < piece ? length - at : piece;

        write_line(line, "hub", at, image + at, n);
        say(line);
        snprintf(want, sizeof want, "hub: at %u\r\nok\r\n", (unsigned)(at + n));
        CHECK(!strcmp(text, want));
        CHECK_EQ(ncmds, 0);             /* none of this is the tiles' business */
    }
}

/* The hub's own program: `fw hub` does at once what a tile does on command. */
static void firmware_hub(void)
{
    const uint32_t len_a = 3000, len_b = 4000;
    char want[200];
    uint32_t crc_a, crc_b, t0;
    bool trial;

    /* a hub that was not told where its program is */
    start(1);
    settle();
    say("fw hub");
    CHECK(!strcmp(text, "hub: does not know that\r\nerror: 1 failed\r\n"));
    say("fw hub begin 4000");
    CHECK(!strcmp(text, "hub: does not know that\r\nerror: 1 failed\r\n"));
    say("fw hub write 0 00112233");
    CHECK(!strcmp(text, "hub: does not know that\r\nerror: 1 failed\r\n"));
    say("fw hub commit");
    CHECK(!strcmp(text, "hub: does not know that\r\nerror: 1 failed\r\n"));
    say("fw hub confirm");
    CHECK(!strcmp(text, "hub: does not know that\r\nerror: 1 failed\r\n"));

    /* as it comes from the factory: a program in slot A, nothing else */
    flashsim_init(&chip, 7);
    fw_flash_t flash = flashsim_flash(&chip);
    flashsim_image(image, len_a, KIND_HUB, FW_SLOT_A, 0x0001, SIM_ACT_RUN, 1);
    flashsim_put(&chip, FW_SLOT_A, image, len_a);
    crc_a = get32(image + len_a - 4);
    hub_set_flash(&h, &flash, FW_SLOT_A);
    say("fw hub");
    snprintf(want, sizeof want, "hub: runs a none 0001 %08x, other none -\r\nok\r\n", (unsigned)crc_a);
    CHECK(!strcmp(text, want));
    say("fw hub confirm");              /* nothing to confirm */
    CHECK(!strcmp(text, "ok\r\n"));

    /* a new one for slot B */
    flashsim_image(image, len_b, KIND_HUB, FW_SLOT_B, 0x0002, SIM_ACT_RUN, 2);
    crc_b = get32(image + len_b - 4);
    say("fw hub begin 5");
    CHECK(!strcmp(text, "hub: value not allowed\r\nerror: 1 failed\r\n"));
    say("fw hub begin 4000");
    CHECK(!strcmp(text, "ok\r\n"));
    say("fw hub");
    snprintf(want, sizeof want,
             "hub: runs a none 0001 %08x, other partial -, receiving at 0\r\nok\r\n", (unsigned)crc_a);
    CHECK(!strcmp(text, want));
    send_hub_image(960, FW_CHUNK);
    /* the same piece again, a commit too early: where the hub is */
    say("fw hub write 912 00112233");
    CHECK(!strcmp(text, "hub: value not allowed, at 960\r\nerror: 1 failed\r\n"));
    say("fw hub commit");
    CHECK(!strcmp(text, "hub: value not allowed, at 960\r\nerror: 1 failed\r\n"));
    say("fw hub");
    CHECK(said(", other partial -, receiving at 960\r\n"));
    memmove(image, image + 960, len_b - 960);
    char line[HUB_LINE_MAX + 1];
    for (uint32_t at = 960; at < len_b; at += 20) {     /* in smaller pieces from here */
        write_line(line, "hub", at, image + at - 960, 20);
        say(line);
        snprintf(want, sizeof want, "hub: at %u\r\nok\r\n", (unsigned)(at + 20));
        CHECK(!strcmp(text, want));
    }
    say("fw hub commit");
    CHECK(!strcmp(text, "ok\r\n"));
    say("fw hub commit");               /* asked twice: still so */
    CHECK(!strcmp(text, "ok\r\n"));
    say("fw hub");
    snprintf(want, sizeof want, "hub: runs a none 0001 %08x, other new %08x, staged\r\nok\r\n",
             (unsigned)crc_a, (unsigned)crc_b);
    CHECK(!strcmp(text, want));
    CHECK_EQ(chip.stray, 0);
    CHECK_EQ(chip.rewrites, 0);
    run(FW_TRIAL_MS + 1000);
    CHECK_EQ(acts, 0);                  /* not on trial: no restart */
    CHECK_EQ(ncmds, 0);

    /* the hub restarts, and the bootloader starts the new one: on trial */
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_B);
    CHECK(trial);
    hub_init(&h, UID, NULL, 0, now);
    hub_set_flash(&h, &flash, FW_SLOT_B);
    t0 = now;
    clear();
    say("fw hub");
    snprintf(want, sizeof want, "hub: runs b tried 0002 %08x, other none %08x\r\nok\r\n",
             (unsigned)crc_b, (unsigned)crc_a);
    CHECK(!strcmp(text, want));
    say("fw hub begin 4000");           /* no new program while this one is on trial */
    CHECK(!strcmp(text, "hub: busy\r\nerror: 1 failed\r\n"));
    /* nobody confirms it: a restart, once, and the bootloader takes the old one */
    clear();
    run(t0 + FW_TRIAL_MS - 1 - now);
    CHECK_EQ(acts, 0);
    run(1);
    CHECK_EQ(acts, HUB_ACT_REBOOT);
    clear();
    run(5000);
    CHECK_EQ(acts, 0);
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_A);
    CHECK(!trial);

    /* the same again, and this time somebody confirms it */
    flashsim_trailer(&chip, FW_SLOT_B, FW_TRIED, 1);
    hub_init(&h, UID, NULL, 0, now);
    hub_set_flash(&h, &flash, FW_SLOT_B);
    run(FW_TRIAL_MS - 500);
    say("fw hub confirm");
    CHECK(!strcmp(text, "ok\r\n"));
    clear();
    run(5000);
    CHECK_EQ(acts, 0);
    say("fw hub");
    snprintf(want, sizeof want, "hub: runs b good 0002 %08x, other none %08x\r\nok\r\n",
             (unsigned)crc_b, (unsigned)crc_a);
    CHECK(!strcmp(text, want));
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_B);
    CHECK(!trial);

    /* a tile's program is not for the hub: all of it goes in, and commit says no */
    flashsim_image(image, len_a, KIND_TILE, FW_SLOT_A, 0x0003, SIM_ACT_RUN, 3);
    say("fw hub begin 3000");
    CHECK(!strcmp(text, "ok\r\n"));
    send_hub_image(len_a, FW_CHUNK);
    say("fw hub commit");
    CHECK(!strcmp(text, "hub: failed, at 0\r\nerror: 1 failed\r\n"));
    say("fw hub");                      /* a whole image, and nothing the bootloader would start */
    snprintf(want, sizeof want, "hub: runs b good 0002 %08x, other partial %08x\r\nok\r\n",
             (unsigned)crc_b, (unsigned)get32(image + len_a - 4));
    CHECK(!strcmp(text, want));
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_B);

    /* the flash fails under a write: that update is over, the next can begin */
    flashsim_image(image, len_a, KIND_HUB, FW_SLOT_A, 0x0003, SIM_ACT_RUN, 3);
    say("fw hub begin 3000");
    send_hub_image(96, FW_CHUNK);
    chip.fail_at = 1;
    write_line(line, "hub", 96, image + 96, FW_CHUNK);
    say(line);
    CHECK(!strcmp(text, "hub: failed, at 0\r\nerror: 1 failed\r\n"));
    say(line);
    CHECK(!strcmp(text, "hub: failed, at 0\r\nerror: 1 failed\r\n"));
    say("fw hub begin 3000");
    CHECK(!strcmp(text, "ok\r\n"));
    send_hub_image(len_a, FW_CHUNK);
    say("fw hub commit");
    CHECK(!strcmp(text, "ok\r\n"));
    CHECK_EQ(fw_boot_choose(&flash, &trial), FW_SLOT_A);
    CHECK(trial);
    CHECK_EQ(chip.stray, 0);
    CHECK_EQ(chip.rewrites, 0);
}

static void overflow(void)
{
    start(1);
    settle();
    hold_midi = true;
    for (int i = 0; i < 200; i++) {
        note(0, 0, true, 1000);
        note(0, 0, false, 1000);
    }
    CHECK_EQ(h.midi_count, HUB_MIDI_LEN);
    CHECK_EQ(h.stats.midi_lost, 400 - HUB_MIDI_LEN);
    hold_midi = false;
    drain();
    CHECK_EQ(nmidi, HUB_MIDI_LEN);
    CHECK_MIDI(0, 0x90, 48, notes_velocity(&h.set, 1000));
    CHECK_MIDI(HUB_MIDI_LEN - 1, 0x80, 48, notes_velocity(&h.set, 1000));
    clear();
    note(0, 0, true, 1000);     /* and it carries on */
    drain();
    CHECK_EQ(nmidi, 1);

    hold_text = true;
    for (int i = 0; i < 10; i++) {
        hub_console_rx(&h, (const uint8_t *)"help\n", 5, now);
        step();
    }
    CHECK_EQ(h.out_count, HUB_OUT_LEN);
    CHECK(h.stats.out_lost > 0);
    hold_text = false;
    clear();
    drain();
    CHECK_EQ(ntext, HUB_OUT_LEN);
    CHECK(!strncmp(text, "tiles | grid", 12));
    say("stats");
    CHECK(said(" characters dropped\r\n"));
    CHECK(ends("ok"));
}

int main(void)
{
    RUN(table);
    RUN(grid_line);
    RUN(grid_3x3);
    RUN(grid_problems);
    RUN(notes);
    RUN(same_pitch);
    RUN(state_heals);
    RUN(aftertouch);
    RUN(mpe_zone);
    RUN(mpe_channels);
    RUN(mpe_tuning);
    RUN(mpe_pressure);
    RUN(mpe_panic);
    RUN(console_basics);
    RUN(rates);
    RUN(settings);
    RUN(commands);
    RUN(counters);
    RUN(broadcast);
    RUN(save);
    RUN(bootloader_flow);
    RUN(bridge);
    RUN(events_say_the_place);
    RUN(streams);
    RUN(depths);
    RUN(power_console);
    RUN(power_cycle);
    RUN(blank_console);
    RUN(firmware);
    RUN(firmware_hub);
    RUN(overflow);
    return T_DONE();
}
