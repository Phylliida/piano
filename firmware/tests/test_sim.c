/* Whole keyboards on the simulator (sim/sim.h): real tile and hub programs,
 * simulated cables, keys, flash and time. Each test builds a keyboard, does
 * what a player or a clumsy hand would do, and checks what the computer gets
 * (MIDI, console text) and what the programs believe. */
#include "sim.h"

#include "notes.h"
#include "t.h"

#include <stdarg.h>

static sim_t s;                         /* several hundred kilobytes: not for the stack */

#define H()   (&s.hub.h)
#define T(i)  (&s.tile[i].t)

/* The hub's entry for simulated tile i, or NULL. */
static hub_tile_t *HT(int i)
{
    return hub_find(H(), T(i)->node.id);
}

static bool alive(int i)
{
    return s.tile[i].n.powered && !s.tile[i].n.halted;
}

/* ------------------------------------------------------- watching cables --- */

#define UP_TYPES   8
#define NOTES_MAX  8192
#define UP(type)   ((type) - 0x20)

typedef struct {
    int tile;
    uint8_t counter, key;
    bool on;
    uint16_t speed;
} seen_note_t;

static struct {
    unsigned made[SIM_MAX_TILES][UP_TYPES];     /* upstream frames a tile sent of its own, by type */
    unsigned up[SIM_MAX_TILES][UP_TYPES];       /* ... and those that reached the hub */
    unsigned own;                       /* upstream frames that came back to the tile that made them */
    unsigned cmd_hub;                   /* CMD frames the hub sent */
    unsigned cmd_parent[SIM_MAX_TILES]; /* CMD frames a tile got on its parent port ... */
    unsigned cmd_other[SIM_MAX_TILES];  /* ... and on its other ports */
    uint8_t seen[SIM_MAX_TILES][256];   /* NOTE frames at the hub, by the tile's counter */
    unsigned dups;                      /* NOTE frames that reached the hub a second time */
    seen_note_t note[NOTES_MAX];        /* every NOTE frame that reached the hub, in order */
    int nnotes;
} tap;

static void tap_clear(void)
{
    memset(&tap, 0, sizeof tap);
}

static int tile_by_id(uint32_t id)
{
    for (int i = 0; i < s.ntiles; i++) {
        if (T(i)->node.id == id)
            return i;
    }
    return -1;
}

static void on_tap(void *ctx, int from, uint8_t from_port, int to, uint8_t to_port,
                   uint8_t type, const uint8_t *pl, uint8_t len)
{
    (void)ctx;
    (void)from_port;
    if (FT_IS_UPSTREAM(type) && len >= UP_HEAD_LEN && UP(type) < UP_TYPES) {
        int who = tile_by_id(get32(pl));
        if (who < 0)
            return;
        if (from == who)
            tap.made[who][UP(type)]++;
        if (to == who)
            tap.own++;
        if (to != SIM_HUB)
            return;
        tap.up[who][UP(type)]++;
        if (type == FT_NOTE && len >= NOTE_LEN) {
            const uint8_t *b = pl + UP_HEAD_LEN;
            if (tap.seen[who][b[0]]++)
                tap.dups++;
            if (tap.nnotes < NOTES_MAX) {
                seen_note_t *n = &tap.note[tap.nnotes++];
                n->tile = who;
                n->counter = b[0];
                n->key = b[1] & 0x7Fu;
                n->on = (b[1] & 0x80u) != 0;
                n->speed = get16(b + 2);
            }
        }
    } else if (type == FT_CMD) {
        if (from == SIM_HUB)
            tap.cmd_hub++;
        if (to >= 0) {
            if (to_port == T(to)->node.parent)
                tap.cmd_parent[to]++;
            else
                tap.cmd_other[to]++;
        }
    }
}

/* No upstream frame reached the hub more often than its tile sent it. */
static bool tap_no_extra(void)
{
    for (int i = 0; i < s.ntiles; i++) {
        for (int t = 0; t < UP_TYPES; t++) {
            if (tap.up[i][t] > tap.made[i][t])
                return false;
        }
    }
    return true;
}

/* Frames that have left any end of any cable. */
static unsigned long frames_sent(void)
{
    unsigned long n = 0;

    for (int c = 0; c < s.ncables; c++)
        n += s.cable[c].sent[0] + s.cable[c].sent[1];
    return n;
}

/* --------------------------------------------------------------- building --- */

static int hubcab;                      /* the hub's cable; its end 0 is the hub */
static int gw, gh;
static int place_u[SIM_MAX_TILES], place_v[SIM_MAX_TILES];     /* where each tile was put */
static int ecab[4][4], ncab[4][4];      /* the cable east of, and north of, tile (u, v) */

static void start(uint32_t seed)
{
    sim_init(&s, seed);
    s.tap = on_tap;
    tap_clear();
    hubcab = -1;
    gw = gh = 0;
}

/* w x h tiles, tile (u, v) being number u + w * v, cabled to all their
 * neighbours; the hub on a port of one of them that is on the outside.
 * `crossed` has a bit for each cable in the order they are made. */
static void grid_at(int w, int h, uint32_t crossed, int hub_tile, uint8_t hub_port)
{
    int bit = 0;

    gw = w;
    gh = h;
    for (int i = 0; i < w * h; i++) {
        int t = sim_add_tile(&s);
        place_u[t] = i % w;
        place_v[t] = i / w;
    }
    for (int v = 0; v < h; v++) {
        for (int u = 0; u < w; u++) {
            int i = u + w * v;
            ecab[u][v] = ncab[u][v] = -1;
            if (u + 1 < w)
                ecab[u][v] = sim_cable(&s, i, PORT_E, i + 1, PORT_W, (crossed >> bit++) & 1u);
            if (v + 1 < h)
                ncab[u][v] = sim_cable(&s, i, PORT_N, i + w, PORT_S, (crossed >> bit++) & 1u);
        }
    }
    hubcab = sim_cable(&s, SIM_HUB, 0, hub_tile, hub_port, (crossed >> bit) & 1u);
}

/* The same with the hub on the east port of the bottom right tile, where it
 * snaps on. */
static void grid(int w, int h, uint32_t crossed)
{
    grid_at(w, h, crossed, w - 1, PORT_E);
}

/* No tile offers more than the base rate, so every cable stays at it.
 * (Until a tile starts again.) For right after grid(). */
static void slow_cables(void)
{
    for (int i = 0; i < s.ntiles; i++) {
        for (uint8_t p = 0; p < TILE_PORTS; p++)
            T(i)->node.port[p].link.rate_max = RATE_BASE;
    }
}

/* ------------------------------------------------------ what should be so --- */

static int dist[SIM_MAX_TILES];         /* cables between a tile and the hub's tile; -1: no way */
static int min_u, min_v;                /* the lowest u and v among the tiles with a way */

/* Work those out from the cables that are plugged in and the tiles that run. */
static void distances(void)
{
    int todo[SIM_MAX_TILES], head = 0, count = 0;
    const sim_port_t *hp = &s.hub.port[0];

    for (int i = 0; i < s.ntiles; i++)
        dist[i] = -1;
    if (hp->cable >= 0 && s.cable[hp->cable].plugged) {
        int root = s.cable[hp->cable].node[!hp->end];
        if (alive(root)) {
            dist[root] = 0;
            todo[count++] = root;
        }
    }
    while (head < count) {
        int i = todo[head++];
        for (uint8_t p = 0; p < TILE_PORTS; p++) {
            const sim_port_t *sp = &s.tile[i].port[p];
            if (sp->cable < 0 || !s.cable[sp->cable].plugged)
                continue;
            int j = s.cable[sp->cable].node[!sp->end];
            if (j < 0 || !alive(j) || dist[j] >= 0)
                continue;
            dist[j] = dist[i] + 1;
            todo[count++] = j;
        }
    }
    min_u = min_v = 99;
    for (int i = 0; i < s.ntiles; i++) {
        if (dist[i] < 0)
            continue;
        if (place_u[i] < min_u) min_u = place_u[i];
        if (place_v[i] < min_v) min_v = place_v[i];
    }
}

/* Following parents from tile i ends at the hub, and soon. */
static bool reaches_hub(int i)
{
    for (int step = 0; step <= s.ntiles; step++) {
        i = sim_toward_hub(&s, i);
        if (i == SIM_HUB)
            return true;
        if (i < 0 || !alive(i))
            return false;
    }
    return false;                       /* round in a circle */
}

/* The keyboard has settled: every tile that has a way to the hub uses a
 * shortest one, and the hub has it on the grid where it lies on the table.
 * Tiles with no way know they have none. */
static void check_settled(void)
{
    distances();
    for (int i = 0; i < s.ntiles; i++) {
        if (!alive(i))
            continue;
        if (dist[i] < 0) {
            CHECK_EQ(T(i)->node.parent, PORT_NONE);
            continue;
        }
        CHECK(reaches_hub(i));
        CHECK_EQ(T(i)->node.parent_hops, dist[i]);

        const hub_tile_t *ht = HT(i);
        CHECK(ht != NULL);
        if (!ht)
            continue;
        CHECK(!ht->silent);
        CHECK(ht->placed);
        CHECK_EQ(ht->u, place_u[i] - min_u);
        CHECK_EQ(ht->v, place_v[i] - min_v);
        CHECK_EQ(ht->hops, dist[i]);
    }
    CHECK_EQ(H()->nproblems, 0);
}

/* The MIDI note a key should give, the keyboard being as it is now. */
static int pitch(int tile, int key)
{
    distances();
    return notes_note(&H()->set, place_u[tile] - min_u, place_v[tile] - min_v, (uint8_t)key);
}

/* ------------------------------------------------------------ the console --- */

/* Is there a line that is exactly `want` in what the hub printed? */
static bool has_line(const char *want)
{
    size_t n = strlen(want);

    for (const char *p = s.text, *e; (e = strstr(p, "\r\n")) != NULL; p = e + 2) {
        if ((size_t)(e - p) == n && !strncmp(p, want, n))
            return true;
    }
    return false;
}

static bool has_linef(const char *f, ...) __attribute__((format(printf, 1, 2)));
static bool has_linef(const char *f, ...)
{
    char line[160];
    va_list ap;

    va_start(ap, f);
    vsnprintf(line, sizeof line, f, ap);
    va_end(ap);
    return has_line(line);
}

static bool has_error(void)
{
    for (const char *p = s.text, *e; (e = strstr(p, "\r\n")) != NULL; p = e + 2) {
        if (!strncmp(p, "error: ", 7))
            return true;
    }
    return false;
}

/* Lines that start with `head`. */
static int lines_with(const char *head)
{
    size_t n = strlen(head);
    int count = 0;

    for (const char *p = s.text, *e; (e = strstr(p, "\r\n")) != NULL; p = e + 2) {
        if ((size_t)(e - p) >= n && !strncmp(p, head, n))
            count++;
    }
    return count;
}

/* Type a command and wait for its `ok` or `error`. Returns everything the
 * hub printed meanwhile; has_line() and friends look at the same text. */
static const char *say(const char *f, ...) __attribute__((format(printf, 1, 2)));
static const char *say(const char *f, ...)
{
    char line[HUB_LINE_MAX + 1];
    va_list ap;

    va_start(ap, f);
    vsnprintf(line, sizeof line, f, ap);
    va_end(ap);

    s.ntext = 0;
    s.text[0] = 0;
    sim_type(&s, line);
    sim_type(&s, "\r");
    for (int ms = 0; ms < 8000 && !has_line("ok") && !has_error(); ms++)
        sim_run(&s, 1);
    return s.text;
}

/* That, and the answer has to be a plain `ok`. */
#define SAY_OK(...)  do { say(__VA_ARGS__); CHECK(has_line("ok")); CHECK(!has_error()); } while (0)

/* ------------------------------------------------------------------- MIDI --- */

static void midi_clear(void)
{
    s.nmidi = 0;
}

/* Messages of one kind (0x90: note on, 0x80: off, 0xA0: aftertouch) for one
 * note; note < 0: for any. */
static int midi_count(uint8_t kind, int note)
{
    int n = 0;

    for (int i = 0; i < s.nmidi; i++) {
        if ((s.midi[i][0] & 0xF0u) == kind && (note < 0 || s.midi[i][1] == note))
            n++;
    }
    return n;
}

/* The last such message's second data byte (velocity, pressure); -1: none. */
static int midi_last(uint8_t kind, int note)
{
    for (int i = s.nmidi - 1; i >= 0; i--) {
        if ((s.midi[i][0] & 0xF0u) == kind && (note < 0 || s.midi[i][1] == note))
            return s.midi[i][2];
    }
    return -1;
}

/* How many notes sound after all the messages so far. -1 if a note was
 * started twice without a stop between, or stopped when it was not on: a
 * synth would not mind, but the hub should never send that. */
static int midi_sounding(void)
{
    bool on[128] = { false };
    int n = 0;

    if (s.nmidi == SIM_MIDI_MAX)
        return -1;                      /* the log is full: not everything is in it */
    for (int i = 0; i < s.nmidi; i++) {
        uint8_t kind = s.midi[i][0] & 0xF0u, note = s.midi[i][1] & 0x7Fu;
        if (kind == 0x90) {
            if (on[note])
                return -1;
            on[note] = true;
        } else if (kind == 0x80) {
            if (!on[note])
                return -1;
            on[note] = false;
        }
    }
    for (int i = 0; i < 128; i++)
        n += on[i];
    return n;
}

/* Notes the hub believes are sounding. */
static int hub_holding(void)
{
    int n = 0;

    for (int i = 0; i < 128; i++)
        n += H()->held[i] != 0;
    return n;
}

/* ------------------------------------------------------------------- keys --- */

#define FLOOR  65535

static void press(int tile, int key, uint32_t ms)
{
    sim_move(&s, tile, key, FLOOR, ms);
}

static void lift(int tile, int key, uint32_t ms)
{
    sim_move(&s, tile, key, 0, ms);
}

/* Somebody plays for `ms`: on every tile `key` goes down and up again
 * every 400 ms, the tiles one after another. Then all of them are let go
 * and the last notes get time to arrive. */
static void play(uint32_t ms, int key)
{
    for (uint32_t t = 0; t < ms; t++) {
        for (int i = 0; i < s.ntiles; i++) {
            uint32_t at = (t + 400u - 40u * (uint32_t)i) % 400u;
            if (at == 0)
                press(i, key, 10);
            else if (at == 120)
                lift(i, key, 10);
        }
        sim_run(&s, 1);
    }
    for (int i = 0; i < s.ntiles; i++)
        lift(i, key, 10);
    sim_run(&s, 350);
}

/* ============================================================== the tests === */

/* One tile on the hub, with either kind of cable. */
static void one_tile(bool crossed)
{
    start(crossed ? 11 : 12);
    grid(1, 1, crossed);
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(H()->width, 1);
    CHECK_EQ(H()->height, 1);
    CHECK_EQ(hub_root(H()), T(0)->node.id);
    /* the two ends found the way round that works for this cable */
    CHECK_EQ(s.hub.port[0].swapped != s.tile[0].port[PORT_E].swapped, !crossed);
    /* the tile's other ports go on looking and find nobody */
    CHECK(!T(0)->node.port[PORT_W].link.up);
    CHECK(!T(0)->node.port[PORT_N].link.up);
    CHECK(!T(0)->node.port[PORT_S].link.up);

    /* the south-west key is C3; one up is a fifth above */
    midi_clear();
    press(0, 0, 20);
    sim_run(&s, 100);
    CHECK_EQ(midi_count(0x90, 48), 1);
    CHECK_EQ(midi_count(0x90, -1), 1);
    lift(0, 0, 20);
    press(0, 1, 20);
    sim_run(&s, 100);
    CHECK_EQ(midi_count(0x80, 48), 1);
    CHECK_EQ(midi_count(0x90, 55), 1);
    lift(0, 1, 20);
    sim_run(&s, 100);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(hub_holding(), 0);

    SAY_OK("tiles");
    CHECK(has_line("1 tile"));
    SAY_OK("grid");
    CHECK(has_line("hub on tile 0"));
    CHECK(has_line("1 x 1"));
    CHECK_EQ(tap.dups, 0);
    CHECK_EQ(tap.own, 0);
}

static void one_tile_crossed_cable(void)
{
    one_tile(true);
}

static void one_tile_straight_cable(void)
{
    one_tile(false);
}

/* Four tiles in a row, cables of both kinds between them. */
static void row_with_mixed_cables(void)
{
    start(21);
    grid(4, 1, 0x0A);           /* straight, crossed, straight; the hub's is crossed */
    sim_run(&s, 3500);
    check_settled();
    CHECK_EQ(H()->width, 4);
    CHECK_EQ(H()->height, 1);
    CHECK_EQ(T(0)->node.parent, PORT_E);
    CHECK_EQ(T(0)->node.parent_hops, 3);

    /* every tile's south-west key: a major third higher from tile to tile */
    midi_clear();
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(pitch(i, 0), 48 + 4 * i);
        press(i, 0, 20);
        sim_run(&s, 100);
        CHECK_EQ(midi_count(0x90, 48 + 4 * i), 1);
        lift(i, 0, 20);
        sim_run(&s, 100);
        CHECK_EQ(midi_count(0x80, 48 + 4 * i), 1);
    }
    CHECK_EQ(midi_count(0x90, -1), 4);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(tap.dups, 0);
    CHECK_EQ(tap.own, 0);
    CHECK(tap_no_extra());
}

/* Nine tiles in a square, every neighbour cabled to every neighbour: twelve
 * cables where eight would do. The tiles make a tree of it. */
static void square_of_nine(void)
{
    start(31);
    grid(3, 3, 0x0B5A);
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(H()->width, 3);
    CHECK_EQ(H()->height, 3);
    CHECK_EQ(T(0)->node.parent_hops, 2);        /* (0, 0): two tiles from the hub's */
    CHECK_EQ(T(6)->node.parent_hops, 4);        /* (0, 2): the far corner */

    SAY_OK("tiles");
    CHECK(has_line("9 tiles"));
    SAY_OK("grid");
    CHECK(has_line("3 x 3"));
    CHECK_EQ(lines_with("problem"), 0);
    CHECK_EQ(lines_with("unplaced"), 0);

    /* A quiet second, every tile's south-west key played (the top row's
     * other keys are above MIDI's highest note): nothing comes back to its
     * maker, nothing arrives twice. */
    tap_clear();
    midi_clear();
    for (int i = 0; i < 9; i++)
        press(i, 0, 15);
    sim_run(&s, 500);
    for (int i = 0; i < 9; i++)
        lift(i, 0, 15);
    sim_run(&s, 500);
    CHECK_EQ(tap.own, 0);
    CHECK_EQ(tap.dups, 0);
    CHECK(tap_no_extra());
    CHECK_EQ(tap.nnotes, 18);
    for (int i = 0; i < 9; i++) {
        CHECK_EQ(tap.up[i][UP(FT_NOTE)], 2);
        CHECK_EQ(pitch(i, 0), 48 + 4 * place_u[i] + 35 * place_v[i]);
        CHECK_EQ(midi_count(0x90, pitch(i, 0)), 1);
        CHECK_EQ(midi_count(0x80, pitch(i, 0)), 1);
        CHECK(tap.up[i][UP(FT_STATE)] >= 9);
        CHECK(tap.up[i][UP(FT_INFO)] >= 1);
    }
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
    CHECK_EQ(H()->stats.notes_old, 0);
    CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);

    /* The top right key of the top right tile would be far above MIDI's
     * highest note: the hub follows it and sends nothing. */
    midi_clear();
    CHECK_EQ(pitch(8, 39), -1);
    press(8, 39, 15);
    sim_run(&s, 150);
    CHECK(KEY_BIT(HT(8)->on, 39));
    lift(8, 39, 15);
    sim_run(&s, 150);
    CHECK(!KEY_BIT(HT(8)->on, 39));
    CHECK_EQ(s.nmidi, 0);

    /* A command for each tile: nine frames from the hub, and each tile gets
     * each of them once from its parent, whoever it is for. */
    tap_clear();
    SAY_OK("ping all");
    CHECK_EQ(lines_with("tile "), 9);
    CHECK_EQ(tap.cmd_hub, 9);
    for (int i = 0; i < 9; i++) {
        CHECK_EQ(tap.cmd_parent[i], 9);
        CHECK_EQ(tap.up[i][UP(FT_REPLY)], 1);
    }
    CHECK_EQ(H()->stats.no_answer, 0);
}

/* Cables come out and go back in while somebody plays. One key far from the
 * hub stays down through all of it and must sound through all of it. */
static void cables_pulled_while_playing(void)
{
    static const struct {
        int u, v;
        bool north;
    } pull[] = {
        { 1, 0, false },        /* between the hub's tile and its west neighbour */
        { 2, 0, true },         /* the hub's tile's other cable */
        { 0, 0, false },        /* the held key's tile loses its way east */
        { 1, 1, true },         /* in the middle */
        { 0, 1, true },         /* a cable the tree may not even use */
    };

    start(41);
    grid(3, 3, 0x1A53);
    sim_run(&s, 4000);
    check_settled();

    midi_clear();
    tap_clear();
    int held = pitch(0, 12);
    press(0, 12, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_count(0x90, held), 1);

    for (size_t i = 0; i < sizeof pull / sizeof pull[0]; i++) {
        int c = pull[i].north ? ncab[pull[i].u][pull[i].v] : ecab[pull[i].u][pull[i].v];

        sim_unplug(&s, c);
        play(1500, 0);
        check_settled();        /* a tree again, by the shortest ways there are now */
        CHECK_EQ(H()->width, 3);
        CHECK_EQ(H()->height, 3);
        CHECK_EQ(midi_sounding(), 1);

        sim_plug(&s, c);
        play(1500, 0);
        check_settled();        /* and the shortest ways are the old ones again */
        CHECK_EQ(midi_sounding(), 1);

        /* the held key never stopped */
        CHECK_EQ(midi_count(0x90, held), 1);
        CHECK_EQ(midi_count(0x80, held), 0);
    }
    CHECK_EQ(hub_holding(), 1);
    CHECK_EQ(H()->stats.silent, 0);     /* no tile was ever out of touch for half a second */
    CHECK_EQ(tap.dups, 0);
    CHECK(tap_no_extra());

    lift(0, 12, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_count(0x80, held), 1);
    CHECK_EQ(midi_sounding(), 0);
}

/* The hub's own cable comes out: every note stops. Back in: the keys still
 * down sound again. */
static void hub_cable_pulled(void)
{
    start(43);
    grid(2, 2, 0x06);
    sim_run(&s, 3500);
    check_settled();

    midi_clear();
    int a = pitch(0, 12), b = pitch(3, 30);
    press(0, 12, 20);
    press(3, 30, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 2);

    sim_unplug(&s, hubcab);
    sim_run(&s, 1000);
    CHECK_EQ(midi_count(0x80, a), 1);
    CHECK_EQ(midi_count(0x80, b), 1);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(hub_holding(), 0);
    check_settled();                    /* nobody has a way, and every tile knows */
    CHECK_EQ(hub_root(H()), ID_NONE);

    sim_plug(&s, hubcab);
    sim_run(&s, 2500);
    check_settled();
    /* the notes come back at a middling strength: nobody saw how hard they were hit */
    CHECK_EQ(midi_count(0x90, a), 2);
    CHECK_EQ(midi_count(0x90, b), 2);
    CHECK_EQ(midi_last(0x90, a), 64);
    CHECK_EQ(midi_sounding(), 2);

    lift(0, 12, 20);
    lift(3, 30, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(tap.dups, 0);
}

/* A column of the keyboard is pulled off: its notes stop, later the hub
 * forgets its tiles and the grid is the two columns left. Put back, it is
 * the old keyboard again. */
static void column_pulled_off(void)
{
    start(45);
    grid(3, 3, 0x0F0F);
    sim_run(&s, 4000);
    check_settled();

    midi_clear();
    int far = pitch(3, 12), near = pitch(5, 12);
    press(3, 12, 20);           /* (0, 1), about to go */
    press(5, 12, 20);           /* (2, 1), staying */
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 2);

    for (int v = 0; v < 3; v++)
        sim_unplug(&s, ecab[0][v]);
    sim_run(&s, 800);
    CHECK(HT(3) != NULL && HT(3)->silent);
    CHECK_EQ(midi_count(0x80, far), 1);
    CHECK_EQ(midi_count(0x80, near), 0);
    CHECK_EQ(midi_sounding(), 1);

    sim_run(&s, 3000);
    CHECK(HT(0) == NULL);
    CHECK(HT(3) == NULL);
    CHECK(HT(6) == NULL);
    check_settled();            /* the six that are left, one column further west now */
    CHECK_EQ(H()->width, 2);
    CHECK_EQ(H()->height, 3);
    CHECK_EQ(HT(5)->u, 1);
    SAY_OK("tiles");
    CHECK(has_line("6 tiles"));

    /* The staying key keeps the note it started with. Pressed again it is
     * a key of the smaller keyboard: 8 columns further west, 4 steps lower. */
    CHECK_EQ(midi_count(0x80, near), 0);
    lift(5, 12, 20);
    sim_run(&s, 150);
    CHECK_EQ(midi_count(0x80, near), 1);
    press(5, 12, 20);
    sim_run(&s, 150);
    CHECK_EQ(pitch(5, 12), near - 4);
    CHECK_EQ(midi_count(0x90, near - 4), 1);
    lift(5, 12, 20);
    sim_run(&s, 150);

    for (int v = 0; v < 3; v++)
        sim_plug(&s, ecab[0][v]);
    sim_run(&s, 2500);
    check_settled();
    CHECK_EQ(H()->width, 3);
    /* (0, 1)'s key was down all along */
    CHECK_EQ(midi_count(0x90, far), 2);
    CHECK_EQ(midi_last(0x90, far), 64);
    lift(3, 12, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(hub_holding(), 0);
    CHECK_EQ(tap.dups, 0);
}

/* The middle tile of nine loses power (pulled out with its cables). The
 * other eight go round it. It comes back with a key held down. */
static void tile_pulled_and_put_back(void)
{
    start(51);
    grid(3, 3, 0x0333);
    sim_run(&s, 4000);
    check_settled();

    midi_clear();
    tap_clear();
    int mid = pitch(4, 12), top = pitch(7, 10);
    CHECK(mid >= 0 && top >= 0 && mid != top);
    press(4, 12, 20);
    press(7, 10, 20);           /* (1, 2): its shortest way went through the middle */
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 2);

    sim_power(&s, 4, false);
    memset(tap.seen[4], 0, sizeof tap.seen[4]);         /* it will count its events from 0 again */
    play(1500, 0);
    check_settled();
    CHECK_EQ(H()->width, 3);
    CHECK_EQ(H()->height, 3);
    CHECK(HT(4) != NULL && HT(4)->silent);
    CHECK_EQ(midi_count(0x80, mid), 1);
    CHECK_EQ(midi_count(0x80, top), 0);
    CHECK_EQ(T(7)->node.parent_hops, 3);
    CHECK_EQ(midi_sounding(), 1);

    /* Back, the key still down. A tile that starts with a key down takes
     * that for the key's rest: no note, and none hangs. */
    sim_power(&s, 4, true);
    play(2000, 0);
    check_settled();
    CHECK_EQ(T(7)->node.parent_hops, 3);
    CHECK_EQ(midi_count(0x90, mid), 1);
    CHECK_EQ(midi_sounding(), 1);

    /* Let go, the tile learns where rest really is, and the key plays. */
    lift(4, 12, 20);
    sim_run(&s, 1500);
    press(4, 12, 20);
    sim_run(&s, 150);
    CHECK_EQ(midi_count(0x90, mid), 2);
    lift(4, 12, 20);
    lift(7, 10, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(hub_holding(), 0);
    CHECK_EQ(tap.dups, 0);
    CHECK(tap_no_extra());
}

/* The hub loses power and gets it back; restarts on command; keeps what was
 * saved and nothing else. */
static void hub_restarts(void)
{
    start(61);
    grid(2, 2, 0x09);
    sim_run(&s, 3500);
    check_settled();

    press(0, 12, 20);
    sim_run(&s, 200);
    CHECK_EQ(hub_holding(), 1);

    /* off for a third of a second */
    sim_power(&s, SIM_HUB, false);
    sim_run(&s, 300);
    midi_clear();
    sim_power(&s, SIM_HUB, true);
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(midi_count(0x90, pitch(0, 12)), 1);        /* the key that is still down */
    CHECK_EQ(midi_last(0x90, pitch(0, 12)), 64);
    CHECK_EQ(midi_sounding(), 1);
    CHECK_EQ(H()->stats.healed_on, 1);
    for (int i = 0; i < 4; i++)
        CHECK(T(i)->node.epoch >= 1);   /* every tile forgot the old hub first */

    /* off for a blink */
    sim_power(&s, SIM_HUB, false);
    sim_run(&s, 50);
    midi_clear();
    sim_power(&s, SIM_HUB, true);
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(midi_count(0x90, pitch(0, 12)), 1);
    CHECK_EQ(midi_sounding(), 1);

    /* a setting that is saved lasts; one that is not, does not */
    SAY_OK("set base 60");
    SAY_OK("save hub");
    CHECK_EQ(s.hub.n.saves, 1);
    SAY_OK("set stepa 5");
    midi_clear();
    SAY_OK("reboot hub");
    sim_run(&s, 3500);
    CHECK_EQ(s.hub.n.reboots, 1);
    check_settled();
    SAY_OK("get base");
    CHECK(has_line("base = 60"));
    SAY_OK("get stepa");
    CHECK(has_line("stepa = 4"));
    CHECK_EQ(midi_count(0x90, pitch(0, 12)), 1);
    CHECK_EQ(pitch(0, 12), 60 + 8 + 7);

    /* commands work after all that: the tiles forgot the old hub's counters */
    SAY_OK("ping all");
    CHECK_EQ(lines_with("tile "), 4);
    lift(0, 12, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 0);
}

/* How hard a key is hit, and the presses that are not notes. */
static void speeds(void)
{
    start(71);
    grid(1, 1, 1);
    sim_run(&s, 3000);
    check_settled();
    int n = pitch(0, 22);

    /* all the way down in half a second: as soft as playing gets */
    midi_clear();
    tap_clear();
    press(0, 22, 500);
    sim_run(&s, 600);
    CHECK_EQ(tap.nnotes, 1);
    CHECK(tap.note[0].on);
    CHECK_EQ(tap.note[0].key, 22);
    CHECK_NEAR(tap.note[0].speed, 200, 20);
    CHECK_NEAR(midi_last(0x90, n), 19, 2);
    lift(0, 22, 500);
    sim_run(&s, 600);
    CHECK_EQ(tap.nnotes, 2);
    CHECK(!tap.note[1].on);
    CHECK_NEAR(tap.note[1].speed, 200, 20);
    CHECK_NEAR(midi_last(0x80, n), 19, 2);

    /* in 10 ms: hard */
    press(0, 22, 10);
    sim_run(&s, 100);
    CHECK_EQ(tap.nnotes, 3);
    CHECK_NEAR(tap.note[2].speed, 10000, 1000);
    CHECK_NEAR(midi_last(0x90, n), 122, 3);
    lift(0, 22, 10);
    sim_run(&s, 100);
    CHECK_EQ(tap.nnotes, 4);
    CHECK_NEAR(tap.note[3].speed, 10000, 1000);

    /* in 2 ms: as hard as it gets */
    press(0, 22, 2);
    sim_run(&s, 100);
    CHECK_EQ(tap.nnotes, 5);
    CHECK_EQ(midi_last(0x90, n), 127);
    CHECK_EQ(midi_count(0x90, n), 3);

    /* Half way up and down again: the note is struck again, off then on. */
    midi_clear();
    sim_move(&s, 0, 22, FLOOR * 3 / 10, 20);
    sim_run(&s, 20);
    press(0, 22, 20);
    sim_run(&s, 100);
    CHECK_EQ(tap.nnotes, 7);
    CHECK(!tap.note[5].on);
    CHECK(tap.note[6].on);
    CHECK_NEAR(tap.note[5].speed, 3500, 500);
    CHECK_NEAR(tap.note[6].speed, 3500, 500);
    CHECK_EQ(s.nmidi, 2);
    CHECK_EQ(s.midi[0][0] & 0xF0, 0x80);
    CHECK_EQ(s.midi[1][0] & 0xF0, 0x90);
    CHECK_EQ(midi_sounding(), -1);      /* (the log starts with the off: the note was on before) */

    /* A little way up and down again is the same note going on. */
    midi_clear();
    sim_move(&s, 0, 22, FLOOR * 55 / 100, 20);
    sim_run(&s, 60);
    press(0, 22, 20);
    sim_run(&s, 60);
    sim_move(&s, 0, 22, FLOOR * 45 / 100, 20);
    sim_run(&s, 60);
    press(0, 22, 20);
    sim_run(&s, 300);
    CHECK_EQ(tap.nnotes, 7);
    CHECK_EQ(s.nmidi, 0);
    lift(0, 22, 20);
    sim_run(&s, 100);
    CHECK_EQ(tap.nnotes, 8);
    CHECK_EQ(midi_count(0x80, n), 1);

    /* A key that goes less than far enough down is no note at all. */
    midi_clear();
    sim_move(&s, 0, 22, FLOOR * 4 / 10, 20);
    sim_run(&s, 100);
    lift(0, 22, 20);
    sim_run(&s, 300);
    CHECK_EQ(tap.nnotes, 8);
    CHECK_EQ(s.nmidi, 0);
    CHECK_EQ(T(0)->keys.key[22].state, KEY_IDLE);
    CHECK_EQ(hub_holding(), 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
}

/* NOTE frames that get lost on the way: the tile's STATE puts things right
 * within a quarter of a second, and no note hangs. */
static void lost_notes_are_healed(void)
{
    start(81);
    grid(2, 1, 0x02);
    sim_run(&s, 3000);
    check_settled();
    int n = pitch(0, 9);

    /* the note on is lost */
    midi_clear();
    sim_drop(&s, hubcab, 1, FT_NOTE, 1);
    press(0, 9, 20);
    sim_run(&s, 60);
    CHECK_EQ(s.nmidi, 0);
    sim_run(&s, 200);
    CHECK_EQ(midi_count(0x90, n), 1);
    CHECK_EQ(midi_last(0x90, n), 64);
    CHECK_EQ(H()->stats.healed_on, 1);

    /* the note off is lost */
    sim_drop(&s, hubcab, 1, FT_NOTE, 1);
    lift(0, 9, 20);
    sim_run(&s, 60);
    CHECK_EQ(midi_count(0x80, n), 0);
    sim_run(&s, 200);
    CHECK_EQ(midi_count(0x80, n), 1);
    CHECK_EQ(H()->stats.healed_off, 1);
    CHECK_EQ(midi_sounding(), 0);

    /* the next note that arrives shows how many were missed */
    CHECK_EQ(H()->stats.notes_lost, 0);
    press(0, 9, 20);
    sim_run(&s, 100);
    CHECK_EQ(H()->stats.notes_lost, 2);
    CHECK_EQ(midi_count(0x90, n), 2);
    CHECK(midi_last(0x90, n) != 64);
    lift(0, 9, 20);
    sim_run(&s, 100);
    CHECK_EQ(midi_sounding(), 0);

    /* A short note lost whole: never heard, and nothing hangs. */
    midi_clear();
    sim_drop(&s, hubcab, 1, FT_NOTE, 2);
    press(0, 9, 10);
    sim_run(&s, 40);
    lift(0, 9, 10);
    sim_run(&s, 400);
    CHECK_EQ(s.nmidi, 0);
    CHECK_EQ(hub_holding(), 0);

    /* STATE frames lost: nobody notices. */
    sim_drop(&s, hubcab, 1, FT_STATE, 3);
    press(0, 9, 20);
    sim_run(&s, 400);
    lift(0, 9, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_count(0x90, n), 1);
    CHECK_EQ(midi_count(0x80, n), 1);
    CHECK_EQ(H()->stats.healed_on, 1);
    CHECK_EQ(H()->stats.healed_off, 1);
    CHECK_EQ(H()->stats.silent, 0);
    CHECK_EQ(H()->stats.notes_old, 0);
}

/* Commands: done once however often they have to be sent, answered, and
 * given up on when nobody is there. */
static void commands(void)
{
    start(91);
    grid(2, 1, 0x01);
    sim_run(&s, 3000);
    check_settled();
    uint32_t far = T(0)->node.id, near = T(1)->node.id;
    int far_ix = (int)(HT(0) - H()->tile);

    /* The answer is lost: the hub asks again, the tile answers again and
     * does not save twice. */
    sim_drop(&s, hubcab, 1, FT_REPLY, 1);
    SAY_OK("save %08x", (unsigned)far);
    CHECK_EQ(s.tile[0].n.saves, 1);
    CHECK_EQ(s.tile[1].n.saves, 0);

    /* The command is lost twice: the third copy does it. */
    tap_clear();
    sim_drop(&s, hubcab, 0, FT_CMD, 2);
    SAY_OK("tset %08x lo 200", (unsigned)far);
    CHECK_EQ(tap.cmd_parent[0], 1);
    CHECK_EQ(T(0)->keys.param[PARAM_LO], 200);
    CHECK_EQ(T(1)->keys.param[PARAM_LO], 150);
    SAY_OK("tget all lo");
    CHECK(has_linef("tile %d: lo = 200", far_ix));
    CHECK(has_linef("tile %d: lo = 150", (int)(HT(1) - H()->tile)));

    /* what a tile refuses, the console says */
    say("tset %08x lo 5", (unsigned)far);
    CHECK(has_linef("tile %d: value not allowed", far_ix));
    CHECK(has_line("error: 1 failed"));
    say("ping 7");
    CHECK(has_line("error: no such tile"));

    /* a ping goes two cables out and two back: half a millisecond on the wires */
    SAY_OK("ping %08x", (unsigned)far);
    CHECK_EQ(lines_with("tile "), 1);
    CHECK(has_linef("tile %d: 0 ms", far_ix) || has_linef("tile %d: 1 ms", far_ix) ||
          has_linef("tile %d: 2 ms", far_ix));

    /* One tile restarts, the other does not. */
    SAY_OK("reboot %08x", (unsigned)far);
    sim_run(&s, 300);
    CHECK_EQ(s.tile[0].n.reboots, 1);
    CHECK_EQ(s.tile[1].n.reboots, 0);
    sim_run(&s, 2500);
    check_settled();
    /* it started again from what `save` kept: that was before `tset` */
    CHECK_EQ(T(0)->keys.param[PARAM_LO], 150);

    /* All restart, once each, though the hub says it three times. */
    tap_clear();
    SAY_OK("reboot all");
    sim_run(&s, 400);
    CHECK_EQ(tap.cmd_hub, 3);
    CHECK_EQ(s.tile[0].n.reboots, 2);
    CHECK_EQ(s.tile[1].n.reboots, 1);
    sim_run(&s, 3000);
    check_settled();

    /* A tile that is gone: five tries, then the hub says so and goes on. */
    sim_power(&s, 0, false);
    tap_clear();
    say("ping all");
    CHECK(has_linef("tile %d: no answer", far_ix));
    CHECK(has_line("error: 1 failed"));
    CHECK_EQ(lines_with("tile "), 2);
    CHECK_EQ(tap.cmd_hub, 1 + CMD_TRIES);
    CHECK_EQ(H()->stats.no_answer, 1);
    (void)near;

    /* and when the hub has forgotten it, it is not asked at all */
    sim_run(&s, 3500);
    SAY_OK("ping all");
    CHECK_EQ(lines_with("tile "), 1);
}

/* Four tiles in a row all streaming their ADC values: far more than a
 * cable at 1 Mbaud carries. What gives way is the stream; notes, STATE,
 * INFO, replies and commands all get through. */
static void full_queues_drop_the_stream(void)
{
    start(101);
    grid(4, 1, 0x05);
    slow_cables();
    sim_run(&s, 3500);
    check_settled();

    SAY_OK("tset all rawinterval 2");
    for (int i = 0; i < 4; i++) {
        SAY_OK("adc %08x on", (unsigned)T(i)->node.id);
        H()->stream_adc = 0;    /* the streams run; printing them would only fill the test's buffer */
    }
    sim_run(&s, 300);
    for (int i = 0; i < 4; i++)
        CHECK(HT(i)->flags & INFO_RAW);

    tap_clear();
    midi_clear();
    for (uint32_t t = 0; t < 2000; t++) {
        for (int i = 0; i < 4; i++) {
            uint32_t at = (t + 200u - 50u * (uint32_t)i) % 200u;
            if (at == 0)
                press(i, 0, 5);
            else if (at == 100)
                lift(i, 0, 5);
        }
        sim_run(&s, 1);
    }
    for (int i = 0; i < 4; i++)
        lift(i, 0, 5);
    sim_run(&s, 200);

    unsigned raw_made = 0, raw_in = 0;
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(tap.up[i][UP(FT_NOTE)], 20);
        CHECK(tap.up[i][UP(FT_STATE)] >= 21);
        CHECK(tap.up[i][UP(FT_INFO)] >= 2);
        raw_made += tap.made[i][UP(FT_RAW)];
        raw_in += tap.up[i][UP(FT_RAW)];
    }
    CHECK_EQ(midi_count(0x90, -1), 40);
    CHECK_EQ(midi_count(0x80, -1), 40);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
    CHECK_EQ(H()->stats.notes_old, 0);
    CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);
    CHECK_EQ(tap.dups, 0);
    /* Each tile offers 1000 frames a second, 8800 in all in this time; a
     * cable at 1 Mbaud carries under 2000 a second. The far tile's stream fits its
     * cable; from there on the tiles have to choose. */
    CHECK_NEAR(tap.made[0][UP(FT_RAW)], 2200, 30);
    CHECK_EQ(T(0)->node.queue_drops, 0);
    CHECK(raw_made < 6600);
    CHECK(raw_in > 2000);
    CHECK(raw_in < 4600);
    for (int i = 1; i < 4; i++)
        CHECK(T(i)->node.queue_drops > 100);

    /* commands and their answers */
    SAY_OK("ping all");
    CHECK_EQ(lines_with("tile "), 4);
    CHECK_EQ(H()->stats.no_answer, 0);
    SAY_OK("tiles");
    CHECK_EQ(lines_with("0 ") + lines_with("1 ") + lines_with("2 ") + lines_with("3 "), 4);

    SAY_OK("adc off");
    sim_run(&s, 200);
    tap_clear();
    sim_run(&s, 1000);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(tap.made[i][UP(FT_RAW)], 0);
        CHECK(!(HT(i)->flags & INFO_RAW));
    }
    check_settled();
}

/* Cables that lose three frames in a hundred and spoil three more, in a
 * square with a loop. Notes may go missing while it lasts; when it is over
 * nothing hangs and nothing was heard twice. */
static void noisy_cables(void)
{
    start(111);
    grid(2, 2, 0x0C);
    sim_run(&s, 3500);
    check_settled();

    for (int c = 0; c < s.ncables; c++) {
        for (int d = 0; d < 2; d++) {
            s.cable[c].loss[d] = 30;
            s.cable[c].corrupt[d] = 30;
        }
    }
    midi_clear();
    tap_clear();
    play(8000, 3);
    SAY_OK("tset all retrigger 150");   /* commands get through noise, by trying again */
    for (int i = 0; i < 4; i++)
        CHECK_EQ(T(i)->keys.param[PARAM_RETRIGGER], 150);

    for (int c = 0; c < s.ncables; c++) {
        for (int d = 0; d < 2; d++)
            s.cable[c].loss[d] = s.cable[c].corrupt[d] = 0;
    }
    sim_run(&s, 1500);
    check_settled();
    CHECK(midi_sounding() == 0);
    CHECK_EQ(hub_holding(), 0);
    CHECK_EQ(midi_count(0x90, -1), midi_count(0x80, -1));
    CHECK(midi_count(0x90, -1) >= 70);  /* of 80 presses, most were heard */
    CHECK_EQ(tap.dups, 0);
    CHECK(tap_no_extra());

    unsigned bad = H()->node.crc_drops, lost = 0;
    for (int i = 0; i < 4; i++) {
        bad += T(i)->node.crc_drops;
        CHECK_EQ(s.tile[i].n.rx_overruns, 0);
    }
    for (int c = 0; c < s.ncables; c++)
        lost += s.cable[c].lost[0] + s.cable[c].lost[1];
    CHECK(bad > 50);
    CHECK(lost > 50);
}

/* What flash keeps, and what happens when the writing goes wrong. */
static void flash(void)
{
    start(121);
    s.swing_spread = 20;        /* no two switches alike */
    grid(2, 1, 0x00);
    sim_run(&s, 3500);
    check_settled();
    uint32_t id = T(0)->node.id;
    int ix = (int)(HT(0) - H()->tile);
    CHECK(!(HT(0)->flags & INFO_CALIBRATED));

    /* Calibration: every key pressed to the floor once. */
    SAY_OK("cal start %08x", (unsigned)id);
    sim_run(&s, 50);
    CHECK(HT(0)->flags & INFO_CALIBRATING);
    midi_clear();
    for (int k = 0; k < KEYS_N; k++)
        press(0, k, 200);
    sim_run(&s, 300);
    for (int k = 0; k < KEYS_N; k++)
        lift(0, k, 200);
    sim_run(&s, 300);
    SAY_OK("cal stop %08x", (unsigned)id);
    CHECK(has_linef("tile %d: 40 of 40 keys measured", ix));
    for (int k = 0; k < KEYS_N; k++)
        CHECK_NEAR(T(0)->keys.key[k].swing / 16, s.tile[0].swing[k], 3);
    sim_run(&s, 50);
    CHECK(HT(0)->flags & INFO_CALIBRATED);
    CHECK(!(HT(0)->flags & INFO_CALIBRATING));
    CHECK_EQ(midi_sounding(), 0);

    /* saved, it is there after the power was off */
    SAY_OK("tset %08x lo 200", (unsigned)id);
    SAY_OK("save %08x", (unsigned)id);
    CHECK_EQ(s.tile[0].n.saves, 1);
    sim_power(&s, 0, false);
    sim_run(&s, 100);
    sim_power(&s, 0, true);
    sim_run(&s, 2500);
    check_settled();
    CHECK(HT(0)->flags & INFO_CALIBRATED);
    for (int k = 0; k < KEYS_N; k++)
        CHECK_NEAR(T(0)->keys.key[k].swing / 16, s.tile[0].swing[k], 3);
    SAY_OK("tget %08x lo", (unsigned)id);
    CHECK(has_linef("tile %d: lo = 200", ix));

    /* A write that fails: the tile says so. The old record is gone (the
     * sector was erased first), the tile carries on with what it has in
     * memory. */
    s.tile[0].n.flash_fails = true;
    say("save %08x", (unsigned)id);
    CHECK(has_linef("tile %d: failed", ix));
    CHECK(has_line("error: 1 failed"));
    s.tile[0].n.flash_fails = false;
    CHECK_EQ(T(0)->keys.param[PARAM_LO], 200);
    SAY_OK("save %08x", (unsigned)id);

    /* Power lost in the middle of a write: the tile starts with defaults. */
    SAY_OK("tset %08x lo 250", (unsigned)id);
    sim_type(&s, "save 0,0\r");
    for (int ms = 0; ms < 100 && !s.tile[0].n.saving; ms++)
        sim_run(&s, 1);
    CHECK(s.tile[0].n.saving);
    sim_power(&s, 0, false);
    sim_run(&s, 1000);
    sim_power(&s, 0, true);
    sim_run(&s, 2500);
    check_settled();
    CHECK_EQ(T(0)->keys.param[PARAM_LO], 150);
    CHECK_EQ(keys_measured(&T(0)->keys), 0);
    CHECK(!(HT(0)->flags & INFO_CALIBRATED));

    /* `save all`: every tile once, then the hub; `save`: the hub alone. */
    unsigned t0 = s.tile[0].n.saves, t1 = s.tile[1].n.saves;
    SAY_OK("save all");
    CHECK_EQ(s.tile[0].n.saves, t0 + 1);
    CHECK_EQ(s.tile[1].n.saves, t1 + 1);
    CHECK_EQ(s.hub.n.saves, 1);
    SAY_OK("save");
    CHECK_EQ(s.hub.n.saves, 2);
    CHECK_EQ(s.tile[0].n.saves, t0 + 1);

    s.hub.n.flash_fails = true;
    say("save hub");
    CHECK(has_line("hub: flash failed"));
    CHECK(has_line("error: 1 failed"));
    check_settled();
}

/* Putting new firmware on a tile through the hub: the tile goes into its
 * ROM, every other tile and the hub keep off the wires, the serial port
 * becomes a UART. Afterwards the keyboard is a keyboard again. */
static void bootloader_and_bridge(void)
{
    start(131);
    grid(3, 1, 0x03);
    sim_run(&s, 3500);
    check_settled();
    uint32_t id = T(0)->node.id;

    press(1, 5, 20);
    sim_run(&s, 200);
    CHECK_EQ(hub_holding(), 1);

    SAY_OK("bootloader %08x 2000", (unsigned)id);
    sim_run(&s, 60);
    unsigned long before = frames_sent();
    say("ping all");
    CHECK(has_line("error: the cable is quiet"));

    midi_clear();
    SAY_OK("bridge 115200");
    CHECK_EQ(s.hub.bridges, 1);
    CHECK(H()->bridging);
    CHECK_EQ(H()->bridge.baud, 115200);
    CHECK_EQ(H()->bridge.parity, 'e');
    CHECK_EQ(H()->bridge.swapped, s.hub.port[0].swapped);
    CHECK_EQ(hub_holding(), 0);         /* the notes were let go */
    CHECK_EQ(midi_count(0x80, -1), 1);

    sim_run(&s, 1700);
    CHECK_EQ(frames_sent(), before);    /* not a frame on any cable all that time */
    CHECK(s.tile[0].n.halted);
    CHECK_EQ(s.tile[0].n.bootloaders, 1);
    CHECK_EQ(s.tile[1].n.bootloaders, 0);
    CHECK_EQ(s.tile[2].n.bootloaders, 0);

    /* The tiles' quiet runs out while the bridge is still on: no tile has
     * a parent, so none speaks first, and the hub says nothing. */
    sim_run(&s, 1500);
    CHECK_EQ(frames_sent(), before);
    unsigned hub_sent = s.cable[hubcab].sent[0];
    CHECK_EQ(T(2)->node.parent, PORT_NONE);
    sim_type(&s, "tiles\r");            /* goes to the UART now, not the console */
    sim_run(&s, 100);
    CHECK_EQ(s.cable[hubcab].sent[0], hub_sent);
    CHECK(H()->bridging);

    /* The computer closes the port: back to normal. The tile in its ROM
     * stays there until its power has been off for a while. */
    hub_bridge_end(H(), sim_now(&s, SIM_HUB));
    sim_run(&s, 4000);
    check_settled();
    CHECK(HT(0) == NULL);
    CHECK_EQ(H()->width, 2);
    CHECK_EQ(midi_count(0x90, pitch(1, 5)), 1);         /* the key that is still down */
    SAY_OK("tiles");
    CHECK(has_line("2 tiles"));

    /* (nothing held its BOOT0 low there, and the capacitor on that pin is
     * full: off and on at once, and it is the ROM that starts) */
    CHECK(sim_boot0(&s, 0));
    sim_power(&s, 0, false);
    sim_power(&s, 0, true);
    sim_run(&s, 500);
    CHECK(s.tile[0].n.halted);
    CHECK_EQ(s.tile[0].n.boot0_roms, 1);
    sim_power(&s, 0, false);
    sim_run(&s, SIM_BOOT0_KEEP_MS + 100);
    CHECK(!sim_boot0(&s, 0));
    sim_power(&s, 0, true);
    sim_run(&s, 2500);
    check_settled();
    CHECK_EQ(H()->width, 3);
    CHECK_EQ(s.tile[0].n.boot0_roms, 1);
    CHECK(!sim_boot0(&s, 0));

    /* the hub's own ROM */
    SAY_OK("bootloader hub");
    sim_run(&s, 300);
    CHECK(s.hub.n.halted);
    CHECK_EQ(s.hub.n.bootloaders, 1);
}

/* Sensors that differ from key to key and are never quite still. */
static void sensors_with_spread_and_noise(void)
{
    start(141);
    s.rest_spread = 150;
    s.swing_spread = 20;
    s.noise = 3;
    grid(2, 1, 0x02);
    sim_run(&s, 3000);
    check_settled();

    /* five seconds of nothing */
    midi_clear();
    tap_clear();
    sim_run(&s, 5000);
    CHECK_EQ(tap.nnotes, 0);
    CHECK_EQ(s.nmidi, 0);

    /* every key of both tiles, one after another */
    unsigned ons[2][KEYS_N] = { { 0 } }, offs[2][KEYS_N] = { { 0 } };
    for (int k = 0; k < KEYS_N; k++) {
        press(0, k, 15);
        press(1, KEYS_N - 1 - k, 40);
        sim_run(&s, 70);
        lift(0, k, 15);
        lift(1, KEYS_N - 1 - k, 40);
        sim_run(&s, 70);
    }
    sim_run(&s, 200);
    for (int i = 0; i < tap.nnotes; i++) {
        const seen_note_t *n = &tap.note[i];
        if (n->on)
            ons[n->tile][n->key]++;
        else
            offs[n->tile][n->key]++;
    }
    for (int k = 0; k < KEYS_N; k++) {
        CHECK_EQ(ons[0][k], 1);
        CHECK_EQ(offs[0][k], 1);
        CHECK_EQ(ons[1][k], 1);
        CHECK_EQ(offs[1][k], 1);
    }
    CHECK_EQ(tap.nnotes, 160);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(hub_holding(), 0);
    CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);

    /* How deep a held key is, as polyphonic aftertouch: off unless asked for. */
    int n = pitch(0, 17);
    midi_clear();
    press(0, 17, 20);
    sim_run(&s, 300);
    CHECK_EQ(midi_count(0xA0, -1), 0);
    lift(0, 17, 20);
    sim_run(&s, 100);

    SAY_OK("set aftertouch 1");
    SAY_OK("tset all posmode 1");
    SAY_OK("cal start");
    press(0, 17, 100);
    sim_run(&s, 200);
    lift(0, 17, 100);
    sim_run(&s, 200);
    SAY_OK("cal stop");         /* now the tile knows where this key's floor is */
    midi_clear();
    press(0, 17, 100);
    sim_run(&s, 300);
    CHECK(midi_count(0xA0, n) >= 3);
    CHECK_EQ(midi_count(0xA0, -1), midi_count(0xA0, n));
    CHECK(midi_last(0xA0, n) >= 125);   /* on the floor, give or take the noise */
    sim_move(&s, 0, 17, FLOOR * 8 / 10, 50);
    sim_run(&s, 200);
    CHECK_NEAR(midi_last(0xA0, n), 64, 12);     /* half way between `hi` and the floor */
    int count = midi_count(0xA0, n);
    lift(0, 17, 20);
    sim_run(&s, 300);
    CHECK_EQ(midi_count(0x80, n), 1);
    CHECK(midi_count(0xA0, n) <= count + 3);    /* a few on the way up, none after */
    CHECK_EQ(midi_sounding(), 0);
}

/* The keys as the `depth` lines on the console said they are, by the tile's
 * number in the hub's table: what a program that listens would hold. */
static int picture[HUB_MAX_TILES][KEYS_N];

/* Takes the whole lines out of the console's text, the `depth` lines among
 * them into the picture. Returns how many depths they told. */
static int read_depths(void)
{
    const char *p = s.text;
    int pairs = 0;

    for (const char *e; (e = strstr(p, "\r\n")) != NULL; p = e + 2) {
        int tile = -1, key, d, n = 0;

        if (sscanf(p, "depth %d%n", &tile, &n) != 1)
            continue;
        CHECK(tile >= 0 && tile < HUB_MAX_TILES);
        for (const char *q = p + n; q < e && tile >= 0 && tile < HUB_MAX_TILES; q += n, pairs++) {
            bool good = sscanf(q, " %d %d%n", &key, &d, &n) == 2 && q + n <= e &&
                        key >= 0 && key < KEYS_N && d >= 0 && d <= 255;
            CHECK(good);
            if (!good)
                break;
            picture[tile][key] = d;
        }
    }
    s.ntext = strlen(p);                /* a line that is still being printed stays */
    memmove(s.text, p, s.ntext + 1);
    return pairs;
}

/* Time passes, and the picture takes what the lines say. */
static int watch(uint32_t ms)
{
    sim_run(&s, ms);
    return read_depths();
}

static int seen_depth(int tile, int key)
{
    const hub_tile_t *ht = HT(tile);

    return ht ? picture[ht - H()->tile][key] : -1;
}

/* The picture, the hub's table and what the tiles believe they told are the
 * same, and `down` keys are not at 0. */
static bool picture_right(int down)
{
    for (int i = 0; i < s.ntiles; i++) {
        const hub_tile_t *ht = HT(i);

        for (int k = 0; k < KEYS_N; k++) {
            if (!ht || seen_depth(i, k) != ht->depth[k] || ht->depth[k] != T(i)->depth_sent[k])
                return false;
            down -= ht->depth[k] != 0;
        }
    }
    return down == 0;
}

/* The keys' whole travel from the sensors to a program at the computer:
 * `posmode 2` on the tiles and `depth on` at the console. The sensors differ
 * and are noisy, as real ones are. */
static void depths_reach_the_computer(void)
{
    start(146);
    s.rest_spread = 150;
    s.swing_spread = 20;
    s.noise = 3;
    grid(2, 1, 0x02);
    sim_run(&s, 3000);
    check_settled();

    SAY_OK("cal start");        /* the tiles learn how far two of the keys go */
    press(0, 17, 100);
    press(1, 5, 100);
    sim_run(&s, 200);
    lift(0, 17, 100);
    lift(1, 5, 100);
    sim_run(&s, 200);
    SAY_OK("cal stop");
    SAY_OK("tset all posmode 2");
    SAY_OK("depth on");
    memset(picture, 0, sizeof picture);
    read_depths();

    /* Nobody plays: the noise of eighty sensors stays in the tiles, and the
     * cables carry nothing but every key's 0 once a second. */
    tap_clear();
    CHECK_EQ(watch(3000), 0);
    for (int i = 0; i < 2; i++) {
        CHECK(tap.made[i][UP(FT_POS)] >= 4);
        CHECK(tap.made[i][UP(FT_POS)] <= 8);
    }
    CHECK(picture_right(0));

    /* One key to the floor and one half way, in a tenth of a second. */
    press(0, 17, 100);
    sim_move(&s, 1, 5, FLOOR / 2, 100);
    int pairs = watch(500);
    CHECK(pairs >= 10);
    CHECK(pairs <= 60);
    CHECK(picture_right(2));
    CHECK(seen_depth(0, 17) >= 250);
    CHECK_NEAR(seen_depth(1, 5), 127, 12);
    CHECK_EQ(watch(2000), 0);           /* and held still they are not news */

    /* A program that starts to listen now is told the keys that are down. */
    SAY_OK("depth off");
    SAY_OK("depth on");
    memset(picture, 0, sizeof picture);
    pairs = read_depths();
    CHECK_EQ(pairs + watch(100), 2);
    CHECK(picture_right(2));

    /* The cable to the hub loses everything while a key comes up. The tile
     * said so once; the hub hears it in the tile's next round. */
    for (int d = 0; d < 2; d++)
        s.cable[hubcab].loss[d] = 1000;
    lift(0, 17, 20);
    sim_run(&s, 60);
    for (int d = 0; d < 2; d++)
        s.cable[hubcab].loss[d] = 0;
    CHECK_EQ(T(0)->depth_sent[17], 0);
    CHECK(HT(0) && HT(0)->depth[17] >= 250);
    CHECK_EQ(watch(POS_AGAIN_MS + 50), 1);
    CHECK_EQ(seen_depth(0, 17), 0);
    CHECK(picture_right(1));
    check_settled();

    /* Without the dead-band the noise is all news. The hub prints what it
     * can, and commands and notes still get through. */
    SAY_OK("tset all posstep 0");
    read_depths();
    CHECK(watch(500) > 500);
    int n = pitch(0, 30);
    midi_clear();
    press(0, 30, 15);
    sim_run(&s, 100);
    lift(0, 30, 15);
    sim_run(&s, 100);
    CHECK_EQ(midi_count(0x90, n), 1);
    CHECK_EQ(midi_count(0x80, n), 1);
    SAY_OK("tset all posstep 6");
    SAY_OK("depth off");
    CHECK_EQ(H()->stats.out_lost, 0);

    /* With it, the keys that lie still find their way back to 0. */
    sim_run(&s, 1500);
    SAY_OK("depth on");
    memset(picture, 0, sizeof picture);
    pairs = read_depths();
    CHECK_EQ(pairs + watch(100), 1);
    CHECK(picture_right(1));
    lift(1, 5, 100);
    watch(500);
    CHECK(picture_right(0));
    CHECK_EQ(watch(2000), 0);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(hub_holding(), 0);
}

/* Two tiles cabled east to north: the hub cannot say where the second is.
 * It tells the user which cable is wrong and plays the tile it can place. */
static void wrong_cable(void)
{
    start(151);
    int a = sim_add_tile(&s), b = sim_add_tile(&s);
    place_u[a] = place_v[a] = place_u[b] = place_v[b] = 0;
    sim_cable(&s, b, PORT_W, a, PORT_N, false);
    hubcab = sim_cable(&s, SIM_HUB, 0, b, PORT_E, true);
    sim_run(&s, 3500);

    CHECK(HT(a) != NULL && !HT(a)->placed);
    CHECK(HT(b) != NULL && HT(b)->placed);
    CHECK_EQ(H()->nproblems, 1);
    CHECK_EQ(T(a)->node.parent, PORT_N);        /* the tree does not care which port it is */
    SAY_OK("grid");
    CHECK_EQ(lines_with("problem: tile "), 1);
    CHECK_EQ(lines_with("unplaced: "), 1);
    CHECK(strstr(s.text, "port W is cabled to") || strstr(s.text, "port N is cabled to"));

    /* its keys are followed, they just have no notes */
    midi_clear();
    SAY_OK("events on");
    s.ntext = 0;
    s.text[0] = 0;
    press(a, 4, 20);
    press(b, 4, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_count(0x90, -1), 1);
    CHECK_EQ(midi_count(0x90, 48 + 4 * 7), 1);
    CHECK_EQ(lines_with("ev "), 2);
    CHECK(strstr(s.text, " on ") != NULL);
    CHECK(strstr(s.text, " -1 ") != NULL);
    lift(a, 4, 20);
    lift(b, 4, 20);
    sim_run(&s, 200);
    CHECK_EQ(lines_with("ev "), 4);
    CHECK_EQ(midi_sounding(), 0);
}

/* Every node's millisecond clock wraps round to 0 in the middle of things:
 * nothing may notice. */
static void clocks_wrap(void)
{
    start(161);
    s.wrap_ms = 6000;
    sim_power(&s, SIM_HUB, false);      /* the hub started before wrap_ms was set: again */
    sim_power(&s, SIM_HUB, true);
    grid(2, 2, 0x05);
    sim_run(&s, 4000);
    check_settled();
    CHECK(sim_now(&s, SIM_HUB) > 0xFFFF0000u);

    midi_clear();
    tap_clear();
    int held = pitch(0, 12);
    press(0, 12, 20);
    play(4000, 0);                      /* 4 s in: the clocks pass 0 here */
    CHECK(sim_now(&s, SIM_HUB) < 10000u);
    CHECK(sim_now(&s, 0) < 10000u);
    check_settled();
    CHECK_EQ(midi_count(0x90, held), 1);
    CHECK_EQ(midi_count(0x80, held), 0);
    CHECK_EQ(midi_sounding(), 1);
    CHECK_EQ(midi_count(0x90, -1), 1 + 4 * 10);
    CHECK_EQ(H()->stats.silent, 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
    CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(T(i)->node.epoch, 0);          /* nobody lost the hub */
        CHECK(tap.up[i][UP(FT_STATE)] >= 42);
        CHECK(tap.up[i][UP(FT_INFO)] >= 4);
    }
    CHECK_EQ(tap.dups, 0);
    SAY_OK("ping all");
    CHECK_EQ(lines_with("tile "), 4);
    lift(0, 12, 20);
    sim_run(&s, 200);
    CHECK_EQ(midi_sounding(), 0);
}

/* ------------------------------------------------------------ new programs --- */

#define PROG_LEN  4400u                 /* three sectors, and the last write a short one */
#define V_NEW     0x0102

static uint8_t prog[PROG_LEN];

/* A program for one of the simulator's chips: see flashsim.h. Returns its
 * checksum, which is how the hub names an image. */
static uint32_t make_program(uint8_t kind, uint8_t slot, uint16_t version, uint8_t act, uint32_t seed)
{
    flashsim_image(prog, PROG_LEN, kind, slot, version, act, seed);
    return get32(prog + PROG_LEN - 4);
}

/* The checksum of the whole image in a node's slot; 0: there is none. */
static uint32_t slot_crc(const sim_node_t *n, uint8_t slot)
{
    fw_image_t image;

    return fw_image_check(n->chip.mem, slot, &image) ? image.crc : 0;
}

/* A tile's number in the hub's table, as the console prints it. */
static int hix(int i)
{
    return HT(i) ? (int)(HT(i) - H()->tile) : -1;
}

/* Tiles in the hub's table. */
static int hub_tiles(void)
{
    int n = 0;

    for (int i = 0; i < HUB_MAX_TILES; i++)
        n += H()->tile[i].used;
    return n;
}

/* A tile's ID as the console takes it. */
static const char *id_of(int i)
{
    static char text[4][9];
    static int turn;
    char *t = text[turn++ % 4];

    snprintf(t, sizeof text[0], "%08x", (unsigned)T(i)->node.id);
    return t;
}

/* `count` bytes of prog[] from `at` on, as a `fw ... write` line. */
static const char *write_line(const char *who, uint32_t at, uint32_t count)
{
    static char line[HUB_LINE_MAX + 1];
    size_t n = (size_t)snprintf(line, sizeof line, "fw %s write %u ", who, (unsigned)at);

    for (uint32_t i = 0; i < count; i++, n += 2)
        snprintf(line + n, sizeof line - n, "%02x", prog[at + i]);
    return line;
}

static void say_write(const char *who, uint32_t at, uint32_t count)
{
    say("%s", write_line(who, at, count));
}

/* prog[] from `from` up to `to` goes to a node (a tile's ID, or "hub").
 * False: the node refused a piece, and what it said is in the text. */
static bool send_pieces(const char *who, uint32_t from, uint32_t to)
{
    for (uint32_t at = from; at < to; ) {
        uint32_t count = to - at < FW_CHUNK ? to - at : FW_CHUNK;

        say_write(who, at, count);
        if (!has_line("ok"))
            return false;
        at += count;
    }
    return true;
}

/* What tools/update.py does with one node: all of prog[]. */
static bool send_program(const char *who)
{
    say("fw %s begin %u", who, (unsigned)PROG_LEN);
    if (!has_line("ok") || !send_pieces(who, 0, PROG_LEN))
        return false;
    say("fw %s commit", who);
    return has_line("ok");
}

/* Type a command and run until the node is in the middle of a flash
 * operation: the shortest takes one step. False: it never was. */
static bool until_flashing(const sim_node_t *n, const char *f, ...) __attribute__((format(printf, 2, 3)));
static bool until_flashing(const sim_node_t *n, const char *f, ...)
{
    char line[160];
    va_list ap;

    va_start(ap, f);
    vsnprintf(line, sizeof line, f, ap);
    va_end(ap);
    s.ntext = 0;
    s.text[0] = 0;
    sim_type(&s, line);
    sim_type(&s, "\r");
    for (int steps = 0; steps < 200 * SIM_STEPS_PER_MS && !n->flashing; steps++)
        sim_step(&s);
    return n->flashing;
}

/* The power of the whole keyboard goes and comes back. */
static void power_cycle(void)
{
    for (int i = SIM_HUB; i < s.ntiles; i++)
        sim_power(&s, i, false);
    sim_run(&s, 300);
    for (int i = SIM_HUB; i < s.ntiles; i++)
        sim_power(&s, i, true);
    sim_run(&s, 4000);
}

/* New programs for every tile and for the hub, through the hub's console,
 * the way tools/update.py does it: into the slot that is not running, a
 * restart into it on trial, and a confirm that makes it stay. Then the
 * same again, which goes back into the first slot. */
static void firmware_update(void)
{
    uint32_t was[5], crc[5];

    start(171);
    grid(2, 2, 0x06);
    sim_run(&s, 3500);
    check_settled();

    /* as built: the first slot, and nothing ever sent */
    SAY_OK("fw all");
    for (int i = 0; i < 4; i++) {
        was[i] = slot_crc(&s.tile[i].n, FW_SLOT_A);
        CHECK(was[i] != 0);
        CHECK(has_linef("tile %d: runs a none 0003 %08x, other none -", hix(i), (unsigned)was[i]));
    }
    SAY_OK("fw hub");
    was[4] = slot_crc(&s.hub.n, FW_SLOT_A);
    CHECK(has_linef("hub: runs a none 0003 %08x, other none -", (unsigned)was[4]));

    for (int round = 0; round < 2; round++) {
        uint8_t to = round ? FW_SLOT_A : FW_SLOT_B;
        char from_letter = round ? 'b' : 'a', to_letter = round ? 'a' : 'b';
        const char *from_state = round ? "good" : "none";
        uint16_t version = (uint16_t)(V_NEW + round), old = round ? V_NEW : FW_VERSION;
        unsigned boots = (unsigned)round;

        /* a key is held all the while, and others are played */
        int held = pitch(3, 30);
        midi_clear();
        tap_clear();
        press(3, 30, 20);
        sim_run(&s, 100);

        for (int i = 0; i < 4; i++) {
            crc[i] = make_program(KIND_TILE, to, version, SIM_ACT_RUN, 1710u + 10u * (unsigned)round + (unsigned)i);
            CHECK(send_program(id_of(i)));
            SAY_OK("fw %s", id_of(i));
            CHECK(has_linef("tile %d: runs %c %s %04x %08x, other new %08x, staged", hix(i), from_letter,
                            from_state, old, (unsigned)was[i], (unsigned)crc[i]));
            press(i, 7, 10);
            sim_run(&s, 60);
            lift(i, 7, 10);
            sim_run(&s, 60);
        }
        crc[4] = make_program(KIND_HUB, to, version, SIM_ACT_RUN, 1719u + 10u * (unsigned)round);
        CHECK(send_program("hub"));
        SAY_OK("fw hub");
        CHECK(has_linef("hub: runs %c %s %04x %08x, other new %08x, staged", from_letter, from_state, old,
                        (unsigned)was[4], (unsigned)crc[4]));

        /* Nobody stopped being a keyboard for it. */
        check_settled();
        CHECK_EQ(midi_count(0x90, held), 1);
        CHECK_EQ(midi_count(0x80, held), 0);
        CHECK_EQ(midi_count(0x90, -1), 5);
        CHECK_EQ(midi_sounding(), 1);
        CHECK_EQ(H()->stats.silent, 0);
        CHECK_EQ(H()->stats.notes_lost, 0);
        CHECK_EQ(tap.dups, 0);
        for (int i = 0; i < 4; i++) {
            CHECK_EQ(s.tile[i].n.reboots, boots);
            CHECK_EQ(s.tile[i].n.rx_overruns, 0);
            CHECK_EQ(s.tile[i].n.chip.stray, 0);
            CHECK_EQ(s.tile[i].n.chip.rewrites, 0);
        }
        CHECK_EQ(s.hub.n.reboots, boots);
        lift(3, 30, 20);
        sim_run(&s, 1100);              /* and every tile's INFO has come round */
        CHECK_EQ(midi_sounding(), 0);
        SAY_OK("tiles");
        CHECK_EQ(lines_with("tile"), 0);
        CHECK(strstr(s.text, " trial") == NULL);
        for (int i = 0; i < 4; i++)
            CHECK(HT(i)->flags & INFO_STAGED);

        /* Everything starts again, into the new programs, on trial. */
        SAY_OK("reboot all");
        SAY_OK("reboot hub");
        sim_run(&s, 4000);
        check_settled();
        for (int i = SIM_HUB; i < 4; i++) {
            const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
            CHECK_EQ(n->reboots, boots + 1);
            CHECK_EQ(n->slot, to);
            CHECK(n->trial);
        }
        SAY_OK("fw all");
        for (int i = 0; i < 4; i++) {
            CHECK(has_linef("tile %d: runs %c tried %04x %08x, other %s %08x", hix(i), to_letter, version,
                            (unsigned)crc[i], from_state, (unsigned)was[i]));
            CHECK(HT(i)->flags & INFO_TRIAL);
            CHECK(!(HT(i)->flags & INFO_STAGED));
            CHECK_EQ(!!(HT(i)->flags & INFO_SLOT_B), to == FW_SLOT_B);
        }
        SAY_OK("fw hub");
        CHECK(has_linef("hub: runs %c tried %04x %08x, other %s %08x", to_letter, version, (unsigned)crc[4],
                        from_state, (unsigned)was[4]));

        /* A program on trial plays, and takes no newer one. */
        midi_clear();
        press(0, 3, 20);
        sim_run(&s, 100);
        lift(0, 3, 20);
        sim_run(&s, 100);
        CHECK_EQ(midi_count(0x90, pitch(0, 3)), 1);
        CHECK_EQ(midi_sounding(), 0);
        say("fw %s begin %u", id_of(1), (unsigned)PROG_LEN);
        CHECK(has_linef("tile %d: busy", hix(1)));
        say("fw hub begin %u", (unsigned)PROG_LEN);
        CHECK(has_line("hub: busy"));

        SAY_OK("fw all confirm");
        SAY_OK("fw hub confirm");
        SAY_OK("fw all");
        for (int i = 0; i < 4; i++)
            CHECK(has_linef("tile %d: runs %c good %04x %08x, other %s %08x", hix(i), to_letter, version,
                            (unsigned)crc[i], from_state, (unsigned)was[i]));
        SAY_OK("fw hub");
        CHECK(has_linef("hub: runs %c good %04x %08x, other %s %08x", to_letter, version, (unsigned)crc[4],
                        from_state, (unsigned)was[4]));

        /* They stay: past the end of the trial, and with the power off and on. */
        sim_run(&s, FW_TRIAL_MS + 2000);
        check_settled();
        power_cycle();
        check_settled();
        for (int i = SIM_HUB; i < 4; i++) {
            const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
            CHECK_EQ(n->reboots, boots + 1);
            CHECK_EQ(n->wdt_resets, 0);
            CHECK_EQ(n->slot, to);
            CHECK(!n->trial);
        }
        for (int i = 0; i < 4; i++) {
            CHECK(!(HT(i)->flags & (INFO_TRIAL | INFO_STAGED)));
            was[i] = crc[i];
        }
        was[4] = crc[4];
    }
}

/* New programs that are no good, and good ones nobody confirms: each node
 * goes back to the program it had. */
static void firmware_goes_back(void)
{
    uint32_t was[4], crc[4];

    start(181);
    grid(3, 1, 0x05);
    sim_run(&s, 3500);
    check_settled();
    for (int i = 0; i < 3; i++)
        was[i] = slot_crc(&s.tile[i].n, FW_SLOT_A);
    was[3] = slot_crc(&s.hub.n, FW_SLOT_A);

    /* The far tile gets a program that hangs, the middle one a program
     * that hears nothing, the one at the hub a good one. */
    crc[0] = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_HANG, 1810);
    CHECK(send_program(id_of(0)));
    crc[1] = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_DEAF, 1811);
    CHECK(send_program(id_of(1)));
    crc[2] = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 1812);
    CHECK(send_program(id_of(2)));
    SAY_OK("reboot all");
    sim_run(&s, 2000);
    CHECK_EQ(s.tile[0].n.act, SIM_ACT_HANG);
    CHECK_EQ(s.tile[1].n.act, SIM_ACT_DEAF);
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(s.tile[i].n.slot, FW_SLOT_B);
        CHECK(s.tile[i].n.trial);
    }

    /* The watchdog ends the one that hangs. It has its old program again,
     * and nobody to tell: the tile between it and the hub hears nothing. */
    sim_run(&s, 4000);
    CHECK_EQ(s.tile[0].n.wdt_resets, 1);
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_A);
    CHECK(!s.tile[0].n.trial);
    CHECK_EQ(s.tile[0].n.act, SIM_ACT_RUN);
    CHECK_EQ(T(0)->node.parent, PORT_NONE);
    SAY_OK("tiles");
    CHECK(has_line("1 tile"));
    SAY_OK("fw all confirm");           /* only the tile at the hub hears that */
    CHECK_EQ(s.tile[1].n.reboots, 1);

    /* The deaf one gives up when its trial is over. */
    sim_run(&s, FW_TRIAL_MS);
    CHECK_EQ(s.tile[1].n.reboots, 2);
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_A);
    sim_run(&s, 4000);
    check_settled();
    SAY_OK("fw all");
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other tried %08x", hix(0), (unsigned)was[0], (unsigned)crc[0]));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other tried %08x", hix(1), (unsigned)was[1], (unsigned)crc[1]));
    CHECK(has_linef("tile %d: runs b good 0102 %08x, other none %08x", hix(2), (unsigned)crc[2], (unsigned)was[2]));
    CHECK_EQ(s.tile[2].n.reboots, 1);
    CHECK_EQ(s.tile[0].n.reboots, 1);
    midi_clear();
    for (int i = 0; i < 3; i++) {
        press(i, 11, 20);
        sim_run(&s, 100);
        lift(i, 11, 20);
        sim_run(&s, 100);
    }
    CHECK_EQ(midi_count(0x90, -1), 3);
    CHECK_EQ(midi_sounding(), 0);

    /* Good programs, and then the computer goes away before it confirms
     * them: a minute later every tile has its old one again. */
    for (int i = 0; i < 2; i++) {
        crc[i] = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 1820u + (unsigned)i);
        CHECK(send_program(id_of(i)));
    }
    SAY_OK("reboot %s", id_of(0));
    SAY_OK("reboot %s", id_of(1));
    sim_run(&s, 3000);
    check_settled();
    CHECK(s.tile[0].n.trial && s.tile[1].n.trial);
    SAY_OK("tiles");
    CHECK(strstr(s.text, " trial") != NULL);
    sim_run(&s, FW_TRIAL_MS + 3000);
    check_settled();
    for (int i = 0; i < 2; i++) {
        CHECK_EQ(s.tile[i].n.reboots, i == 0 ? 3 : 4);
        CHECK_EQ(s.tile[i].n.slot, FW_SLOT_A);
        CHECK(!s.tile[i].n.trial);
    }
    SAY_OK("fw %s", id_of(0));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other tried %08x", hix(0), (unsigned)was[0], (unsigned)crc[0]));

    /* After all that a tile still takes a program and keeps it. */
    crc[0] = make_program(KIND_TILE, FW_SLOT_B, V_NEW + 1, SIM_ACT_RUN, 1830);
    CHECK(send_program(id_of(0)));
    SAY_OK("reboot %s", id_of(0));
    sim_run(&s, 3000);
    SAY_OK("fw %s confirm", id_of(0));
    sim_run(&s, FW_TRIAL_MS + 3000);
    check_settled();
    SAY_OK("fw %s", id_of(0));
    CHECK(has_linef("tile %d: runs b good 0103 %08x, other none %08x", hix(0), (unsigned)crc[0], (unsigned)was[0]));

    /* The hub. A program that hangs: the watchdog, and the old one. */
    crc[3] = make_program(KIND_HUB, FW_SLOT_B, V_NEW, SIM_ACT_HANG, 1840);
    CHECK(send_program("hub"));
    SAY_OK("reboot hub");
    sim_run(&s, 1000);
    CHECK_EQ(s.hub.n.act, SIM_ACT_HANG);
    CHECK(s.hub.n.trial);
    sim_run(&s, 8000);
    CHECK_EQ(s.hub.n.wdt_resets, 1);
    CHECK_EQ(s.hub.n.slot, FW_SLOT_A);
    check_settled();
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs a none 0003 %08x, other tried %08x", (unsigned)was[3], (unsigned)crc[3]));

    /* One that hears neither the cable nor the computer. */
    crc[3] = make_program(KIND_HUB, FW_SLOT_B, V_NEW, SIM_ACT_DEAF, 1841);
    CHECK(send_program("hub"));
    SAY_OK("reboot hub");
    sim_run(&s, 3000);
    CHECK_EQ(s.hub.n.act, SIM_ACT_DEAF);
    CHECK_EQ(hub_tiles(), 0);
    s.ntext = 0;
    s.text[0] = 0;
    sim_type(&s, "fw hub confirm\r");
    sim_run(&s, 500);
    CHECK(!has_line("ok"));
    sim_run(&s, FW_TRIAL_MS);
    CHECK_EQ(s.hub.n.slot, FW_SLOT_A);
    CHECK_EQ(s.hub.n.act, SIM_ACT_RUN);
    sim_run(&s, 3000);
    check_settled();

    /* A good one, never confirmed. */
    crc[3] = make_program(KIND_HUB, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 1842);
    CHECK(send_program("hub"));
    SAY_OK("reboot hub");
    sim_run(&s, 3000);
    check_settled();
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs b tried 0102 %08x, other none %08x", (unsigned)crc[3], (unsigned)was[3]));
    unsigned boots = s.hub.n.reboots;
    sim_run(&s, FW_TRIAL_MS + 3000);
    CHECK_EQ(s.hub.n.reboots, boots + 1);
    check_settled();
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs a none 0003 %08x, other tried %08x", (unsigned)was[3], (unsigned)crc[3]));

    /* And one that is. */
    crc[3] = make_program(KIND_HUB, FW_SLOT_B, V_NEW + 1, SIM_ACT_RUN, 1843);
    CHECK(send_program("hub"));
    SAY_OK("reboot hub");
    sim_run(&s, 3000);
    SAY_OK("fw hub confirm");
    sim_run(&s, FW_TRIAL_MS + 3000);
    CHECK_EQ(s.hub.n.reboots, boots + 2);
    check_settled();
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs b good 0103 %08x, other none %08x", (unsigned)crc[3], (unsigned)was[3]));
    for (int i = SIM_HUB; i < 3; i++) {
        const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
        CHECK_EQ(n->no_program, 0);
        CHECK_EQ(n->chip.stray, 0);
        CHECK_EQ(n->chip.rewrites, 0);
    }
}

/* The power goes in the middle of an update: the node starts with the
 * program it had, and takes the new one when it is sent again. */
static void firmware_power_cut(void)
{
    uint32_t was[3], crc;

    start(191);
    grid(2, 1, 0x01);
    sim_run(&s, 3500);
    check_settled();
    for (int i = 0; i < 2; i++)
        was[i] = slot_crc(&s.tile[i].n, FW_SLOT_A);
    was[2] = slot_crc(&s.hub.n, FW_SLOT_A);

    /* while the tile erases for a new program */
    crc = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 1910);
    CHECK(until_flashing(&s.tile[0].n, "fw %s begin %u", id_of(0), (unsigned)PROG_LEN));
    sim_power(&s, 0, false);
    for (int ms = 0; ms < 2000 && !has_error(); ms++)
        sim_run(&s, 1);
    CHECK(has_line("error: 1 failed"));
    sim_power(&s, 0, true);
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_A);
    CHECK(!s.tile[0].n.trial);

    /* in the middle of the image */
    SAY_OK("fw %s begin %u", id_of(0), (unsigned)PROG_LEN);
    CHECK(send_pieces(id_of(0), 0, 2400));
    CHECK(until_flashing(&s.tile[0].n, "%s", write_line(id_of(0), 2400, FW_CHUNK)));
    sim_power(&s, 0, false);
    sim_run(&s, 1000);
    sim_power(&s, 0, true);
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_A);
    SAY_OK("fw %s", id_of(0));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other partial -", hix(0), (unsigned)was[0]));
    /* the tile does not go on where it was: it knows nothing of it */
    say_write(id_of(0), 2400, FW_CHUNK);
    CHECK(has_linef("tile %d: failed, at 0", hix(0)));
    say("fw %s commit", id_of(0));
    CHECK(has_linef("tile %d: failed, at 0", hix(0)));

    /* in the last word of all: the one that says the image is whole */
    SAY_OK("fw %s begin %u", id_of(0), (unsigned)PROG_LEN);
    CHECK(send_pieces(id_of(0), 0, PROG_LEN));
    CHECK(until_flashing(&s.tile[0].n, "fw %s commit", id_of(0)));
    sim_power(&s, 0, false);
    sim_run(&s, 1000);
    sim_power(&s, 0, true);
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_A);
    CHECK(!s.tile[0].n.trial);
    SAY_OK("fw %s", id_of(0));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other partial %08x", hix(0), (unsigned)was[0], (unsigned)crc));

    /* The hub goes (its plug was pulled) with a tile half way. The tile
     * waits; whoever comes back can go on from where it says it is. */
    SAY_OK("fw %s begin %u", id_of(1), (unsigned)PROG_LEN);
    CHECK(send_pieces(id_of(1), 0, 1440));
    sim_power(&s, SIM_HUB, false);
    sim_run(&s, 2000);
    sim_power(&s, SIM_HUB, true);
    sim_run(&s, 4000);
    check_settled();
    SAY_OK("fw %s", id_of(1));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other partial -, receiving at 1440", hix(1), (unsigned)was[1]));
    say_write(id_of(1), 0, FW_CHUNK);
    CHECK(has_linef("tile %d: value not allowed, at 1440", hix(1)));
    CHECK(send_pieces(id_of(1), 1440, PROG_LEN));
    SAY_OK("fw %s commit", id_of(1));

    /* The power goes before anybody said `reboot`: the new program starts
     * all the same, on trial. It goes again before anybody confirmed: the
     * trial is over, the old program is back. */
    power_cycle();
    check_settled();
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_B);
    CHECK(s.tile[1].n.trial);
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_A);
    power_cycle();
    check_settled();
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_A);
    CHECK(!s.tile[1].n.trial);
    SAY_OK("fw %s", id_of(1));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other tried %08x", hix(1), (unsigned)was[1], (unsigned)crc));

    /* The hub's own, in the middle of the image. */
    crc = make_program(KIND_HUB, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 1920);
    SAY_OK("fw hub begin %u", (unsigned)PROG_LEN);
    CHECK(send_pieces("hub", 0, 3360));
    CHECK(until_flashing(&s.hub.n, "%s", write_line("hub", 3360, FW_CHUNK)));
    sim_power(&s, SIM_HUB, false);
    sim_run(&s, 500);
    sim_power(&s, SIM_HUB, true);
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(s.hub.n.slot, FW_SLOT_A);
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs a none 0003 %08x, other partial -", (unsigned)was[2]));

    /* Sent again from the start, each of them takes it. */
    CHECK(send_program("hub"));
    make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 1910);
    CHECK(send_program(id_of(0)));
    CHECK(send_program(id_of(1)));
    SAY_OK("reboot all");
    SAY_OK("reboot hub");
    sim_run(&s, 4000);
    check_settled();
    SAY_OK("fw all confirm");
    SAY_OK("fw hub confirm");
    power_cycle();
    check_settled();
    for (int i = SIM_HUB; i < 2; i++) {
        const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
        CHECK_EQ(n->slot, FW_SLOT_B);
        CHECK(!n->trial);
        CHECK_EQ(n->no_program, 0);
        CHECK_EQ(n->chip.stray, 0);
    }
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs b good 0102 %08x, other none %08x", (unsigned)crc, (unsigned)was[2]));
}

/* Programs a node must not start: somebody else's, one built for the slot
 * it would overwrite itself in, one that was damaged on the way. */
static void firmware_refused(void)
{
    start(201);
    grid(2, 1, 0x02);
    sim_run(&s, 3500);
    check_settled();
    uint32_t was = slot_crc(&s.tile[0].n, FW_SLOT_A);

    /* a hub's program for a tile, and a tile's for the hub */
    uint32_t crc = make_program(KIND_HUB, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 2010);
    CHECK(!send_program(id_of(0)));
    CHECK(has_linef("tile %d: failed, at 0", hix(0)));
    CHECK(has_line("error: 1 failed"));
    SAY_OK("fw %s", id_of(0));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other partial %08x", hix(0), (unsigned)was, (unsigned)crc));
    make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 2011);
    CHECK(!send_program("hub"));
    CHECK(has_line("hub: failed, at 0"));

    /* built for the first slot, which is where the node runs */
    make_program(KIND_TILE, FW_SLOT_A, V_NEW, SIM_ACT_RUN, 2012);
    CHECK(!send_program(id_of(1)));
    CHECK(has_linef("tile %d: failed, at 0", hix(1)));
    make_program(KIND_HUB, FW_SLOT_A, V_NEW, SIM_ACT_RUN, 2013);
    CHECK(!send_program("hub"));
    CHECK(has_line("hub: failed, at 0"));

    /* one bit wrong */
    make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 2014);
    prog[3000] ^= 0x10;
    CHECK(!send_program(id_of(1)));
    CHECK(has_linef("tile %d: failed, at 0", hix(1)));
    SAY_OK("fw %s", id_of(1));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other partial -", hix(1),
                    (unsigned)slot_crc(&s.tile[1].n, FW_SLOT_A)));

    /* not all of it; a piece twice; a piece left out */
    make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 2015);
    SAY_OK("fw %s begin %u", id_of(0), (unsigned)PROG_LEN);
    CHECK(send_pieces(id_of(0), 0, 960));
    say("fw %s commit", id_of(0));
    CHECK(has_linef("tile %d: value not allowed, at 960", hix(0)));
    say_write(id_of(0), 912, FW_CHUNK);
    CHECK(has_linef("tile %d: value not allowed, at 960", hix(0)));
    say_write(id_of(0), 1008, FW_CHUNK);
    CHECK(has_linef("tile %d: value not allowed, at 960", hix(0)));
    CHECK(send_pieces(id_of(0), 960, PROG_LEN));
    say("fw %s write %u 00000000", id_of(0), (unsigned)PROG_LEN);       /* past the end */
    CHECK(has_linef("tile %d: value not allowed, at %u", hix(0), (unsigned)PROG_LEN));
    SAY_OK("fw %s commit", id_of(0));

    /* None of the refused ones is ever started. */
    SAY_OK("reboot all");
    SAY_OK("reboot hub");
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_B);
    CHECK(s.tile[0].n.trial);
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_A);
    CHECK(!s.tile[1].n.trial);
    CHECK_EQ(s.hub.n.slot, FW_SLOT_A);
    CHECK(!s.hub.n.trial);
    power_cycle();
    power_cycle();
    check_settled();
    for (int i = SIM_HUB; i < 2; i++) {
        const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
        CHECK_EQ(n->slot, FW_SLOT_A);
        CHECK(!n->trial);
        CHECK_EQ(n->no_program, 0);
    }
}

/* Type `reboot hub` and run until the hub's chip has reset. */
static void hub_reset(void)
{
    unsigned boots = s.hub.n.reboots;

    SAY_OK("reboot hub");
    for (int ms = 0; ms < 1000 && s.hub.n.reboots == boots; ms++)
        sim_run(&s, 1);
    CHECK_EQ(s.hub.n.reboots, boots + 1);
}

static bool tiles_dark(void)
{
    for (int i = 0; i < s.ntiles; i++) {
        if (s.tile[i].n.powered || s.tile[i].n.boot_at)
            return false;
    }
    return true;
}

/* The tiles have their power through the hub, as on the real boards, and
 * the hub's switches are off whenever its chip starts: every restart of the
 * hub is a power cut for every tile. What that makes of an update. */
static void power_through_the_hub(void)
{
    uint32_t was[3], crc[3];

    start(211);
    s.hub_feeds = true;
    grid(2, 1, 0x02);

    /* Nobody has power before the hub's program switches it on. */
    CHECK(tiles_dark());
    sim_run(&s, SIM_FEED_MS - 10);
    CHECK(tiles_dark());
    sim_run(&s, 10 + SIM_BOOT_MS + 1);
    CHECK(alive(0) && alive(1));
    sim_run(&s, 3500);
    check_settled();
    for (int i = 0; i < 2; i++)
        was[i] = slot_crc(&s.tile[i].n, FW_SLOT_A);
    was[2] = slot_crc(&s.hub.n, FW_SLOT_A);

    /* The hub restarts on command: the tiles are off with it and start
     * afresh. That is no restart of their own. */
    hub_reset();
    sim_run(&s, 1);
    CHECK(tiles_dark());
    sim_run(&s, SIM_BOOT_MS + SIM_FEED_MS - 10);
    CHECK(s.hub.n.powered);
    CHECK(tiles_dark());
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(s.tile[0].n.reboots, 0);
    CHECK_EQ(s.tile[1].n.reboots, 0);

    /* A tile that was half way through a new program knows nothing of it
     * afterwards. (With power of its own it would: firmware_power_cut.) */
    make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 2110);
    SAY_OK("fw %s begin %u", id_of(1), (unsigned)PROG_LEN);
    CHECK(send_pieces(id_of(1), 0, 1440));
    hub_reset();
    sim_run(&s, 4000);
    check_settled();
    SAY_OK("fw %s", id_of(1));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other partial -", hix(1), (unsigned)was[1]));
    say_write(id_of(1), 1440, FW_CHUNK);
    CHECK(has_linef("tile %d: failed, at 0", hix(1)));

    /* Both tiles get a program. One is told to restart and runs it on
     * trial; the other has it waiting. Then the hub restarts. For the first
     * the trial is over: it is back in its old program. The second starts
     * its new one. So tools/update.py restarts the hub first, and tells a
     * tile to restart only after. */
    for (int i = 0; i < 2; i++) {
        crc[i] = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 2111u + (unsigned)i);
        CHECK(send_program(id_of(i)));
    }
    SAY_OK("reboot %s", id_of(1));
    sim_run(&s, 3000);
    check_settled();
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_B);
    CHECK(s.tile[1].n.trial);
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_A);
    hub_reset();
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_A);
    CHECK(!s.tile[1].n.trial);
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_B);
    CHECK(s.tile[0].n.trial);
    SAY_OK("fw all");
    CHECK(has_linef("tile %d: runs b tried 0102 %08x, other none %08x", hix(0), (unsigned)crc[0], (unsigned)was[0]));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other tried %08x", hix(1), (unsigned)was[1], (unsigned)crc[1]));

    /* Confirmed, it stays through the hub's next restart. */
    SAY_OK("fw %s confirm", id_of(0));
    hub_reset();
    sim_run(&s, 4000);
    check_settled();
    SAY_OK("fw all");
    CHECK(has_linef("tile %d: runs b good 0102 %08x, other none %08x", hix(0), (unsigned)crc[0], (unsigned)was[0]));
    CHECK(has_linef("tile %d: runs a none 0003 %08x, other tried %08x", hix(1), (unsigned)was[1], (unsigned)crc[1]));

    /* A new program for the hub that hangs: no tile has power until the
     * watchdog has brought the old one back. */
    crc[2] = make_program(KIND_HUB, FW_SLOT_B, V_NEW, SIM_ACT_HANG, 2113);
    CHECK(send_program("hub"));
    hub_reset();
    sim_run(&s, SIM_WDT_MS - 500);
    CHECK_EQ(s.hub.n.act, SIM_ACT_HANG);
    CHECK(tiles_dark());
    sim_run(&s, 5000);
    CHECK_EQ(s.hub.n.wdt_resets, 1);
    CHECK_EQ(s.hub.n.slot, FW_SLOT_A);
    check_settled();
    SAY_OK("fw hub");
    CHECK(has_linef("hub: runs a none 0003 %08x, other tried %08x", (unsigned)was[2], (unsigned)crc[2]));

    /* The hub in its ROM feeds nobody either, for as long as it sits there. */
    SAY_OK("bootloader hub");
    sim_run(&s, 1000);
    CHECK(s.hub.n.halted);
    CHECK(tiles_dark());
    sim_run(&s, 5000);
    CHECK(tiles_dark());

    /* (A test may change its mind at any time: with power of their own the
     * tiles start, and they stop when it is taken away again.) */
    s.hub_feeds = false;
    sim_run(&s, SIM_BOOT_MS + 1);
    CHECK(alive(0) && alive(1));
    s.hub_feeds = true;
    sim_run(&s, 1);
    CHECK(tiles_dark());

    sim_power(&s, SIM_HUB, false);
    sim_run(&s, 100);
    sim_power(&s, SIM_HUB, true);
    sim_run(&s, 4000);
    check_settled();

    /* A tile that is switched off stays off when the hub feeds the others;
     * switched on while the hub is off, it starts when the hub feeds it. */
    sim_power(&s, 0, false);
    hub_reset();
    sim_run(&s, 4000);
    CHECK(!s.tile[0].n.powered);
    CHECK(alive(1));
    check_settled();
    sim_power(&s, SIM_HUB, false);
    sim_power(&s, 0, true);
    sim_run(&s, 500);
    CHECK(tiles_dark());
    sim_power(&s, SIM_HUB, true);
    sim_run(&s, SIM_BOOT_MS + SIM_FEED_MS - 10);
    CHECK(tiles_dark());
    sim_run(&s, 4000);
    check_settled();
    SAY_OK("tiles");
    CHECK(has_line("2 tiles"));

    /* After all of which it is a keyboard, and nothing in flash is damaged. */
    midi_clear();
    for (int i = 0; i < 2; i++) {
        press(i, 9, 20);
        sim_run(&s, 100);
        lift(i, 9, 20);
        sim_run(&s, 100);
    }
    CHECK_EQ(midi_count(0x90, -1), 2);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(s.tile[0].n.reboots, 0);
    CHECK_EQ(s.tile[1].n.reboots, 1);
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_B);
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_A);
    for (int i = SIM_HUB; i < 2; i++) {
        const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
        CHECK(!n->trial);
        CHECK_EQ(n->no_program, 0);
        CHECK_EQ(n->chip.stray, 0);
        CHECK_EQ(n->chip.rewrites, 0);
    }
}

/* ---------------------------------------------------------------- how fast --- */

static link_t *cable_link(int c, int end)
{
    int n = s.cable[c].node[end];

    return n == SIM_HUB ? &H()->node.port[0].link : &T(n)->node.port[s.cable[c].port[end]].link;
}

static const sim_port_t *cable_port(int c, int end)
{
    int n = s.cable[c].node[end];

    return n == SIM_HUB ? &s.hub.port[0] : &s.tile[n].port[s.cable[c].port[end]];
}

/* Both ends of a cable are up and at `rate`, the programs and the UARTs,
 * and neither is in the middle of a change. */
static bool cable_at(int c, uint8_t rate)
{
    for (int e = 0; e < 2; e++) {
        const link_t *l = cable_link(c, e);

        if (!l->up || l->rate != rate || cable_port(c, e)->baud != rate_baud(rate) ||
            l->rate_state != (rate == RATE_BASE ? RS_BASE : RS_FAST))
            return false;
    }
    return true;
}

static int cables_at(uint8_t rate)
{
    int n = 0;

    for (int c = 0; c < s.ncables; c++)
        n += cable_at(c, rate);
    return n;
}

/* Frames that came in broken, anywhere. */
static unsigned bad_frames(void)
{
    unsigned n = H()->node.crc_drops;

    for (int i = 0; i < s.ntiles; i++)
        n += T(i)->node.crc_drops;
    return n;
}

/* Run until every cable is at 4 Mbaud, `limit` ms at most. Returns how
 * long it took. */
static uint32_t until_all_fast(uint32_t limit)
{
    uint32_t ms = 0;

    while (ms < limit && cables_at(RATE_4M) < s.ncables) {
        sim_run(&s, 1);
        ms++;
    }
    return ms;
}

/* A keyboard of tiles that all know both rates: every cable ends up at
 * 4 Mbaud, and not a frame is spoilt on the way there. */
static void every_cable_at_4_mbaud(void)
{
    start(301);
    grid(3, 3, 0x0A5A);
    uint32_t ms = until_all_fast(3500);
    printf("  rates: 13 cables at 4 Mbaud %u ms after the start\n", (unsigned)ms);
    CHECK(ms < 2500);
    sim_run(&s, 3500 - ms);
    check_settled();
    CHECK_EQ(cables_at(RATE_4M), 13);
    CHECK_EQ(bad_frames(), 0);
    for (int c = 0; c < s.ncables; c++) {
        for (int e = 0; e < 2; e++) {
            CHECK_EQ(cable_link(c, e)->rate_fails, 0);
            CHECK(cable_link(c, e)->proven);
            CHECK_EQ(link_slow(cable_link(c, e)), SLOW_NOT);
        }
    }

    SAY_OK("grid");
    CHECK_EQ(lines_with("slow:"), 0);
    SAY_OK("tiles");
    CHECK(strstr(s.text, "Mbaud") == NULL);
    SAY_OK("stats");
    CHECK(has_line("cable: 0 bad frames, 0 dropped from a full queue, 4 Mbaud"));
    SAY_OK("info %s", id_of(2));
    CHECK(has_line("E: the hub, 4 Mbaud"));
    CHECK(has_linef("W: tile %d port E, 4 Mbaud", hix(1)));
    CHECK(has_linef("N: tile %d port S, 4 Mbaud", hix(5)));
    CHECK(has_line("S: nobody"));

    midi_clear();
    tap_clear();
    play(2000, 4);
    for (int i = 0; i < 9; i++)
        CHECK_EQ(tap.up[i][UP(FT_NOTE)], 10);   /* five times down and up */
    CHECK_EQ(midi_count(0x90, -1), midi_count(0x80, -1));
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
    CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);
    CHECK_EQ(tap.dups, 0);
    CHECK_EQ(bad_frames(), 0);
    CHECK_EQ(cables_at(RATE_4M), 13);
}

/* Four tiles in a row all streaming their ADC values, as in
 * full_queues_drop_the_stream(): cables at 4 Mbaud carry all of it. */
static void fast_cables_carry_the_streams(void)
{
    start(302);
    grid(4, 1, 0x05);
    sim_run(&s, 3500);
    check_settled();
    CHECK_EQ(cables_at(RATE_4M), 4);

    SAY_OK("tset all rawinterval 2");
    for (int i = 0; i < 4; i++) {
        SAY_OK("adc %08x on", (unsigned)T(i)->node.id);
        H()->stream_adc = 0;    /* the streams run; printing them would only fill the test's buffer */
    }
    sim_run(&s, 300);
    tap_clear();
    sim_run(&s, 2000);

    unsigned raw_made = 0, raw_in = 0;
    for (int i = 0; i < 4; i++) {
        raw_made += tap.made[i][UP(FT_RAW)];
        raw_in += tap.up[i][UP(FT_RAW)];
        CHECK_EQ(T(i)->node.queue_drops, 0);
    }
    CHECK_NEAR(raw_made, 8000, 100);    /* 1000 frames a second from each */
    CHECK(raw_made - raw_in < 40);      /* but for those on their way */
    CHECK_EQ(bad_frames(), 0);
    SAY_OK("ping all");
    CHECK_EQ(lines_with("tile "), 4);
    SAY_OK("adc off");
    sim_run(&s, 200);
    check_settled();
}

/* The console printed a line that starts with `head` and has `part` in it. */
static bool line_has(const char *head, const char *part)
{
    size_t n = strlen(head), m = strlen(part);

    for (const char *p = s.text, *e; (e = strstr(p, "\r\n")) != NULL; p = e + 2) {
        if ((size_t)(e - p) < n || strncmp(p, head, n))
            continue;
        for (const char *q = p; q + m <= e; q++) {
            if (!strncmp(q, part, m))
                return true;
        }
    }
    return false;
}

/* The start of a tile's line in `tiles`. */
static const char *tiles_head(int i)
{
    static char text[2][24];
    static int turn;
    char *t = text[turn++ % 2];

    snprintf(t, sizeof text[0], "%d %08x ", hix(i), (unsigned)T(i)->node.id);
    return t;
}

/* A tile that still runs the program from before the two rates, between two
 * that know both. Its cables stay at 1 Mbaud and everything works, the
 * console says which cables and why, and a new program for it, sent over
 * those cables, brings them to 4 Mbaud. Then a tile is given an old program. */
static void old_tile_between_new_ones(void)
{
    start(303);
    grid(3, 1, 0x02);
    sim_factory(&s, 1, SIM_ACT_OLD);
    sim_run(&s, 3500);
    check_settled();
    CHECK(cable_at(hubcab, RATE_4M));
    CHECK(cable_at(ecab[0][0], RATE_BASE));
    CHECK(cable_at(ecab[1][0], RATE_BASE));
    CHECK_EQ(bad_frames(), 0);
    for (int c = 0; c < s.ncables; c++) {       /* nobody tried */
        CHECK_EQ(cable_link(c, 0)->rate_fails, 0);
        CHECK_EQ(cable_link(c, 1)->rate_fails, 0);
    }

    SAY_OK("tiles");
    CHECK(line_has(tiles_head(0), " fw 0003"));
    CHECK(line_has(tiles_head(0), " E at 1 Mbaud"));
    CHECK(line_has(tiles_head(1), " fw 0001"));
    CHECK(!line_has(tiles_head(1), "Mbaud"));   /* it does not know of rates */
    CHECK(line_has(tiles_head(2), " W at 1 Mbaud"));
    CHECK(!line_has(tiles_head(2), " E at"));
    SAY_OK("grid");
    CHECK_EQ(lines_with("slow:"), 2);
    CHECK(has_linef("slow: tile %d port E to tile %d port W, 1 Mbaud: tile %d offers no more", hix(0), hix(1),
                    hix(1)));
    CHECK(has_linef("slow: tile %d port W to tile %d port E, 1 Mbaud: tile %d offers no more", hix(2), hix(1),
                    hix(1)));
    SAY_OK("info %s", id_of(1));
    CHECK_EQ(lines_with("firmware 0001, "), 1);
    CHECK(has_linef("W: tile %d port E", hix(0)));
    CHECK(has_linef("E: tile %d port W", hix(2)));
    SAY_OK("info %s", id_of(0));
    CHECK(has_linef("E: tile %d port W, 1 Mbaud: tile %d offers no more", hix(1), hix(1)));
    SAY_OK("info %s", id_of(2));
    CHECK(has_line("E: the hub, 4 Mbaud"));

    midi_clear();
    tap_clear();
    play(2000, 4);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(tap.up[i][UP(FT_NOTE)], 10);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
    CHECK_EQ(tap.dups, 0);
    CHECK_EQ(bad_frames(), 0);

    /* The new program for it goes through the hub and tile 2, at 1 Mbaud the last part. */
    uint32_t was = slot_crc(&s.tile[1].n, FW_SLOT_A);
    uint32_t crc = make_program(KIND_TILE, FW_SLOT_B, V_NEW, SIM_ACT_RUN, 3031);
    CHECK(send_program(id_of(1)));
    SAY_OK("reboot %s", id_of(1));
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(s.tile[1].n.slot, FW_SLOT_B);
    CHECK_EQ(cables_at(RATE_4M), 3);
    SAY_OK("fw %s confirm", id_of(1));
    SAY_OK("fw %s", id_of(1));
    CHECK(has_linef("tile %d: runs b good %04x %08x, other none %08x", hix(1), V_NEW, (unsigned)crc,
                    (unsigned)was));
    SAY_OK("grid");
    CHECK_EQ(lines_with("slow:"), 0);
    SAY_OK("tiles");
    CHECK(strstr(s.text, "Mbaud") == NULL);
    CHECK(line_has(tiles_head(1), " fw 0003"));   /* what runs here says this PC's number */
    CHECK_EQ(H()->stats.silent, 0);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(s.tile[i].n.rx_overruns, 0);

    /* And the other way: tile 0 gets a program that knows one rate. Tile 1,
     * at 4 Mbaud, hears rubbish from it until its link times out; then both
     * are at 1 Mbaud. */
    was = slot_crc(&s.tile[0].n, FW_SLOT_A);
    crc = make_program(KIND_TILE, FW_SLOT_B, V_NEW + 1, SIM_ACT_OLD, 3032);
    CHECK(send_program(id_of(0)));
    SAY_OK("reboot %s", id_of(0));
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(s.tile[0].n.slot, FW_SLOT_B);
    CHECK(cable_at(ecab[0][0], RATE_BASE));
    CHECK(cable_at(ecab[1][0], RATE_4M));
    CHECK(cable_at(hubcab, RATE_4M));
    CHECK_EQ(cable_link(ecab[0][0], 1)->rate_fails, 0);     /* a link that had worked: not a try that failed */
    SAY_OK("fw %s confirm", id_of(0));
    SAY_OK("fw %s", id_of(0));
    CHECK(has_linef("tile %d: runs b good %04x %08x, other none %08x", hix(0), V_NEW + 1, (unsigned)crc,
                    (unsigned)was));
    SAY_OK("grid");
    CHECK_EQ(lines_with("slow:"), 1);
    CHECK(has_linef("slow: tile %d port W to tile %d port E, 1 Mbaud: tile %d offers no more", hix(1), hix(0),
                    hix(0)));
    SAY_OK("tiles");
    CHECK(line_has(tiles_head(0), " fw 0103"));
    midi_clear();
    tap_clear();
    play(1200, 6);
    for (int i = 0; i < 3; i++)
        CHECK_EQ(tap.up[i][UP(FT_NOTE)], 6);
    CHECK_EQ(H()->stats.notes_lost, 0);
}

/* A keyboard whose hub and tiles all run the program from before the two
 * rates takes the new programs through the hub, as tools/update.py sends
 * them, and is at 4 Mbaud after the restart. Then it takes old ones again. */
static void old_keyboard_takes_the_new_programs(void)
{
    start(304);
    grid(2, 2, 0x09);
    for (int i = SIM_HUB; i < 4; i++)
        sim_factory(&s, i, SIM_ACT_OLD);
    sim_run(&s, 3500);
    check_settled();
    CHECK_EQ(cables_at(RATE_BASE), 5);
    CHECK_EQ(bad_frames(), 0);
    SAY_OK("tiles");
    CHECK_EQ(lines_with("tile"), 0);
    for (int i = 0; i < 4; i++) {
        CHECK(line_has(tiles_head(i), " fw 0001"));
        CHECK(!HT(i)->have_rates);
    }
    SAY_OK("grid");
    CHECK_EQ(lines_with("slow:"), 0);       /* nobody here knows of a faster rate */

    for (int round = 0; round < 2; round++) {
        uint8_t to = round ? FW_SLOT_A : FW_SLOT_B;
        uint8_t act = round ? SIM_ACT_OLD : SIM_ACT_RUN;
        uint8_t rate = round ? RATE_BASE : RATE_4M;
        uint16_t version = (uint16_t)(V_NEW + round);

        midi_clear();
        tap_clear();
        for (int i = 0; i < 4; i++) {
            make_program(KIND_TILE, to, version, act, 3040u + 10u * (unsigned)round + (unsigned)i);
            CHECK(send_program(id_of(i)));
        }
        make_program(KIND_HUB, to, version, act, 3049u + 10u * (unsigned)round);
        CHECK(send_program("hub"));
        CHECK_EQ(H()->stats.silent, 0);
        SAY_OK("reboot all");
        SAY_OK("reboot hub");
        sim_run(&s, 4000);
        check_settled();
        CHECK_EQ(cables_at(rate), 5);
        for (int i = SIM_HUB; i < 4; i++) {
            const sim_node_t *n = i == SIM_HUB ? &s.hub.n : &s.tile[i].n;
            CHECK_EQ(n->slot, to);
            CHECK(n->trial);
            CHECK_EQ(n->rx_overruns, 0);
        }
        SAY_OK("fw all confirm");
        SAY_OK("fw hub confirm");
        SAY_OK("fw all");
        CHECK_EQ(lines_with("tile "), 4);
        for (int i = 0; i < 4; i++) {
            char head[48];

            snprintf(head, sizeof head, "tile %d: runs %c good %04x ", hix(i), round ? 'a' : 'b', version);
            CHECK_EQ(lines_with(head), 1);
        }
        for (int c = 0; c < s.ncables; c++) {
            CHECK_EQ(cable_link(c, 0)->rate_fails, 0);
            CHECK_EQ(cable_link(c, 1)->rate_fails, 0);
        }
        play(1200, 9);
        for (int i = 0; i < 4; i++)
            CHECK_EQ(tap.up[i][UP(FT_NOTE)], 6);
        CHECK_EQ(H()->stats.notes_lost, 0);
        CHECK_EQ(midi_sounding(), 0);
        if (round == 0) {
            SAY_OK("grid");
            CHECK_EQ(lines_with("slow:"), 0);
        }
    }
}

/* A cable that carries 1 Mbaud and not 4, in one direction or both. Its
 * ends try RATE_TRIES times, RATE_RETRY_MS apart, and then stay at 1 Mbaud.
 * The link is never down for it, nobody loses the hub and no note is lost;
 * what goes through that cable waits while a try lasts. */
static void cable_too_bad_for_4_mbaud(void)
{
    static const struct { int which; bool dead[2]; } cases[] = {
        { 0, { true, false } },     /* tile 1 to tile 2: what tile 1 says */
        { 0, { false, true } },     /* ... what tile 2 says */
        { 1, { true, true } },      /* the hub's cable, both ways */
        { 2, { true, true } },      /* tile 0 to tile 1 */
    };

    for (unsigned k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        start(310 + k);
        grid(3, 1, k);
        int c = cases[k].which == 0 ? ecab[1][0] : cases[k].which == 1 ? hubcab : ecab[0][0];
        s.cable[c].fast_dead[0] = cases[k].dead[0];
        s.cable[c].fast_dead[1] = cases[k].dead[1];
        sim_run(&s, 1500);
        check_settled();

        /* the first try is over, the second not yet due */
        CHECK(cable_at(c, RATE_BASE));
        CHECK_EQ(cables_at(RATE_4M), 2);
        CHECK_EQ(cable_link(c, 0)->rate_fails, 1);
        CHECK_EQ(cable_link(c, 1)->rate_fails, 1);
        CHECK_EQ(link_slow(cable_link(c, 0)), SLOW_RETRY);
        sim_run(&s, 100);       /* ... and an INFO that says so, if it was just then */
        SAY_OK("grid");
        CHECK_EQ(lines_with("slow:"), 1);
        CHECK(strstr(s.text, ", 1 Mbaud: a try at more failed, the next is to come\r\n") != NULL);

        uint8_t epoch[3];
        unsigned downs = 0, held_most = 0, held = 0;
        for (int i = 0; i < 3; i++)
            epoch[i] = T(i)->node.epoch;
        midi_clear();
        tap_clear();
        for (uint32_t t = 0; t < 8000; t++) {
            for (int i = 0; i < 3; i++) {
                uint32_t at = (t + 400u - 40u * (uint32_t)i) % 400u;
                if (at == 0)
                    press(i, 4, 10);
                else if (at == 120)
                    lift(i, 4, 10);
            }
            sim_run(&s, 1);
            for (int e = 0; e < 2; e++)
                downs += !cable_link(c, e)->up;
            held = link_holds(cable_link(c, 0)) || link_holds(cable_link(c, 1)) ? held + 1 : 0;
            if (held > held_most)
                held_most = held;
        }
        sim_run(&s, 1500);

        check_settled();
        CHECK_EQ(downs, 0);
        CHECK(held_most > RATE_TRY_MS - 10 && held_most < RATE_TRY_MS + 20);
        for (int i = 0; i < 3; i++) {
            CHECK_EQ(T(i)->node.epoch, epoch[i]);       /* nobody lost the hub */
            CHECK_EQ(tap.up[i][UP(FT_NOTE)], 40);       /* 20 times down and up */
            CHECK_EQ(T(i)->node.queue_drops, 0);
        }
        CHECK_EQ(H()->stats.silent, 0);
        CHECK_EQ(H()->stats.notes_lost, 0);
        CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);
        CHECK_EQ(midi_sounding(), 0);
        CHECK_EQ(tap.dups, 0);

        CHECK(cable_at(c, RATE_BASE));
        CHECK_EQ(cables_at(RATE_4M), 2);
        for (int e = 0; e < 2; e++) {
            CHECK_EQ(cable_link(c, e)->rate_fails, RATE_TRIES);
            CHECK_EQ(link_slow(cable_link(c, e)), SLOW_GAVE_UP);
        }
        SAY_OK("grid");
        CHECK_EQ(lines_with("slow:"), 1);
        if (c == hubcab) {
            CHECK(has_linef("slow: the hub to tile %d port E, 1 Mbaud: %d tries at more failed", hix(2),
                            RATE_TRIES));
        } else {
            int w = c == ecab[1][0] ? 1 : 0;        /* the cable's western tile */
            int say = T(w)->node.id < T(w + 1)->node.id ? w : w + 1;

            CHECK(has_linef("slow: tile %d port %c to tile %d port %c, 1 Mbaud: %d tries at more failed",
                            hix(say), say == w ? 'E' : 'W', hix(say == w ? w + 1 : w), say == w ? 'W' : 'E',
                            RATE_TRIES));
        }
        SAY_OK("stats");
        if (c == hubcab)
            CHECK_EQ(lines_with("cable: "), 1);
        CHECK(c != hubcab || strstr(s.text, ", 1 Mbaud: 4 tries at more failed\r\n") != NULL);

        /* No try after the last. */
        sim_run(&s, 3 * RATE_RETRY_MS);
        CHECK_EQ(cable_link(c, 0)->rate_fails, RATE_TRIES);
        CHECK(cable_at(c, RATE_BASE));

        /* Another tile on that port is another matter. (Here: the same one
         * after its cable was out long enough to be forgotten is not.) */
        if (c != hubcab) {
            sim_unplug(&s, c);
            sim_run(&s, 1000);
            s.cable[c].fast_dead[0] = s.cable[c].fast_dead[1] = false;
            sim_plug(&s, c);
            sim_run(&s, 3500);
            check_settled();
            CHECK(cable_at(c, RATE_BASE));      /* the same neighbour: still none */
        }
    }
}

/* One cable of a row of three that is otherwise held at 1 Mbaud, and what
 * is seen on it while the tiles are played, step by step. */
static struct {
    int c;
    uint32_t steps;
    unsigned presses;               /* each tile's, so far */
    unsigned downs;                 /* steps with an end of the cable down */
    unsigned held, held_most;       /* steps in a row with an end holding its frames back */
    uint8_t epoch[3];
} one;

static void one_cable_start(uint32_t seed)
{
    start(seed);
    grid(3, 1, seed & 7u);
    slow_cables();
    sim_run(&s, 1500);
    check_settled();
    CHECK_EQ(cables_at(RATE_BASE), 3);

    memset(&one, 0, sizeof one);
    one.c = ecab[0][0];
    for (int i = 0; i < 3; i++)
        one.epoch[i] = T(i)->node.epoch;
    midi_clear();
    tap_clear();
    for (int e = 0; e < 2; e++)
        cable_link(one.c, e)->rate_max = RATE_4M;
}

/* One step. Every tile's key 4 goes down for 120 ms in every 400. */
static void one_cable_step(void)
{
    if (one.steps % SIM_STEPS_PER_MS == 0) {
        uint32_t ms = one.steps / SIM_STEPS_PER_MS;

        for (int i = 0; i < 3; i++) {
            uint32_t at = (ms + 400u - 40u * (uint32_t)i) % 400u;
            if (at == 0)
                press(i, 4, 10);
            else if (at == 120)
                lift(i, 4, 10);
        }
        one.presses += ms % 400u == 0;
    }
    sim_step(&s);
    one.steps++;
    one.downs += !cable_link(one.c, 0)->up || !cable_link(one.c, 1)->up;
    one.held = link_holds(cable_link(one.c, 0)) || link_holds(cable_link(one.c, 1)) ? one.held + 1 : 0;
    if (one.held > one.held_most)
        one.held_most = one.held;
}

static void one_cable_ms(uint32_t ms)
{
    for (uint32_t i = 0; i < ms * SIM_STEPS_PER_MS; i++)
        one_cable_step();
}

/* Not a note was lost, and nobody lost the hub. To be called a multiple of
 * 400 ms after the start. */
static void one_cable_check(void)
{
    sim_run(&s, 600);
    one.steps += 600 * SIM_STEPS_PER_MS;
    check_settled();
    CHECK_EQ(one.downs, 0);
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(T(i)->node.epoch, one.epoch[i]);
        CHECK_EQ(tap.up[i][UP(FT_NOTE)], 2 * one.presses);
        CHECK_EQ(T(i)->node.queue_drops, 0);
    }
    CHECK_EQ(H()->stats.silent, 0);
    CHECK_EQ(H()->stats.notes_lost, 0);
    CHECK_EQ(H()->stats.healed_on + H()->stats.healed_off, 0);
    CHECK_EQ(midi_sounding(), 0);
    CHECK_EQ(tap.dups, 0);
}

/* The asking is lost on the way, or the GO that answers it. The asker
 * holds its frames back until it knows where the other end is, which after
 * a lost GO is when that end comes back from the faster rate. The cable
 * stays up and loses nothing, and the next asking takes it to 4 Mbaud. */
static void rate_change_loses_a_hello(void)
{
    for (int what = 0; what < 2; what++) {      /* the asking; the GO */
        one_cable_start(330 + (uint32_t)what);
        int c = one.c, end = -1;

        /* until that very HELLO is the next to leave */
        while (one.steps < 500 * SIM_STEPS_PER_MS && end < 0) {
            one_cable_step();
            for (int e = 0; e < 2; e++) {
                if (what == 0 ? cable_link(c, e)->ask_due : cable_link(c, e)->go_due)
                    end = e;
            }
        }
        CHECK(end >= 0);
        if (end < 0)
            continue;
        CHECK_EQ(cable_link(c, end)->lead, what == 0);
        sim_drop(&s, c, end, FT_HELLO, 1);
        int asker = what == 0 ? end : !end;
        unsigned bad = bad_frames();

        one_cable_ms(400);
        CHECK_EQ(s.cable[c].lost[end], 1);
        CHECK(cable_at(c, RATE_BASE));
        unsigned held_ms = one.held_most / SIM_STEPS_PER_MS;
        if (what == 0) {
            /* "where are you?" "here": no longer than a GO may take, and a little */
            CHECK(held_ms >= RATE_HOLD_MS && held_ms <= RATE_HOLD_MS + 2 * RATE_CALL_MS + 2);
            CHECK_EQ(bad_frames(), bad);
        } else {
            CHECK(held_ms > RATE_TRY_MS - 10 && held_ms < RATE_TRY_MS + 20);
        }
        CHECK_EQ(cable_link(c, asker)->rate_fails, 0);      /* it never left the base rate */
        CHECK_EQ(cable_link(c, !asker)->rate_fails, what);
        CHECK_EQ(link_slow(cable_link(c, asker)), SLOW_NOT);
        CHECK_EQ(link_slow(cable_link(c, !asker)), what ? SLOW_RETRY : SLOW_NOT);

        while (one.steps % (400 * SIM_STEPS_PER_MS) != 0 || !cable_at(c, RATE_4M)) {
            one_cable_step();
            if (one.steps > 4000 * SIM_STEPS_PER_MS)
                break;
        }
        CHECK(cable_at(c, RATE_4M));
        CHECK(one.steps <= (500 + RATE_RETRY_MS + RATE_TRY_MS + 400) * SIM_STEPS_PER_MS);
        one_cable_check();
        CHECK_EQ(cables_at(RATE_BASE), 2);
        sim_run(&s, RATE_PROVEN_MS);
        CHECK_EQ(cable_link(c, 0)->rate_fails + cable_link(c, 1)->rate_fails, 0);
    }
}

/* The tile that is asked writes its flash just then, and reads the asking
 * 40 ms late. It answers with no GO (the asker might have stopped waiting
 * for one), but says where it is; nothing is lost, no try is counted as
 * failed, and the next asking takes the cable to 4 Mbaud. */
static void rate_asked_of_a_busy_tile(void)
{
    one_cable_start(340);
    int c = one.c, asker = -1;

    while (one.steps < 500 * SIM_STEPS_PER_MS && asker < 0) {
        one_cable_step();
        for (int e = 0; e < 2; e++) {
            if (cable_link(c, e)->ask_due)
                asker = e;
        }
    }
    CHECK(asker >= 0);
    if (asker < 0)
        return;
    sim_node_t *asked = &s.tile[s.cable[c].node[!asker]].n;
    asked->busy_until = s.t + 40 * SIM_STEPS_PER_MS;
    unsigned bad = bad_frames();

    one_cable_ms(30);
    CHECK_EQ(cable_link(c, asker)->rate_state, RS_BACK);    /* "where are you?" */
    CHECK_EQ(cable_link(c, !asker)->rate_state, RS_BASE);
    one_cable_ms(15);
    CHECK(cable_at(c, RATE_BASE));                          /* "here" */
    one_cable_ms(355);
    CHECK(cable_at(c, RATE_BASE));
    unsigned held_ms = one.held_most / SIM_STEPS_PER_MS;
    CHECK(held_ms >= 35 && held_ms <= 45);
    CHECK_EQ(bad_frames(), bad);
    for (int e = 0; e < 2; e++) {
        CHECK_EQ(cable_link(c, e)->rate_fails, 0);
        CHECK_EQ(link_slow(cable_link(c, e)), SLOW_NOT);
    }

    while (one.steps % (400 * SIM_STEPS_PER_MS) != 0 || !cable_at(c, RATE_4M)) {
        one_cable_step();
        if (one.steps > 4000 * SIM_STEPS_PER_MS)
            break;
    }
    CHECK(cable_at(c, RATE_4M));
    CHECK(one.steps <= (500 + RATE_RETRY_MS + 400 + 400) * SIM_STEPS_PER_MS);
    CHECK_EQ(bad_frames(), bad);
    one_cable_check();
}

/* A tile into its ROM and the hub's bridge over a keyboard at 4 Mbaud:
 * everybody starts again at 1 Mbaud when the quiet is over, and the cables
 * are at 4 Mbaud again soon after. */
static void rates_around_a_bridge(void)
{
    start(350);
    grid(3, 1, 0x05);
    sim_run(&s, 2500);
    check_settled();
    CHECK_EQ(cables_at(RATE_4M), 3);
    uint32_t id = T(0)->node.id;

    SAY_OK("bootloader %08x 2000", (unsigned)id);
    sim_run(&s, 60);
    SAY_OK("bridge 115200");
    CHECK(H()->bridging);
    sim_run(&s, 1700);
    CHECK(s.tile[0].n.halted);

    /* the quiet runs out: tiles 1 and 2 wait to be called, the hub says nothing */
    sim_run(&s, 1500);
    CHECK(!cable_link(ecab[1][0], 0)->up && !cable_link(ecab[1][0], 1)->up);
    CHECK_EQ(cable_link(ecab[1][0], 0)->rate, RATE_BASE);
    CHECK(!cable_link(hubcab, 1)->up);
    CHECK_EQ(cable_link(hubcab, 1)->rate, RATE_BASE);

    hub_bridge_end(H(), sim_now(&s, SIM_HUB));
    CHECK_EQ(hub_rate(H()), RATE_BASE);
    uint32_t ms = 0;
    while (ms < 2000 && !cable_at(hubcab, RATE_4M)) {
        sim_run(&s, 1);
        ms++;
    }
    CHECK(ms < 1200);       /* a dwell or two, HELLOs both ways, the change */
    sim_run(&s, 3000);
    check_settled();
    CHECK(HT(0) == NULL);
    CHECK_EQ(cables_at(RATE_4M), 2);

    sim_power(&s, 0, false);
    sim_run(&s, SIM_BOOT0_KEEP_MS + 100);       /* or it starts in its ROM again */
    sim_power(&s, 0, true);
    sim_run(&s, 2500);
    check_settled();
    CHECK_EQ(cables_at(RATE_4M), 3);
    for (int c = 0; c < s.ncables; c++) {
        CHECK_EQ(cable_link(c, 0)->rate_fails, 0);
        CHECK_EQ(cable_link(c, 1)->rate_fails, 0);
    }
}

/* ---------------------------------------------- a blank tile's first program --- */

/* DESIGN.md, "A blank tile's first program", on whole keyboards. The tiles
 * have their power through the hub; some of them are as the board house
 * sends them, with nothing in the chip; and the console is told what
 * tools/flash_tile.py --blank tells it. */

static const char port_char[] = "wnes";
static const int port_du[] = { -1, 0, 1, 0 }, port_dv[] = { 0, 1, 0, -1 };

/* A cable from tile a's port to the port across from it on tile b, which
 * lies there on the table. */
static int beside(int a, uint8_t port, int b, bool crossed)
{
    place_u[b] = place_u[a] + port_du[port];
    place_v[b] = place_v[a] + port_dv[port];
    return sim_cable(&s, a, port, b, port ^ 2u, crossed);
}

static bool in_its_rom(int i)
{
    const sim_node_t *n = &s.tile[i].n;

    return n->powered && n->halted && !n->dead;
}

static unsigned cable_sent(int c)
{
    return s.cable[c].sent[0] + s.cable[c].sent[1];
}

/* Bytes that have reached a ROM and were not its caller's: the first of
 * them misleads a ROM that has no speed yet, and the rest are misread. */
static unsigned strays(void)
{
    unsigned n = 0;

    for (int i = 0; i < s.ntiles; i++)
        n += s.tile[i].n.rom.stray;
    return n;
}

static unsigned long held_sent;         /* frames_sent() when blank_begin() was through */

/* The tiles in `blank`, a bit each, have nothing in their chips. The
 * keyboard gets its power for the first time; then it is held and its power
 * is cycled, and every blank tile sits in its ROM. */
static void blank_begin(uint32_t blank)
{
    for (int i = 0; i < s.ntiles; i++) {
        if (blank >> i & 1u)
            sim_blank(&s, i);
    }
    sim_run(&s, SIM_FEED_MS + 100);
    for (int i = 0; i < s.ntiles; i++) {
        bool is = blank >> i & 1u;

        CHECK_EQ(s.tile[i].n.dead, is);         /* it started the nothing it has */
        CHECK_EQ(alive(i), !is);
        CHECK_EQ(s.tile[i].n.boot0_roms, 0);
    }
    SAY_OK("hold on");
    SAY_OK("power cycle");
    held_sent = frames_sent();
    sim_run(&s, 500);
    for (int i = 0; i < s.ntiles; i++) {
        bool is = blank >> i & 1u;

        CHECK_EQ(in_its_rom(i), is);
        CHECK_EQ(alive(i), !is);
        CHECK_EQ(s.tile[i].n.boot0_roms, is ? 1 : 0);
        CHECK_EQ(sim_boot0(&s, i), is);
        CHECK_EQ(s.tile[i].n.rom.baud, 0);      /* held, nobody says a word until told to: */
    }
    CHECK_EQ(strays(), 0);                      /* nothing has reached a ROM */
    CHECK_EQ(frames_sent(), held_sent);
    CHECK_EQ(hub_tiles(), 0);
}

/* `call hub`, and the tile on the hub's cable is there. */
static bool call_hub(void)
{
    SAY_OK("call hub");
    for (int ms = 0; ms < 1500 && hub_tiles() == 0; ms++)
        sim_run(&s, 1);
    sim_run(&s, 100);
    return hub_tiles() == 1;
}

/* The tile is told to give what is behind its port a program, and waited
 * for. How that ended; the console's text has what the tile says of it.
 * CLONE_NEVER: it would not, the port being in use. */
static uint8_t clone_through(int from, uint8_t port)
{
    say("clone %s %c", id_of(from), port_char[port]);
    if (has_error()) {
        CHECK(has_linef("tile %d: busy", hix(from)));
        return CLONE_NEVER;
    }
    for (int ms = 0; ms < 30000 && clone_running(&T(from)->clone); ms++)
        sim_run(&s, 1);
    SAY_OK("clone %s", id_of(from));
    return T(from)->clone.state;
}

/* The tile is told to call on its port. Is the hub's table longer for it? */
static bool call_brings(int from, uint8_t port)
{
    int before = hub_tiles();

    SAY_OK("call %s %c", id_of(from), port_char[port]);
    for (int ms = 0; ms < 1500 && hub_tiles() == before; ms++)
        sim_run(&s, 1);
    if (hub_tiles() == before)
        return false;
    sim_run(&s, 200);           /* and the hub has it on the grid */
    return true;
}

/* Tile b runs what tile a runs, bootloader and all, and came to it through
 * its ROM `roms` times. */
static void check_copy_of(int a, int b, unsigned roms)
{
    uint32_t crc = slot_crc(&s.tile[a].n, FW_SLOT_A);

    CHECK(crc != 0);
    CHECK_EQ(slot_crc(&s.tile[b].n, FW_SLOT_A), crc);
    CHECK(!memcmp(s.tile[b].n.chip.mem, s.tile[a].n.chip.mem, FW_BOOT_LEN));
    CHECK(alive(b));
    CHECK_EQ(s.tile[b].n.slot, FW_SLOT_A);
    CHECK_EQ(s.tile[b].n.boot0_roms, roms);
    CHECK_EQ(s.tile[b].n.rom_goes, 1);
    CHECK(!sim_boot0(&s, b));           /* its program holds the pin low now */
}

/* One blank tile on each port of one that has a program, over a cable of
 * either kind. */
static void blank_tile_behind_each_port(void)
{
    for (int k = 0; k < 8; k++) {
        uint8_t port = (uint8_t)(k / 2);
        bool crossed = k & 1;

        start(300u + (unsigned)k);
        s.hub_feeds = true;
        sim_add_tile(&s);
        sim_add_tile(&s);
        place_u[0] = place_v[0] = 1;
        int cab = beside(0, port, 1, crossed);
        hubcab = sim_cable(&s, SIM_HUB, 0, 0, (uint8_t)((port + 1u) % TILE_PORTS), !crossed);
        blank_begin(1u << 1);

        /* Nor does anything reach the ROM when the hub calls its tile. */
        unsigned quiet = cable_sent(cab);
        CHECK(call_hub());
        CHECK(HT(0) != NULL);
        sim_run(&s, 1000);
        CHECK_EQ(cable_sent(cab), quiet);
        CHECK_EQ(s.tile[1].n.rom.baud, 0);
        CHECK_EQ(strays(), 0);

        /* a port with nothing behind it */
        CHECK_EQ(clone_through(0, (uint8_t)((port + 2u) % TILE_PORTS)), CLONE_NOBODY);
        CHECK(line_has("tile 0: clone nobody port ", " step sync error silence 0 "));

        CHECK_EQ(clone_through(0, port), CLONE_DONE);
        CHECK(line_has("tile 0: clone done port ", " step go error none "));
        CHECK_EQ(T(0)->clone.done, T(0)->clone.total);
        CHECK_EQ(s.tile[1].n.rom.baud, CLONE_BAUD);
        sim_run(&s, SIM_BOOT0_MS + 2 * SIM_BOOT_MS + 10);
        check_copy_of(0, 1, 1);

        /* It waits to be called like any other. */
        unsigned sent = s.cable[cab].sent[1];
        sim_run(&s, 500);
        CHECK_EQ(s.cable[cab].sent[1], sent);
        CHECK_EQ(hub_tiles(), 1);
        CHECK(call_brings(0, port));
        CHECK(HT(1) != NULL);

        SAY_OK("hold off");
        sim_run(&s, 3000);
        check_settled();
        CHECK_EQ(hub_tiles(), 2);
        press(1, 5, 20);
        sim_run(&s, 200);
        CHECK_EQ(hub_holding(), 1);
        lift(1, 5, 20);
        sim_run(&s, 200);

        /* From now on it starts its program whenever it gets power. */
        SAY_OK("power cycle");
        sim_run(&s, 4000);
        check_settled();
        CHECK_EQ(hub_tiles(), 2);
        CHECK_EQ(s.tile[1].n.boot0_roms, 1);
        CHECK_EQ(s.tile[0].n.boot0_roms, 0);
        CHECK_EQ(strays(), 0);
    }
}

/* Is there a tile the hub knows beside tile i's port, on the hub's grid? */
static bool known_beside(int i, uint8_t port)
{
    const hub_tile_t *me = HT(i);

    for (int k = 0; k < HUB_MAX_TILES; k++) {
        const hub_tile_t *t = &H()->tile[k];

        if (t->used && t->placed && t->u == me->u + port_du[port] && t->v == me->v + port_dv[port])
            return true;
    }
    return false;
}

/* One round of the walk tools/flash_tile.py --blank does, the keyboard
 * being held and its power just cycled: the hub calls its tile, and from
 * there every port that has no tile the hub knows beside it is tried, with
 * a clone and then a call; the ports in the order given, four letters.
 * Nothing here looks at what only the simulator knows. Returns the tiles
 * that were given a program. */
static int blank_round(const char *ports)
{
    uint8_t order[TILE_PORTS];
    uint8_t tried[SIM_MAX_TILES] = { 0 };
    int made = 0;

    for (int k = 0; k < TILE_PORTS; k++)
        order[k] = (uint8_t)(strchr(port_char, ports[k]) - port_char);
    CHECK(call_hub());
    for (bool again = true; again;) {
        again = false;
        for (int k = 0; k < TILE_PORTS; k++) {
            uint8_t port = order[k];

            for (int i = 0; i < s.ntiles; i++) {
                if (!alive(i) || !HT(i) || !HT(i)->placed || (tried[i] >> port & 1u) ||
                    known_beside(i, port))
                    continue;
                tried[i] |= (uint8_t)(1u << port);

                uint8_t how = clone_through(i, port);
                if (how != CLONE_DONE && how != CLONE_NOBODY)
                    continue;           /* the port is in use, or what is there is half written */
                made += how == CLONE_DONE;
                if (call_brings(i, port))
                    again = true;
            }
        }
    }
    return made;
}

/* The keyboard is let go, and is whole: every tile runs the program of
 * tile `first`, the only one that had one. */
static void check_all_copies(int first)
{
    SAY_OK("hold off");
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(hub_tiles(), s.ntiles);
    for (int i = 0; i < s.ntiles; i++) {
        if (i != first)
            check_copy_of(first, i, s.tile[i].n.boot0_roms);
        CHECK(alive(i));
    }
}

/* Six tiles, one of them with a program: the one the hub's cable is on.
 * With cables that all join pin 1 to pin 1, one round does it. */
static void blank_keyboard_grows_from_one_tile(void)
{
    start(311);
    s.hub_feeds = true;
    grid(3, 2, 0);
    blank_begin(0x3Fu & ~(1u << 2));
    CHECK_EQ(blank_round("enws"), 5);
    for (int i = 0; i < s.ntiles; i++)
        CHECK_EQ(s.tile[i].n.boot0_roms, i == 2 ? 0 : 1);
    CHECK_EQ(strays(), 0);
    check_all_copies(2);

    /* and they all play */
    for (int i = 0; i < s.ntiles; i++)
        press(i, 3 + i, 20);
    sim_run(&s, 300);
    CHECK_EQ(hub_holding(), 6);
    for (int i = 0; i < s.ntiles; i++)
        lift(i, 3 + i, 20);
    sim_run(&s, 300);
    CHECK_EQ(hub_holding(), 0);
}

/* The same with cables of both kinds, as they come to hand, and the ports
 * in any order: no ROM hears a byte that is not its caller's, so there is
 * nothing to go round, and one round does it. */
static void blank_keyboard_with_cables_of_both_kinds(void)
{
    static const uint32_t crossed[] = { 0xFFu, 0x5Au, 0x93u, 0x2Cu };
    static const char *const order[] = { "enws", "wsne", "swen", "nesw" };

    for (unsigned k = 0; k < sizeof crossed / sizeof crossed[0]; k++) {
        start(320u + k);
        s.hub_feeds = true;
        grid(3, 2, crossed[k]);
        blank_begin(0x3Fu & ~(1u << 2));
        CHECK_EQ(blank_round(order[k]), 5);
        CHECK_EQ(strays(), 0);
        for (int i = 0; i < s.ntiles; i++)
            CHECK_EQ(s.tile[i].n.boot0_roms, i == 2 ? 0 : 1);
        printf("  blank: five of six tiles, cables %02x, ports %s: %u s\n", (unsigned)crossed[k],
               order[k], (unsigned)(s.t / SIM_STEPS_PER_MS / 1000u));
        check_all_copies(2);
    }
}

/* And with the hub's cable in any port that is on the outside, of any
 * tile. */
static void blank_keyboard_from_any_side(void)
{
    static const struct {
        uint8_t tile, port;
    } at[] = {
        { 0, PORT_W }, { 0, PORT_S }, { 1, PORT_S }, { 2, PORT_S }, { 2, PORT_E },
        { 3, PORT_W }, { 3, PORT_N }, { 4, PORT_N }, { 5, PORT_N }, { 5, PORT_E },
    };
    static const uint32_t crossed[] = { 0x00u, 0xFFu, 0x35u, 0xCAu, 0x69u };
    static const char *const order[] = { "wsne", "nesw", "enws" };

    for (unsigned k = 0; k < sizeof at / sizeof at[0]; k++) {
        int first = at[k].tile;

        start(380u + k);
        s.hub_feeds = true;
        grid_at(3, 2, crossed[k % 5u], first, at[k].port);
        blank_begin(0x3Fu & ~(1u << first));
        CHECK_EQ(blank_round(order[k % 3u]), 5);
        CHECK_EQ(strays(), 0);
        for (int i = 0; i < s.ntiles; i++)
            CHECK_EQ(s.tile[i].n.boot0_roms, i == first ? 0 : 1);
        check_all_copies(first);
    }
}

/* A ROM has one UART for its north and its east port, and the board lets
 * its answer out of the one it was asked on and no other. On the smallest
 * keyboard that has it: tile 1 gets its program from tile 0 through one of
 * the two ports, and tile 2, as blank, is behind the other, over a cable of
 * either kind. */
static void rom_answers_where_it_was_asked(void)
{
    for (int k = 0; k < 4; k++) {
        bool crossed = k & 1;
        uint8_t asked = k & 2 ? PORT_N : PORT_E, other = k & 2 ? PORT_E : PORT_N;

        start(331u + (unsigned)k);
        s.hub_feeds = true;
        for (int i = 0; i < 3; i++)
            sim_add_tile(&s);
        place_u[0] = place_v[0] = 1;
        beside(0, asked ^ 2u, 1, k == 3);
        int side = beside(1, other, 2, crossed);
        hubcab = sim_cable(&s, SIM_HUB, 0, 0, asked, false);
        blank_begin(0x6);

        CHECK(call_hub());
        unsigned before = cable_sent(side);
        CHECK_EQ(clone_through(0, asked ^ 2u), CLONE_DONE);
        CHECK_EQ(s.tile[1].n.rom_port, asked);
        CHECK_EQ(s.tile[1].n.steer, asked);
        CHECK_EQ(cable_sent(side), before);     /* not a byte on its other port */
        CHECK(in_its_rom(2));
        CHECK_EQ(s.tile[2].n.rom.baud, 0);
        CHECK(call_brings(0, asked ^ 2u));

        CHECK_EQ(clone_through(1, other), CLONE_DONE);
        CHECK(call_brings(1, other));
        CHECK_EQ(strays(), 0);
        check_all_copies(0);
        CHECK_EQ(s.tile[1].n.boot0_roms, 1);
        CHECK_EQ(s.tile[2].n.boot0_roms, 1);
    }
}

/* What the board cannot help: the ROM's one UART hears its north and its
 * east port as one line. Tile 3 is blank and has a tile with a program on
 * each of the two; one gives it a program, and the other is told to call
 * meanwhile. Its HELLOs are noise in the middle of the ROM's commands, and
 * the answers go out to it and not to the one that waits for them. The
 * script has one tile at a time do anything on a port, so this is a test of
 * what happens then and of the way out, which is the power off and on. */
static void two_callers_at_once(void)
{
    for (int crossed = 0; crossed < 2; crossed++) {
        start(391u + (unsigned)crossed);
        s.hub_feeds = true;
        for (int i = 0; i < 4; i++)
            sim_add_tile(&s);
        place_u[0] = 1;
        place_v[0] = 0;
        beside(0, PORT_N, 1, false);
        beside(1, PORT_W, 2, true);
        beside(2, PORT_S, 3, crossed);          /* tile 3's north port */
        sim_cable(&s, 0, PORT_W, 3, PORT_E, false);
        hubcab = sim_cable(&s, SIM_HUB, 0, 0, PORT_S, false);
        blank_begin(1u << 3);
        CHECK(call_hub());
        CHECK(call_brings(0, PORT_N));
        CHECK(call_brings(1, PORT_W));
        CHECK_EQ(strays(), 0);

        SAY_OK("clone %s w", id_of(0));
        for (int ms = 0; ms < 3000 && s.tile[3].n.rom.writes < 10; ms++)
            sim_run(&s, 1);
        CHECK_EQ(s.tile[3].n.rom.writes, 10);
        CHECK_EQ(s.tile[3].n.steer, PORT_E);
        CHECK_EQ(strays(), 0);
        SAY_OK("call %s s", id_of(2));
        for (int ms = 0; ms < 30000 && clone_running(&T(0)->clone); ms++)
            sim_run(&s, 1);
        CHECK_EQ(T(0)->clone.state, CLONE_FAILED);
        CHECK(s.tile[3].n.rom.stray > 0);
        CHECK(in_its_rom(3));
        CHECK_EQ(hub_tiles(), 3);

        SAY_OK("power cycle");
        sim_run(&s, 500);
        CHECK(in_its_rom(3));
        CHECK_EQ(s.tile[3].n.boot0_roms, 2);
        CHECK(!s.tile[3].n.rom.misled);
        CHECK(call_hub());
        CHECK(call_brings(0, PORT_N));
        CHECK(call_brings(1, PORT_W));
        CHECK_EQ(clone_through(0, PORT_W), CLONE_DONE);
        CHECK(call_brings(0, PORT_W));
        SAY_OK("hold off");
        sim_run(&s, 4000);
        check_settled();
        CHECK_EQ(hub_tiles(), 4);
        check_copy_of(0, 3, 2);
    }
}

/* Two tiles, the east one blank, the hub on the south port of the other. */
static void two_tiles_one_blank(uint32_t seed)
{
    start(seed);
    s.hub_feeds = true;
    sim_add_tile(&s);
    sim_add_tile(&s);
    place_u[0] = place_v[0] = 0;
    beside(0, PORT_E, 1, false);
    hubcab = sim_cable(&s, SIM_HUB, 0, 0, PORT_S, true);
}

/* What `hold on` is for. A keyboard that is not held looks for its tiles
 * the moment it has power, and a tile's first HELLO into a ROM is what that
 * ROM measures its speed by: wrongly, and it understands nothing after. */
static void blank_tile_not_held(void)
{
    two_tiles_one_blank(341);
    sim_blank(&s, 1);
    sim_run(&s, SIM_FEED_MS + 3000);
    SAY_OK("power cycle");
    sim_run(&s, 2000);
    check_settled();
    CHECK(in_its_rom(1));
    CHECK(s.tile[1].n.rom.misled);
    CHECK(s.tile[1].n.rom.stray > 0);
    CHECK_EQ(s.tile[1].n.rom.erases + s.tile[1].n.rom.writes, 0);
    CHECK_EQ(hub_tiles(), 1);

    /* held now, but the ROM stays as it is until its chip starts again */
    SAY_OK("hold on");
    sim_run(&s, 500);
    CHECK_EQ(clone_through(0, PORT_E), CLONE_NOBODY);

    SAY_OK("power cycle");
    sim_run(&s, 500);
    CHECK(!s.tile[1].n.rom.misled);
    CHECK(call_hub());
    CHECK_EQ(clone_through(0, PORT_E), CLONE_DONE);
    CHECK(call_brings(0, PORT_E));
    check_all_copies(0);
    CHECK_EQ(s.tile[1].n.boot0_roms, 2);
}

/* Tile `from` begins on what is behind its east port, tile `to`, and has
 * some of the program written. */
static void clone_half(int from, int to)
{
    SAY_OK("clone %s e", id_of(from));
    for (int ms = 0; ms < 3000 && s.tile[to].n.rom.writes < 10; ms++)
        sim_run(&s, 1);
    CHECK(clone_running(&T(from)->clone));
    CHECK_EQ(s.tile[to].n.rom.writes, 10);
}

/* A clone that does not get to its end leaves a chip that can start
 * nothing: no program to run half of, and the ROM again at the next power
 * cycle. */
static void clone_cut_short(void)
{
    /* The ROM falls silent in the middle. */
    two_tiles_one_blank(351);
    blank_begin(0x2);
    CHECK(call_hub());
    s.tile[1].n.rom.dies_after = 20;
    CHECK_EQ(clone_through(0, PORT_E), CLONE_FAILED);
    CHECK(line_has("tile 0: clone failed port E", " step write error silence "));
    CHECK(T(0)->clone.done < T(0)->clone.total);
    CHECK(in_its_rom(1));
    s.tile[1].n.rom.dies_after = 0;
    SAY_OK("power cycle");
    sim_run(&s, 500);
    CHECK(in_its_rom(1));
    CHECK_EQ(s.tile[1].n.boot0_roms, 2);
    CHECK(call_hub());
    CHECK_EQ(clone_through(0, PORT_E), CLONE_DONE);
    CHECK(call_brings(0, PORT_E));
    check_all_copies(0);

    /* The blank tile's cable comes off in the middle, and stays off until
     * the capacitor on its BOOT0 is empty: it starts what it has, which is
     * most of a program and no bootloader. */
    two_tiles_one_blank(352);
    blank_begin(0x2);
    CHECK(call_hub());
    clone_half(0, 1);
    sim_power(&s, 1, false);
    sim_run(&s, SIM_BOOT0_KEEP_MS + 100);
    CHECK_EQ(T(0)->clone.state, CLONE_FAILED);
    CHECK_EQ(T(0)->clone.error, CLONE_ERR_SILENCE);
    sim_power(&s, 1, true);
    sim_run(&s, 1000);
    CHECK(s.tile[1].n.dead);
    CHECK_EQ(s.tile[1].n.no_boot, 2);           /* as on its very first day */
    CHECK_EQ(s.tile[1].n.boot0_roms, 1);
    CHECK_EQ(clone_through(0, PORT_E), CLONE_NOBODY);
    SAY_OK("power cycle");
    sim_run(&s, 500);
    CHECK(in_its_rom(1));
    CHECK(call_hub());
    CHECK_EQ(clone_through(0, PORT_E), CLONE_DONE);
    CHECK(call_brings(0, PORT_E));
    check_all_copies(0);

    /* The hub starts again in the middle: a short power cut for every tile,
     * and a hub that holds nothing back. The tile with the program calls
     * on every port, and the ROM, which was listening again, hears that. */
    two_tiles_one_blank(353);
    blank_begin(0x2);
    CHECK(call_hub());
    clone_half(0, 1);
    hub_reset();
    sim_run(&s, 4000);
    check_settled();
    CHECK_EQ(hub_tiles(), 1);
    CHECK(in_its_rom(1));
    CHECK_EQ(s.tile[1].n.boot0_roms, 2);
    CHECK(s.tile[1].n.rom.misled);
    CHECK_EQ(T(0)->clone.state, CLONE_NEVER);
    SAY_OK("hold on");
    SAY_OK("power cycle");
    sim_run(&s, 500);
    CHECK(call_hub());
    CHECK_EQ(clone_through(0, PORT_E), CLONE_DONE);
    CHECK(call_brings(0, PORT_E));
    check_all_copies(0);
    CHECK_EQ(s.tile[1].n.boot0_roms, 3);
}

/* `bridge` on the console, and what hub/main.c does next: the hub's UART is
 * the computer's serial port. */
static void bridge_begin(const char *pins)
{
    unsigned before = s.hub.bridges;

    SAY_OK("bridge 115200 e %s", pins);
    CHECK_EQ(s.hub.bridges, before + 1);
    sim_run(&s, 100);
    sim_bridge(&s, true);
}

static void bridge_end(void)
{
    sim_bridge(&s, false);
    hub_bridge_end(H(), sim_now(&s, SIM_HUB));
    sim_run(&s, 50);
}

/* Bytes into the bridge. Is what has come back 20 ms later `want`? */
static bool bridge_ask(const uint8_t *out, size_t len, const uint8_t *want, size_t n)
{
    uint8_t in[64];

    CHECK_EQ(sim_bridge_write(&s, out, len), len);
    sim_run(&s, 20);
    CHECK(sim_bridge_idle(&s));
    return sim_bridge_read(&s, in, sizeof in) == n && (n == 0 || !memcmp(in, want, n));
}

/* The bridge into the ROM of a blank tile on the hub's cable, which is how
 * the first tile of a keyboard gets its program (tools/flash_tile.py): on
 * any of its ports, over a cable of either kind. */
static void bridge_reaches_a_blank_tile(void)
{
    static const uint8_t sync[] = { 0x7F }, ack[] = { 0x79 }, acks[] = { 0x79, 0x79 };
    static const uint8_t get_id[] = { 0x02, 0xFD };
    static const uint8_t id[] = { 0x79, 0x04, 0x32, 0x40, 0x70, 0x05, 0x13, 0x79 };
    static const uint8_t reset[] = { 0xD4, 0x2B };
    static const uint8_t go[] = { 0x21, 0xDE }, start_of_flash[] = { 0x08, 0x00, 0x00, 0x00, 0x08 };

    for (int k = 0; k < 8; k++) {
        uint8_t port = (uint8_t)(k / 2);
        bool crossed = k & 1;
        const sim_node_t *n = &s.tile[0].n;

        start(361u + (unsigned)k);
        s.hub_feeds = true;
        sim_add_tile(&s);
        place_u[0] = place_v[0] = 0;
        hubcab = sim_cable(&s, SIM_HUB, 0, 0, port, crossed);
        blank_begin(0x1);

        /* The ROM has its pins straight. A hub that has them the wrong way
         * round for the cable sends into the wire the ROM sends on: nothing
         * is heard, and nothing is spoiled. */
        bridge_begin(crossed ? "swapped" : "straight");
        CHECK(bridge_ask(sync, sizeof sync, NULL, 0));
        CHECK_EQ(n->rom.baud, 0);
        CHECK_EQ(n->rom.stray, 0);
        bridge_end();

        bridge_begin(crossed ? "straight" : "swapped");
        CHECK(bridge_ask(sync, sizeof sync, ack, sizeof ack));
        CHECK_EQ(n->rom.baud, 115200);
        CHECK_EQ(n->rom_port, port);
        if (port == PORT_N || port == PORT_E)
            CHECK_EQ(n->steer, port);
        CHECK(bridge_ask(get_id, sizeof get_id, id, sizeof id));

        /* The ROM's own reset starts the ROM again: nothing has emptied
         * the capacitor on BOOT0. */
        CHECK(bridge_ask(reset, sizeof reset, acks, sizeof acks));
        sim_run(&s, 200);
        CHECK(in_its_rom(0));
        CHECK_EQ(n->boot0_roms, 2);
        CHECK_EQ(n->rom.baud, 0);
        CHECK(bridge_ask(sync, sizeof sync, ack, sizeof ack));

        /* Its jump to the start of the flash is the way out; into nothing,
         * here. */
        CHECK(bridge_ask(go, sizeof go, ack, sizeof ack));
        CHECK(bridge_ask(start_of_flash, sizeof start_of_flash, ack, sizeof ack));
        CHECK_EQ(n->rom_goes, 1);
        CHECK(n->dead);
        CHECK(bridge_ask(sync, sizeof sync, NULL, 0));
        bridge_end();
        CHECK(!H()->bridging);
        CHECK(H()->node.hold);
        CHECK_EQ(n->rom.stray, 0);
    }
}

int main(void)
{
    RUN(one_tile_crossed_cable);
    RUN(one_tile_straight_cable);
    RUN(row_with_mixed_cables);
    RUN(square_of_nine);
    RUN(cables_pulled_while_playing);
    RUN(hub_cable_pulled);
    RUN(column_pulled_off);
    RUN(tile_pulled_and_put_back);
    RUN(hub_restarts);
    RUN(speeds);
    RUN(lost_notes_are_healed);
    RUN(commands);
    RUN(full_queues_drop_the_stream);
    RUN(noisy_cables);
    RUN(flash);
    RUN(bootloader_and_bridge);
    RUN(sensors_with_spread_and_noise);
    RUN(depths_reach_the_computer);
    RUN(wrong_cable);
    RUN(clocks_wrap);
    RUN(firmware_update);
    RUN(firmware_goes_back);
    RUN(firmware_power_cut);
    RUN(firmware_refused);
    RUN(power_through_the_hub);
    RUN(every_cable_at_4_mbaud);
    RUN(fast_cables_carry_the_streams);
    RUN(old_tile_between_new_ones);
    RUN(old_keyboard_takes_the_new_programs);
    RUN(cable_too_bad_for_4_mbaud);
    RUN(rate_change_loses_a_hello);
    RUN(rate_asked_of_a_busy_tile);
    RUN(rates_around_a_bridge);
    RUN(blank_tile_behind_each_port);
    RUN(blank_keyboard_grows_from_one_tile);
    RUN(blank_keyboard_with_cables_of_both_kinds);
    RUN(blank_keyboard_from_any_side);
    RUN(rom_answers_where_it_was_asked);
    RUN(two_callers_at_once);
    RUN(blank_tile_not_held);
    RUN(clone_cut_short);
    RUN(bridge_reaches_a_blank_tile);
    return T_DONE();
}
