/* power.c and ch224.c: the policy on a bench with a charger, a computer,
 * two eFuses and something to short the output with. */
#include "ch224.h"
#include "power.h"
#include "t.h"

typedef struct {
    power_t p;
    power_out_t out;
    uint32_t now;
    unsigned stride;            /* milliseconds from one step to the next, if not 1 */

    /* the charger */
    bool charger;               /* plugged in */
    bool gives[21];             /* the voltages it can give, besides 5 V */
    int charger_mv;
    uint8_t told;               /* what it was last asked for */
    uint32_t told_at;
    int says_ma;                /* what it says it can give (0: nothing), ... */
    unsigned says_after;        /* ... so long after it was told a voltage */
    int folds_ma;               /* asked for more than this it gives up (0: never), ... */
    unsigned folds_ms;          /* ... and is back after this long */
    uint32_t folded_until;
    unsigned folds;             /* times it gave up */
    bool no_pg;                 /* the PD chip's PG stays away, whatever the voltage */

    /* the PD chip, as its driver hears it */
    unsigned poll_ms;           /* it is asked for the number so often (0: every millisecond) */
    bool deaf;                  /* it answers no more: what it last said is all there is */
    int heard_ma;
    uint32_t heard_at;

    /* the computer */
    bool host, configured, suspended;
    int cc1, cc2;

    /* the output */
    int load_mw;                /* what the tiles draw: so many mW at any voltage */
    int ma[3];                  /* what each path carried in the last millisecond */
    bool shorted;
    int held_mv;                /* the tiles' capacitors hold the output up at this */
    uint32_t on_since[3];       /* when each path's eFuse was switched on */

    /* what happened */
    unsigned on_ms[3];          /* milliseconds each eFuse was on */
    unsigned dark_ms;           /* milliseconds with no eFuse on */
    uint8_t asks[8];            /* the voltages asked for, in order */
    unsigned nasks;
    int vin;
} bench_t;

static void bench_init(bench_t *b, uint8_t volts)
{
    memset(b, 0, sizeof *b);
    b->now = 5000;
    power_init(&b->p, volts, 0, b->now);
}

/* One millisecond, or `stride` of them with one look at the end. */
static void step(bench_t *b)
{
    power_in_t in;

    memset(&in, 0, sizeof in);
    b->now += b->stride ? b->stride : 1;

    /* a charger that is asked for too much gives up, and comes back */
    if (b->charger && b->folds_ma && b->ma[PWR_PD] > b->folds_ma) {
        b->folded_until = b->now + b->folds_ms;
        b->folds++;
        b->ma[PWR_PD] = 0;
    }
    bool charger = b->charger && !(b->folds_ma && !reached(b->now, b->folded_until));

    /* the charger does what it was asked 300 ms later, if it can */
    if (!charger) {
        b->charger_mv = 0;
        b->told = 0;
    } else {
        if (b->charger_mv == 0)
            b->charger_mv = 5000;
        if (b->told != b->out.pd_volts) {
            b->told = b->out.pd_volts;
            b->told_at = b->now;
            if (b->nasks < 8)
                b->asks[b->nasks++] = b->told;
        }
        if (since(b->now, b->told_at) == 300)
            b->charger_mv = b->told <= 20 && b->gives[b->told] ? b->told * 1000 : 5000;
    }
    in.vpd_mv = (uint16_t)b->charger_mv;
    in.vhost_mv = b->host ? 5000 : 0;
    in.pd_good = b->charger_mv > 5000 && !b->no_pg;
    if (!charger) {
        b->heard_ma = 0;
    } else if (!b->deaf && (b->poll_ms == 0 || b->now % b->poll_ms == 0)) {
        b->heard_ma = b->told && since(b->now, b->told_at) >= b->says_after ? b->says_ma : 0;
        b->heard_at = b->now;
    }
    if (b->heard_ma && since(b->now, b->heard_at) < CH224_FRESH_MS) {
        in.pd_offer_ma = (uint16_t)b->heard_ma;
        in.pd_offer_age_ms = (uint16_t)since(b->now, b->heard_at);
    }
    in.usb_configured = b->host && b->configured;
    in.usb_suspended = b->suspended;
    in.cc1_mv = (uint16_t)b->cc1;
    in.cc2_mv = (uint16_t)b->cc2;

    /* the two eFuses: the higher input wins; a short pulls the output down
     * and, 18 ms later, raises the flag; an output held above an input
     * raises that path's flag too (reverse blocking) */
    int vin = 0, feeds = PWR_NONE;
    if (b->out.en_pd && in.vpd_mv > vin) {
        vin = in.vpd_mv;
        feeds = PWR_PD;
    }
    if (b->out.en_host && in.vhost_mv > vin) {
        vin = in.vhost_mv;
        feeds = PWR_HOST;
    }
    /* ... and each lets through no more than its resistor says: tiles that
     * want more are a short to it */
    int limit = feeds == PWR_PD ? PWR_LIMIT_PD_MA : b->out.ilim_hi ? PWR_LIMIT_HI_MA : PWR_LIMIT_HOST_MA;
    int ma = vin ? b->load_mw * 1000 / vin : 0;
    b->ma[PWR_PD] = b->ma[PWR_HOST] = 0;
    if (b->shorted || ma > limit) {
        vin = vin ? 300 : 0;
        ma = vin ? limit : 0;
        in.flt_pd = b->out.en_pd && since(b->now, b->on_since[PWR_PD]) >= 18;
        in.flt_host = b->out.en_host && since(b->now, b->on_since[PWR_HOST]) >= 18;
    } else {
        if (vin < b->held_mv)
            vin = b->held_mv;
        in.flt_pd = b->out.en_pd && vin > in.vpd_mv;
        in.flt_host = b->out.en_host && vin > in.vhost_mv;
    }
    b->ma[feeds] = ma;
    in.ipd_ma = (uint16_t)b->ma[PWR_PD];
    in.ihost_ma = (uint16_t)b->ma[PWR_HOST];
    in.vin_mv = (uint16_t)vin;
    b->vin = vin;

    bool was_pd = b->out.en_pd, was_host = b->out.en_host;
    power_step(&b->p, &in, b->now, &b->out);
    if (b->out.en_pd && !was_pd)
        b->on_since[PWR_PD] = b->now;
    if (b->out.en_host && !was_host)
        b->on_since[PWR_HOST] = b->now;
    b->on_ms[PWR_PD] += b->out.en_pd;
    b->on_ms[PWR_HOST] += b->out.en_host;
    b->dark_ms += !b->out.en_pd && !b->out.en_host;
}

static void run(bench_t *b, unsigned ms)
{
    while (ms--)
        step(b);
}

/* Run until the charger's path comes on; how long that took. */
static unsigned until_pd(bench_t *b, unsigned limit)
{
    unsigned n = 0;

    while (!b->out.en_pd && n < limit) {
        step(b);
        n++;
    }
    return n;
}

/* Run until no eFuse is on; how long that took. */
static unsigned until_off(bench_t *b, unsigned limit)
{
    unsigned n = 0;

    while ((b->out.en_pd || b->out.en_host) && n < limit) {
        step(b);
        n++;
    }
    return n;
}

static bool is(const bench_t *b, const char *state)
{
    return strcmp(power_state_name(&b->p), state) == 0;
}

#define TILE_MW 1200            /* about what a tile draws */

static void nothing_plugged(void)
{
    bench_t b;

    bench_init(&b, 15);
    run(&b, 3000);
    CHECK(!b.out.en_pd && !b.out.en_host && !b.out.ilim_hi);
    CHECK_EQ(b.out.pd_volts, 15);
    CHECK(strcmp(power_state_name(&b.p), "off") == 0);

    /* what a port has that says nothing, from the first moment: the
     * computer's is a USB port; the other may be anything */
    bench_init(&b, 15);
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 450);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK(!power_pd_usable(&b.p));
    CHECK_EQ(power_budget_ma(&b.p, PWR_NONE), 0);
    for (int i = 0; i < 300; i++) {
        run(&b, 1);
        CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 450);
    }
}

static void charger_15v(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.gives[15] = b.gives[12] = b.gives[9] = true;
    b.says_ma = 3000;
    b.charger = true;
    run(&b, 100);
    CHECK(!b.out.en_pd);                        /* still 5 V: wait for it */
    CHECK(strcmp(power_state_name(&b.p), "pd wait") == 0);
    /* ... to stay there, and for the number it says once it is there */
    unsigned t = 100 + until_pd(&b, 5000);
    CHECK(t >= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 3000);
    run(&b, 200);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.vin, 15000);
    CHECK_EQ(b.nasks, 1);
    CHECK_EQ(b.asks[0], 15);
    CHECK(strcmp(power_state_name(&b.p), "pd") == 0);

    /* the computer being there too changes nothing: the charger is preferred */
    b.host = b.configured = true;
    run(&b, 500);
    CHECK(b.out.en_pd && !b.out.en_host);

    /* charger pulled: the computer takes over; pushed back in: the charger again */
    b.charger = false;
    run(&b, 5);
    CHECK(!b.out.en_pd && b.out.en_host);
    CHECK(strcmp(power_state_name(&b.p), "host") == 0);
    CHECK_EQ(b.p.tries, 0);                     /* pulling a plug is not a fault */
    run(&b, 1000);
    b.charger = true;
    b.dark_ms = 0;
    until_pd(&b, 5000);
    CHECK(b.out.en_pd && b.out.en_host);        /* both, for a moment */
    run(&b, PWR_OVERLAP_MS + 2);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.dark_ms, 0);                     /* the tiles never lost power */
    CHECK_EQ(b.p.tries, 0);

    /* One that raises its voltage and does not say what it has may be
     * anything all the same: it is not used, ... */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.charger = true;
    run(&b, 20000);
    CHECK_EQ(b.charger_mv, 15000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK(PWR_PD_WORD_MS < PWR_PD_STEP_MS);     /* or it would be asked for less first */
    CHECK_EQ(b.nasks, 1);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK(!power_pd_usable(&b.p));
    CHECK(is(&b, "off"));
    CHECK_EQ(b.p.fault, PWR_OK);
    /* ... unless the settings say what it has: it gets the time to say it
     * itself first */
    bench_init(&b, 15);
    power_set_plain(&b.p, 3000);
    b.gives[15] = true;
    b.charger = true;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 5);
    CHECK_EQ(b.nasks, 1);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);      /* 15 W, at 15 V */
    /* ... the word that comes in that time ends the wait */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 2000;
    b.says_after = 600;
    b.charger = true;
    t = until_pd(&b, 5000);
    CHECK(t >= 600 && t <= 600 + 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
}

/* A charger with no 15 V: the hub asks down the list. */
static void charger_lower(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.gives[9] = true;
    b.says_ma = 3000;
    b.charger = true;
    unsigned t = until_pd(&b, 10000);
    CHECK(t >= 2 * PWR_PD_STEP_MS + 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS
          && t <= 2 * PWR_PD_STEP_MS + 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    CHECK_EQ(b.nasks, 3);
    CHECK_EQ(b.asks[0], 15);
    CHECK_EQ(b.asks[1], 12);
    CHECK_EQ(b.asks[2], 9);
    run(&b, 100);
    CHECK_EQ(b.vin, 9000);
    CHECK(strcmp(power_state_name(&b.p), "pd") == 0);

    /* 12 V on offer: taken at the second ask */
    bench_init(&b, 15);
    b.gives[12] = b.gives[9] = true;
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 10000);
    CHECK_EQ(b.nasks, 2);
    run(&b, 100);
    CHECK_EQ(b.vin, 12000);

    /* settings that want 9 V do not ask for more */
    bench_init(&b, 9);
    b.gives[15] = b.gives[12] = b.gives[9] = true;
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 10000);
    CHECK_EQ(b.nasks, 1);
    CHECK_EQ(b.asks[0], 9);
    run(&b, 100);
    CHECK_EQ(b.vin, 9000);
}

/* A plain 5 V supply the settings vouch for: after asking for everything,
 * use it as it is. */
static void charger_stuck_at_5v(void)
{
    bench_t b;

    bench_init(&b, 15);
    power_set_plain(&b.p, 500);
    b.charger = true;
    run(&b, 3 * PWR_PD_STEP_MS - 10);
    CHECK(!b.out.en_pd);
    CHECK_EQ(b.nasks, 3);
    unsigned t = until_pd(&b, 1000);
    CHECK(t <= 12);
    run(&b, 500);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.vin, 5000);
    CHECK_EQ(b.out.pd_volts, 9);                /* the last thing asked for stays asked */
    CHECK_EQ(b.p.tries, 0);

    /* meanwhile the computer may feed the tiles, and hands over cleanly */
    bench_init(&b, 15);
    power_set_plain(&b.p, 500);
    b.host = b.configured = true;
    run(&b, 50);
    CHECK(b.out.en_host);
    b.charger = true;
    b.dark_ms = 0;
    run(&b, 3 * PWR_PD_STEP_MS - 10);
    CHECK(b.out.en_host && !b.out.en_pd);
    run(&b, 100);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.dark_ms, 0);

    /* settings that want 5 V: the charger is used once it has said what it
     * can give, ... */
    bench_init(&b, 5);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.says_after = 400;
    b.charger = true;
    t = until_pd(&b, 3000);
    CHECK(t >= 400 && t <= 400 + 5);
    CHECK_EQ(b.nasks, 1);
    CHECK_EQ(b.asks[0], 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 3000);
    run(&b, 100);
    CHECK_EQ(b.vin, 5000);
    /* ... (a word that comes at once does not spare it the wait at 5 V) ... */
    bench_init(&b, 5);
    b.says_ma = 3000;
    b.charger = true;
    t = until_pd(&b, 3000);
    CHECK(t >= PWR_PD_STABLE_MS && t <= PWR_PD_STABLE_MS + 5);
    /* ... or has had the time to, if the settings say what it has */
    bench_init(&b, 5);
    power_set_plain(&b.p, 700);
    b.charger = true;
    t = until_pd(&b, 3000);
    CHECK(t >= PWR_PD_STEP_MS && t <= PWR_PD_STEP_MS + 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 700);
}

/* A supply on the charger's socket that stays at 5 V and says nothing may be
 * anything: a computer's port, a 100 mA one too. Nobody vouches for it, and
 * the tiles are not put on it. */
static void charger_unknown(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.charger = true;
    b.load_mw = TILE_MW;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK_EQ(b.nasks, 3);                       /* it was asked for everything */
    CHECK(is(&b, "off"));
    CHECK(!power_pd_usable(&b.p));
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* the computer feeds the tiles as if it were not there, */
    b.host = b.configured = true;
    run(&b, 20000);
    CHECK(b.out.en_host && !b.out.en_pd);
    /* ... and tiles the computer cannot carry are not handed to it */
    b.load_mw = 2 * TILE_MW;
    run(&b, 20000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.on_ms[PWR_PD], 0);

    /* The settings say what it has: used from then on, and what the
     * computer could not carry is tried on it. */
    power_set_plain(&b.p, 1000);
    run(&b, 5);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);
    /* ... and no more when they say nothing again. The computer has too
     * little for what the tiles draw, as is known by now: off, and not a
     * moment on the computer to find it out. */
    b.on_ms[PWR_HOST] = 0;
    power_set_plain(&b.p, 0);
    step(&b);
    CHECK(!b.out.en_pd && !b.out.en_host);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.p.fault_ma, 480);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    run(&b, 5000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);

    /* pulled out and another put in: the settings are the hub's, and hold
     * for that one too */
    power_set_plain(&b.p, 1000);
    b.load_mw = TILE_MW;
    run(&b, 5);
    CHECK(b.out.en_pd);
    b.charger = false;
    run(&b, 100);
    CHECK(b.out.en_host);
    b.charger = true;
    run(&b, 3 * PWR_PD_STEP_MS + 100);
    CHECK(b.out.en_pd && !b.out.en_host);
}

/* More than the board can take: the path stays off, and that is no fault. */
static void charger_too_high(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 100);
    CHECK(b.out.en_pd);
    b.charger_mv = 20000;
    step(&b);
    CHECK(!b.out.en_pd && !b.out.en_host);      /* at the first look */
    run(&b, 50);
    CHECK(!b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.p.tries, 0);
    CHECK_EQ(b.p.gave, 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    /* back where it was: on again when it has stayed there, and has said
     * what it has there */
    b.charger_mv = 15000;
    unsigned t = until_pd(&b, 1000);
    CHECK(t >= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 2);
    CHECK(b.out.en_pd);

    /* With the computer there it feeds the tiles meanwhile, and a short ends
     * as it ends without a charger: the one that is there lifts nothing. */
    b.host = b.configured = true;
    b.charger_mv = 20000;
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);       /* at once: its eFuse is not left on a moment */
    run(&b, 50);
    CHECK(b.out.en_host && !b.out.en_pd);
    b.shorted = true;
    run(&b, 10000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.tries, 3);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    b.on_ms[PWR_HOST] = 0;
    run(&b, 5000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
}

static void computer_only(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.host = true;
    run(&b, 500);
    CHECK(!b.out.en_host);                      /* not configured yet */
    b.configured = true;
    run(&b, 2);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK(!b.out.ilim_hi);
    CHECK_EQ(power_host_offer_ma(&b.p), 500);

    /* the three offers a Type-C socket can make, on either CC pin */
    static const struct { int mv; bool hi; int ma; } level[] = {
        { 0, false, 500 }, { 410, false, 500 }, { 650, false, 500 },
        { 670, true, 1500 }, { 920, true, 1500 }, { 1220, true, 1500 },
        { 1240, true, 3000 }, { 1680, true, 3000 },
    };
    for (unsigned i = 0; i < sizeof level / sizeof level[0]; i++) {
        for (int pin = 0; pin < 2; pin++) {
            b.cc1 = pin == 0 ? level[i].mv : 0;
            b.cc2 = pin == 1 ? level[i].mv : 0;
            run(&b, PWR_CC_PD_MS + PWR_CC_STABLE_MS);
            CHECK(!b.out.ilim_hi);
            run(&b, 1);
            CHECK_EQ(b.out.ilim_hi, level[i].hi);
            CHECK_EQ(power_host_offer_ma(&b.p), level[i].ma);
            CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), level[i].ma - 50);
            CHECK(b.out.en_host);
            /* a smaller offer counts as soon as it has lasted longer than a
             * PD message does, with no more waiting than that */
            b.cc1 = b.cc2 = 0;
            run(&b, PWR_CC_PD_MS);
            CHECK_EQ(b.out.ilim_hi, level[i].hi);
            CHECK_EQ(power_host_offer_ma(&b.p), 500);   /* what the pins say this moment */
            run(&b, 1);
            CHECK(!b.out.ilim_hi);
            CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 450);
        }
    }

    /* an offer that comes and goes is not taken */
    for (int i = 0; i < 1000; i++) {
        b.cc1 = (i % 100) < 80 ? 900 : 300;
        run(&b, 1);
        CHECK(!b.out.ilim_hi);
    }

    /* A computer that speaks PD sends its messages on the pin that carries
     * the offer, every 100 to 200 ms for the first seconds, and nobody here
     * answers. The pin reads as anything for a millisecond or two. The
     * offer is taken all the same, and kept. */
    static const int reads[] = { 560, 0, 1100, 1500, 300 };
    bench_init(&b, 15);
    b.host = b.configured = true;
    const int taken = PWR_CC_PD_MS + PWR_CC_STABLE_MS + 4;
    for (int i = 0; i < 8000; i++) {
        b.cc2 = (i % 100) < 2 ? reads[(i / 100) % 5] : 920;
        run(&b, 1);
        if (i >= taken && !b.out.ilim_hi) {
            CHECK(b.out.ilim_hi);
            break;
        }
    }
    CHECK(b.out.ilim_hi);
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 1450);
    /* ... and at 3 A, where a message reads lower than either offer */
    for (int i = 0; i < 8000; i++) {
        b.cc2 = (i % 100) < 2 ? reads[(i / 100) % 5] : 1680;
        run(&b, 1);
        if (!b.out.ilim_hi) {
            CHECK(b.out.ilim_hi);
            break;
        }
    }
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 2950);
    b.cc2 = 0;
    run(&b, PWR_CC_PD_MS + 2);
    CHECK(!b.out.ilim_hi);

    /* unplugged: off */
    b.host = false;
    run(&b, 2);
    CHECK(!b.out.en_host);
    CHECK_EQ(b.p.tries, 0);
}

static void suspend(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.host = b.configured = true;
    run(&b, 100);
    CHECK(b.out.en_host);
    b.suspended = true;
    run(&b, 2);
    CHECK(!b.out.en_host);
    CHECK(strcmp(power_state_name(&b.p), "off") == 0);
    run(&b, 5000);
    CHECK(!b.out.en_host);
    b.suspended = false;
    run(&b, 2);
    CHECK(b.out.en_host);
    CHECK_EQ(b.p.tries, 0);

    /* the computer takes the configuration away (a bus reset): off too */
    b.configured = false;
    run(&b, 2);
    CHECK(!b.out.en_host);

    /* a suspended computer does not stop the charger's path */
    b.configured = true;
    b.suspended = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 100);
    CHECK(b.out.en_pd && !b.out.en_host);
}

static void fault_and_retry(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 500);

    /* a short: off within the flag's delay, then a try every second */
    b.shorted = true;
    unsigned n = 0;
    while (b.out.en_pd && n < 1000) {
        step(&b);
        n++;
    }
    CHECK(n <= PWR_LOW_MS + 2);
    CHECK_EQ(b.p.tries, 1);
    CHECK_EQ(b.p.fault, PWR_FAULT_LOW);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK(strcmp(power_state_name(&b.p), "retry") == 0);

    b.on_ms[PWR_PD] = 0;
    run(&b, PWR_RETRY_MS - 5);
    CHECK_EQ(b.on_ms[PWR_PD], 0);               /* off for the whole second */
    run(&b, 10);
    CHECK(b.out.en_pd);                         /* second try */
    run(&b, 200);
    CHECK(!b.out.en_pd);
    CHECK_EQ(b.p.tries, 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_FLAG);        /* at switch-on the flag comes before VIN counts as low */
    run(&b, PWR_RETRY_MS);
    run(&b, 200);
    CHECK_EQ(b.p.tries, 3);
    CHECK(strcmp(power_state_name(&b.p), "locked") == 0);

    /* locked: nothing more, however long */
    b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK(!b.out.en_host);

    /* the short goes away, but locked stays locked until someone acts */
    b.shorted = false;
    run(&b, 3000);
    CHECK(!b.out.en_pd);
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 5);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.tries, 0);

    /* one fault, then fine for ten seconds: the count starts again */
    b.shorted = true;
    run(&b, 100);
    b.shorted = false;
    CHECK_EQ(b.p.tries, 1);
    run(&b, PWR_RETRY_MS + 100);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.tries, 1);
    run(&b, PWR_HEALTHY_MS);
    CHECK_EQ(b.p.tries, 0);

    /* locked is also undone by pulling the plug */
    b.shorted = true;
    run(&b, 3 * (PWR_RETRY_MS + 300));
    CHECK(strcmp(power_state_name(&b.p), "locked") == 0);
    b.charger = false;
    run(&b, 10);
    CHECK(strcmp(power_state_name(&b.p), "off") == 0);
    b.shorted = false;
    b.charger = true;
    until_pd(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.tries, 0);
}

/* The same with only the computer: the short must not be fed for longer
 * than a few tries either. */
static void fault_on_computer(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.host = b.configured = true;
    b.shorted = true;
    run(&b, 10000);
    CHECK(strcmp(power_state_name(&b.p), "locked") == 0);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK(b.on_ms[PWR_HOST] <= 3 * (PWR_FLAG_MS + 18 + 2));
    CHECK(!b.out.en_host);

    /* with both plugged in and a short, the hub does not hop from one to the other */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.shorted = true;
    run(&b, 20000);
    CHECK(strcmp(power_state_name(&b.p), "locked") == 0);
    CHECK(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD] <= 4 * 60);
}

/* The output above the charger's voltage: the tiles' capacitors hold it up
 * for a while when the voltage drops, the eFuse blocks, and flags that. Not
 * a fault. */
static void reverse_blocking(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 500);

    /* the charger sags, not so far that it is another voltage */
    b.held_mv = 15000;
    b.charger_mv = 13500;
    run(&b, 2000);
    CHECK(b.p.in.flt_pd);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.tries, 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 3000);
    b.held_mv = 0;
    b.charger_mv = 15000;
    run(&b, 100);
    CHECK(!b.p.in.flt_pd);

    /* asked for 9 V, the tiles are off it while it changes over, and on
     * again at 9 V with the output still up where it was */
    b.held_mv = 15000;
    power_set_pd(&b.p, 9, b.now);
    run(&b, 2000);
    CHECK_EQ(b.charger_mv, 9000);
    CHECK(b.out.en_pd);
    CHECK(b.p.in.flt_pd);
    CHECK_EQ(b.p.tries, 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    CHECK_EQ(b.out.pd_volts, 9);
    b.held_mv = 0;
    run(&b, 100);
    CHECK_EQ(b.vin, 9000);
    CHECK(b.out.en_pd);

    /* and back up */
    power_set_pd(&b.p, 15, b.now);
    run(&b, 1000);
    CHECK_EQ(b.vin, 15000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.tries, 0);
}

/* The computer says what it has, and the eFuse's resistor does not know it:
 * tiles that draw more than that go off, and stay off. */
static void budget_computer(void)
{
    bench_t b;

    /* a port that says nothing has 500 mA, 50 of them the hub's own: a tile */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = TILE_MW;
    run(&b, 20000);
    CHECK(b.out.en_host);
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 450);
    CHECK_EQ(b.p.in.ihost_ma, 240);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* a second one is too much, though the eFuse would carry it */
    b.load_mw = 2 * TILE_MW;
    unsigned t = until_off(&b, 5000);
    CHECK_EQ(t, PWR_BUDGET_MS);
    CHECK(is(&b, "locked"));                    /* at once: a second try would find the same tiles */
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.p.fault_ma, 480);
    CHECK_EQ(b.p.fault_mv, 5000);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    CHECK_EQ(b.p.tries, 0);
    b.on_ms[PWR_HOST] = 0;
    run(&b, 30000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);

    /* `power retry` with the same tiles ends the same way, and as soon */
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 2);
    CHECK(b.out.en_host);
    until_off(&b, 5000);
    CHECK(b.on_ms[PWR_HOST] >= PWR_BUDGET_MS && b.on_ms[PWR_HOST] <= PWR_BUDGET_MS + 2);
    CHECK(is(&b, "locked"));
    /* ... and with a tile less it stays on */
    b.load_mw = TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 20000);
    CHECK(b.out.en_host);

    /* A path that comes on gets no time in which the tiles may draw what
     * they like: all the eFuse lets through, from the moment the computer
     * has the hub, is cut as soon as it would be later. */
    bench_init(&b, 15);
    b.host = true;
    b.load_mw = 5 * PWR_LIMIT_HOST_MA;          /* 500 mA at 5 V */
    run(&b, 1000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    b.configured = true;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_ma, PWR_LIMIT_HOST_MA);
    CHECK(b.on_ms[PWR_HOST] >= PWR_BUDGET_MS && b.on_ms[PWR_HOST] <= PWR_BUDGET_MS + 2);
    /* ... while what the tiles take to start, a few milliseconds at the
     * eFuse's limit, is let pass */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = 5 * PWR_LIMIT_HOST_MA;
    run(&b, PWR_BUDGET_MS / 2);
    b.load_mw = TILE_MW;
    run(&b, 20000);
    CHECK(b.out.en_host);
    CHECK_EQ(b.p.fault, PWR_OK);
    b.load_mw = 2 * TILE_MW;                    /* and is not held against them later */
    t = until_off(&b, 5000);
    CHECK_EQ(t, PWR_BUDGET_MS);

    /* Each path's time is its own. A tile is more than this charger's
     * 50 mA, for 30 ms; then the charger is pulled, the computer has the
     * tile, and a second one is too much for it: for its 40 ms, not for 10. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 50;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK(!power_counting(&b.p));
    b.load_mw = TILE_MW;                        /* 80 mA at 15 V */
    run(&b, PWR_BUDGET_MS - 10);
    CHECK(b.out.en_pd);
    CHECK(power_counting(&b.p));
    b.charger = false;
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK(!power_counting(&b.p));
    b.load_mw = 2 * TILE_MW;
    t = until_off(&b, 1000);
    CHECK_EQ(t, PWR_BUDGET_MS);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK(!power_counting(&b.p));               /* nothing is on: nothing to count */

    /* where the line is: a reading may be 15 % short of the truth */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = 391 * 5;
    run(&b, 5000);
    CHECK(b.out.en_host);
    b.load_mw = 392 * 5;
    run(&b, PWR_BUDGET_MS + 2);
    CHECK(!b.out.en_host);
    CHECK_EQ(b.p.fault_ma, 392);

    /* too much for a moment is nothing, nor is too much half of the time */
    b.load_mw = TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 500);
    for (int i = 0; i < 40; i++) {
        b.load_mw = 2 * TILE_MW;
        run(&b, PWR_BUDGET_MS - 5);
        b.load_mw = TILE_MW;
        run(&b, PWR_BUDGET_MS - 5);
    }
    CHECK(b.out.en_host);
    CHECK_EQ(b.p.fault_ma, 392);
    /* ... but more of the time than not adds up: 30 ms over and 10 under
     * are 20 over, and the second round ends it */
    run(&b, 500);
    t = 0;
    for (int i = 0; i < 40 && b.out.en_host; i++) {
        b.load_mw = 2 * TILE_MW;
        for (int k = 0; k < 30 && b.out.en_host; k++, t++)
            run(&b, 1);
        b.load_mw = TILE_MW;
        for (int k = 0; k < 10 && b.out.en_host; k++, t++)
            run(&b, 1);
    }
    CHECK_EQ(t, 30 + 10 + PWR_BUDGET_MS - 20);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_ma, 480);

    /* The hub looks less often than every millisecond for once. A look
     * that finds the tiles over counts all the time since the look before:
     * they may have been over all of it. */
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 500);
    b.load_mw = 2 * TILE_MW;
    b.stride = 3;
    CHECK_EQ(until_off(&b, 500), (PWR_BUDGET_MS + 2) / 3);
    b.stride = 0;
    b.load_mw = TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 500);
    b.load_mw = 2 * TILE_MW;
    b.stride = 20;
    CHECK_EQ(until_off(&b, 500), PWR_BUDGET_MS / 20);
    b.stride = 0;
    /* ... and one that finds them under takes 5 ms off, however long it
     * was: 30 ms over, a look after 20 ms that finds them under, 15 over */
    b.load_mw = TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 500);
    b.load_mw = 2 * TILE_MW;
    run(&b, 30);
    b.load_mw = TILE_MW;
    b.stride = 20;
    step(&b);
    b.stride = 0;
    b.load_mw = 2 * TILE_MW;
    CHECK_EQ(until_off(&b, 500), PWR_BUDGET_MS - 30 + PWR_STEP_MAX_MS);
    /* ... under what the source has as well as over it: 30 ms over, 12 under */
    b.load_mw = TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 500);
    b.stride = 3;
    b.load_mw = 2 * TILE_MW;
    run(&b, 10);
    b.load_mw = TILE_MW;
    run(&b, 4);
    b.load_mw = 2 * TILE_MW;
    CHECK_EQ(until_off(&b, 500), (PWR_BUDGET_MS - 30 + 12 + 2) / 3);
    b.stride = 0;
    b.load_mw = TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 500);
    CHECK(b.out.en_host);

    /* three tiles are more than the eFuse lets through: that is the old
     * story, with its three tries, and what the path carried is on record */
    b.load_mw = 3 * TILE_MW;
    b.on_ms[PWR_HOST] = 0;
    run(&b, 10000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_FLAG);
    CHECK_EQ(b.p.tries, 3);
    CHECK(b.on_ms[PWR_HOST] <= 3 * (PWR_FLAG_MS + 18 + 2));
    CHECK_EQ(b.p.fault_ma, PWR_LIMIT_HOST_MA);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    /* a port that begins to offer more lifts nothing here: it was a fault */
    b.cc1 = 920;
    run(&b, 5000);
    CHECK(is(&b, "locked"));
    b.cc1 = 0;
    run(&b, 500);
    /* nor does a charger while the console says off */
    power_command(&b.p, PWR_CMD_OFF, b.now);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    run(&b, 5000);
    CHECK(is(&b, "manual off"));
    CHECK(!b.out.en_pd && !b.out.en_host);
    b.charger = false;
    run(&b, 10);
    power_command(&b.p, PWR_CMD_AUTO, b.now);
    run(&b, 10000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_FLAG);
    /* otherwise it does: it may have what the computer had not, and gets
     * its own three tries */
    b.charger = true;
    t = until_pd(&b, 5000);
    CHECK(t < 400);
    CHECK_EQ(b.p.tries, 0);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.vin, 15000);

    /* a port that says 1.5 A: five tiles, and the eFuse lets 1.43 A through */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.cc1 = 920;
    b.load_mw = 5 * TILE_MW;
    run(&b, 20000);
    CHECK(b.out.en_host && b.out.ilim_hi);
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 1450);
    b.load_mw = 1260 * 5;
    run(&b, 5000);
    CHECK(b.out.en_host);
    b.load_mw = 1261 * 5;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_budget_ma, 1450);
    /* ... and one that says 3 A has more than the eFuse will ever pass */
    b.cc1 = 0;
    b.cc2 = 1680;
    run(&b, PWR_CC_PD_MS + PWR_CC_STABLE_MS - 5);
    CHECK(is(&b, "locked"));
    run(&b, 10);
    CHECK(b.out.en_host);                       /* what they drew fits now: on again, unasked */
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 2950);
    b.load_mw = 1430 * 5;
    run(&b, 20000);
    CHECK(b.out.en_host);

    /* the offer taken back: two tiles are too much again */
    b.load_mw = 2 * TILE_MW;
    run(&b, 1000);
    CHECK(b.out.en_host);
    b.cc2 = 0;
    t = until_off(&b, 5000);
    CHECK_EQ(t, PWR_BUDGET_MS);                 /* from the first look that shows it */
    CHECK(t < 60);                              /* what Type-C gives a sink for it */
    CHECK_EQ(b.p.fault_budget_ma, 450);
    /* ... and no longer when the hub stands still for 20 ms right after
     * that first look (it erases a sector of its flash, say) */
    b.cc2 = 1680;
    run(&b, PWR_CC_PD_MS + PWR_CC_STABLE_MS + 5);
    CHECK(b.out.en_host);
    run(&b, 1000);
    b.cc2 = 0;
    step(&b);
    CHECK(power_counting(&b.p));
    b.stride = 20;
    step(&b);
    b.stride = 0;
    t = 1 + 20 + until_off(&b, 5000);
    CHECK_EQ(t, PWR_BUDGET_MS);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    /* ... while a PD message on the pin, a millisecond or two of anything,
     * costs the tiles nothing */
    b.cc2 = 1680;
    run(&b, PWR_CC_PD_MS + PWR_CC_STABLE_MS + 5);
    CHECK(b.out.en_host);
    for (int i = 0; i < 3000; i++) {
        b.cc2 = (i % 100) < 2 ? 300 : 1680;
        run(&b, 1);
    }
    CHECK(b.out.en_host);
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 2950);
    b.cc2 = 0;
    until_off(&b, 5000);
    /* ... and an offer that comes and goes lifts nothing */
    for (int i = 0; i < 1000; i++) {
        b.cc1 = (i % 100) < 80 ? 900 : 300;
        run(&b, 1);
    }
    CHECK(is(&b, "locked"));
    CHECK(!b.out.en_host);

    /* the plug pulled: forgotten, and found again with the same tiles */
    b.cc1 = 0;
    b.load_mw = 2 * TILE_MW;
    b.host = false;
    run(&b, 100);
    CHECK(is(&b, "off"));
    b.host = true;
    run(&b, 20);
    CHECK(b.out.en_host);
    run(&b, 400);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_ma, 480);

    /* `power off` after it: off, whatever the port says then or whoever comes */
    power_command(&b.p, PWR_CMD_OFF, b.now);
    b.cc1 = 1680;
    run(&b, 5000);
    CHECK(is(&b, "manual off"));
    CHECK_EQ(power_budget_ma(&b.p, PWR_HOST), 2950);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.on_ms[PWR_HOST] = b.on_ms[PWR_PD] = 0;
    run(&b, 5000);
    CHECK(is(&b, "manual off"));
    CHECK_EQ(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD], 0);
    power_command(&b.p, PWR_CMD_AUTO, b.now);
    run(&b, 5);
    CHECK(b.out.en_pd);
}

/* The charger: what it says it can give at the voltage it gives. */
static void budget_charger(void)
{
    bench_t b;
    unsigned t;

    /* 3 A at 15 V: sixteen tiles are nothing to it */
    bench_init(&b, 15);
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 3000;
    b.says_after = 250;
    b.charger = true;
    b.load_mw = 16 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 3000);
    CHECK_EQ(b.p.in.ipd_ma, 1280);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* 1 A at 15 V: ten tiles (0.8 A, or 0.92 if the reading is short) */
    bench_init(&b, 15);
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 1000;
    b.says_after = 250;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    /* ... and not eleven */
    b.load_mw = 11 * TILE_MW;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK_EQ(b.p.fault_ma, 880);
    CHECK_EQ(b.p.fault_mv, 15000);
    CHECK_EQ(b.p.fault_budget_ma, 1000);
    /* the computer is not given them instead: it has less */
    b.host = b.configured = true;
    b.on_ms[PWR_HOST] = b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD], 0);
    CHECK(is(&b, "locked"));

    /* What it says counts from the moment the tiles are on: no time at the
     * start in which they may draw what they like. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.charger = true;
    b.load_mw = 11 * TILE_MW;
    until_pd(&b, 5000);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_budget_ma, 1000);
    CHECK_EQ(b.on_ms[PWR_PD], t);
    /* ... nor when it says it while the hub waits for the voltage, or after */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.says_after = 600;
    b.charger = true;
    b.load_mw = 11 * TILE_MW;
    t = until_pd(&b, 5000);
    CHECK(t >= 600 && t <= 600 + 5);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);

    /* a charger that says it late: the tiles wait for it, and are held to
     * it from their first moment */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.says_after = 2000;
    b.charger = true;
    b.load_mw = 11 * TILE_MW;
    run(&b, 1990);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    t = 1990 + until_pd(&b, 5000);
    CHECK(t >= 2000 && t <= 2000 + 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.on_ms[PWR_PD], t);

    /* One that raises its voltage and never says a number has what nobody
     * knows: 1.55 A at 12 V are not drawn from it for a moment, ... */
    bench_init(&b, 15);
    b.gives[12] = true;
    b.charger = true;
    b.load_mw = 18600;
    run(&b, 20000);
    CHECK_EQ(b.charger_mv, 12000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK(is(&b, "off"));
    CHECK_EQ(b.p.fault, PWR_OK);
    /* ... and when the settings say what it has, 15 W here, it is held to
     * that at the voltage it gives: 1.25 A at 12 V */
    power_set_plain(&b.p, 3000);
    until_pd(&b, 10);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1250);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_ma, 1550);
    CHECK_EQ(b.p.fault_mv, 12000);
    CHECK_EQ(b.p.fault_budget_ma, 1250);
    b.load_mw = 13 * TILE_MW;                   /* 1.3 A, which may be 1.5 */
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    until_pd(&b, 10);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    b.load_mw = 10 * TILE_MW;                   /* 1 A, or 1.15 */
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.vin, 12000);
    /* ... 5 A at 5 V is the most they can say, and at 15 V that is as much
     * as the charger's path carries */
    power_set_plain(&b.p, PWR_PLAIN_MAX_MA);
    step(&b);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2083);
    CHECK(PWR_PLAIN_MAX_MA * 5000u / 15000u <= PWR_LIMIT_PD_MA);
    CHECK(PWR_PLAIN_MAX_MA * 5000u / 15000u + 5 >= PWR_LIMIT_PD_MA);

    /* Asked for another voltage, the charger is another supply: what it has
     * there it says once it is there. So the tiles are off it while it
     * changes over, and held to the new number from the first moment. Up
     * from 9 V, where this one has 2 A, to 15 V, where it has 1 A: 12 W are
     * 1.33 A and then 0.8 A. */
    bench_init(&b, 9);
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 2000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 3000);
    CHECK_EQ(b.p.in.ipd_ma, 1333);
    power_set_pd(&b.p, 15, b.now);
    step(&b);
    CHECK(!b.out.en_pd);
    CHECK(is(&b, "pd wait"));
    CHECK_EQ(b.out.pd_volts, 15);
    b.on_ms[PWR_PD] = 0;
    run(&b, 300);
    CHECK_EQ(b.charger_mv, 9000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);      /* 9 V's, while it is at 9 V */
    b.says_ma = 1000;
    run(&b, PWR_PD_MOVE_MS + 5);
    CHECK_EQ(b.charger_mv, 15000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);         /* and nobody's when it is not */
    CHECK_EQ(b.p.pd_why, PWR_SAID_EARLY);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    t = PWR_PD_MOVE_MS + 5 + until_pd(&b, 5000);
    CHECK(t >= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    /* ... for a while the lowest it says: it may say the old one once more */
    b.says_ma = 2000;
    run(&b, 200);
    CHECK_EQ(b.vin, 15000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    b.says_ma = 1000;
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.fault, PWR_OK);
    CHECK_EQ(b.p.gave, 0);                      /* it did as it was asked */
    /* ... where eleven tiles, 0.88 A or 1.01, find no time without a limit */
    b.load_mw = 11 * TILE_MW;
    run(&b, 100);
    CHECK(is(&b, "locked"));
    b.load_mw = 10 * TILE_MW;
    run(&b, 5);
    CHECK(is(&b, "locked"));                    /* what they drew is what counts */
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 100);
    CHECK(b.out.en_pd);
    /* (asked for what it gives already, nothing happens) */
    power_set_pd(&b.p, 15, b.now);
    run(&b, 5);
    CHECK(b.out.en_pd);

    /* Down from 15 V to 9 V the same 12 W are 1.33 A: more than the 1 A it
     * had at 15 V, which is of no matter at 9 V, where it has 2 A again. */
    power_set_pd(&b.p, 9, b.now);
    step(&b);
    CHECK(!b.out.en_pd);
    run(&b, 300);
    b.says_ma = 2000;
    b.on_ms[PWR_PD] = 0;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    CHECK_EQ(b.charger_mv, 9000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.in.ipd_ma, 1333);
    CHECK(is(&b, "pd"));
    /* ... and had it 1 A there, that would be that */
    b.says_ma = 1000;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_ma, 1333);
    CHECK_EQ(b.p.fault_mv, 9000);
    CHECK_EQ(b.p.fault_budget_ma, 1000);

    /* Off, and the charger changes its terms: on again if the same watts
     * fit them. 12 W are 0.8 A at 15 V, which may be 0.92: 900 mA will not
     * do, 950 will. */
    b.says_ma = 900;
    power_set_pd(&b.p, 15, b.now);
    run(&b, 3000);
    CHECK_EQ(b.charger_mv, 15000);
    CHECK(is(&b, "locked"));
    b.says_ma = 950;
    run(&b, 5);
    CHECK(b.out.en_pd);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.in.ipd_ma, 800);
    /* ... and a charger that stops saying anything lifts nothing */
    b.load_mw = 12 * TILE_MW;
    run(&b, PWR_BUDGET_MS + 5);
    CHECK(is(&b, "locked"));
    b.says_ma = 0;
    run(&b, 5000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK(!power_pd_usable(&b.p));

    /* Nor does the old voltage's number while the new one's is on its way:
     * 14.4 W were too much for the 1.5 A this charger has at 9 V, and are
     * too much for the 0.8 A it has at 15 V. */
    bench_init(&b, 9);
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 1500;
    b.charger = true;
    b.load_mw = 12 * TILE_MW;
    run(&b, 5000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_ma, 1600);
    CHECK_EQ(b.p.fault_mv, 9000);
    b.on_ms[PWR_PD] = 0;
    power_set_pd(&b.p, 15, b.now);
    run(&b, PWR_PD_STEP_MS - 10);
    CHECK_EQ(b.charger_mv, 15000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1500);
    b.says_ma = 800;
    run(&b, 10000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    /* ... where 1.2 A would have done: 0.96 A, or 1.1 */
    b.says_ma = 1200;
    run(&b, 5);
    CHECK(b.out.en_pd);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.in.ipd_ma, 960);

    /* A chip that goes on saying the old voltage's number at the new one is
     * believed, for all the hub can tell, until it says the new one: 1 A
     * at 15 V again, and the 12 W are on with the 2 A of before. */
    bench_init(&b, 9);
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 2000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 3000);
    power_set_pd(&b.p, 15, b.now);
    until_off(&b, 5);
    until_pd(&b, 5000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    b.load_mw = 14 * TILE_MW;                   /* 1.12 A, or 1.29 */
    run(&b, 500);
    CHECK(b.out.en_pd);
    b.says_ma = 1000;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault_budget_ma, 1000);
}

/* A charger that said what it has, and says so no more. If the PD chip
 * says that there is no number (it has no agreement with the charger any
 * more), the tiles are off the charger at once: what it has now, nobody
 * knows. If the chip does not answer, the last number holds for a while. */
static void charger_mute(void)
{
    bench_t b;
    unsigned t;

    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 2000;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);

    /* The chip does not answer. A moment of that is nothing. */
    CHECK(PWR_PD_FRESH_MS <= CH224_FRESH_MS);   /* or the driver forgets the number first */
    b.deaf = true;
    run(&b, PWR_PD_FRESH_MS - PWR_OVERLAP_MS - 5);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    b.deaf = false;
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK(power_pd_usable(&b.p));

    /* Longer: the computer has the tiles, and gets them while the number
     * still stands. Its eFuse is on before the charger's goes off, so they
     * never lose power: at 15 V it blocks, and lets through the moment the
     * 15 V are gone. */
    b.deaf = true;
    b.dark_ms = 0;
    t = 0;
    while (!b.out.en_host && t < 5000) {
        step(&b);
        t++;
    }
    CHECK(t >= PWR_PD_FRESH_MS - PWR_OVERLAP_MS && t <= PWR_PD_FRESH_MS - PWR_OVERLAP_MS + 2);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    CHECK_EQ(b.vin, 15000);
    t = 0;
    while (b.out.en_pd && t < 5000) {
        step(&b);
        CHECK(b.vin >= 5000);
        t++;
    }
    CHECK_EQ(t, PWR_OVERLAP_MS);
    CHECK(b.out.en_host);
    step(&b);
    CHECK_EQ(b.vin, 5000);
    CHECK(!power_pd_usable(&b.p));
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    run(&b, 20000);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK(is(&b, "host"));
    CHECK_EQ(b.charger_mv, 15000);              /* it is there, and is left alone */
    CHECK_EQ(b.dark_ms, 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    CHECK_EQ(b.p.pd_why, PWR_SAID_NO_MORE);
    CHECK_EQ(b.p.gave, 0);                      /* the tiles were off it in time */
    /* ... it speaks again: the charger's again, with what it says now */
    b.deaf = false;
    b.says_ma = 1500;
    run(&b, PWR_OVERLAP_MS + 5);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1500);
    CHECK_EQ(b.dark_ms, 0);

    /* The chip answers, and has no number any more: the computer's at once,
     * with no moment of both. The charger's eFuse may not stay on for what
     * nobody knows. */
    b.says_ma = 0;
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK_EQ(b.p.pd_why, PWR_SAID_NO_MORE);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK(!power_pd_usable(&b.p));
    run(&b, 5000);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK_EQ(b.p.gave, 1);                      /* it gave way under them, as far as that goes */
    CHECK_EQ(b.p.fault, PWR_OK);
    /* ... it speaks again: the charger's again */
    b.says_ma = 1500;
    run(&b, PWR_OVERLAP_MS + 5);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1500);
    /* ... but not at once: it had the tiles when it took its word back, and
     * is given the time to finish what it is doing */
    b.says_ma = 0;
    step(&b);
    b.says_ma = 1500;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_QUIET_MS && t <= PWR_PD_QUIET_MS + 2);
    CHECK_EQ(b.dark_ms, 0);
    /* (pulled out, its eFuse is off at once: there is nothing to hand over) */
    run(&b, 5000);
    b.charger = false;
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);

    /* The number holds while the chip is silent: eleven tiles are more than
     * the 1 A it last said. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.deaf = true;
    run(&b, 100);
    b.load_mw = 11 * TILE_MW;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_budget_ma, 1000);

    /* With no computer the tiles are off, and that is no fault. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.deaf = true;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_PD_FRESH_MS && t <= PWR_PD_FRESH_MS + 2);
    CHECK(is(&b, "off"));
    CHECK_EQ(b.p.fault, PWR_OK);
    CHECK_EQ(b.p.tries, 0);
    b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    /* ... the settings do not vouch for a supply that spoke for itself */
    power_set_plain(&b.p, 3000);
    run(&b, 5000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    power_set_plain(&b.p, 0);
    /* ... and on again when it speaks */
    b.deaf = false;
    run(&b, 5);
    CHECK(b.out.en_pd);
    /* ... off at the first look when the chip says that there is none */
    run(&b, 5000);
    b.says_ma = 0;
    t = until_off(&b, 5000);
    CHECK_EQ(t, 1);
    CHECK(is(&b, "off"));
    CHECK_EQ(b.p.fault, PWR_OK);
    b.says_ma = 1000;
    run(&b, PWR_PD_QUIET_MS - 5);
    CHECK(!b.out.en_pd);
    run(&b, 10);
    CHECK(b.out.en_pd);

    /* With a computer that cannot carry them they are off, locked, until
     * the charger speaks: it may have what the computer had not. The
     * computer is not tried: what they draw is known. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 1000;
    b.charger = true;
    b.load_mw = 2 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    b.deaf = true;
    b.on_ms[PWR_HOST] = 0;
    run(&b, PWR_PD_FRESH_MS + 10);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.p.fault_ma, 480);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    run(&b, 20000);
    CHECK(is(&b, "locked"));
    b.deaf = false;
    run(&b, 5);
    CHECK(b.out.en_pd);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);

    /* Pulled out and put in again it is another charger, of which nothing
     * is known yet: if that one never says a number, the settings may vouch
     * for it. */
    b.host = false;
    b.says_ma = 0;
    run(&b, 10);
    CHECK(!b.out.en_pd);
    CHECK(!power_pd_usable(&b.p));
    power_set_plain(&b.p, 3000);
    b.charger = false;
    run(&b, 100);
    b.charger = true;
    b.on_ms[PWR_PD] = 0;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 5);
    CHECK(power_pd_usable(&b.p));
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    /* ... and without them it is not used */
    power_set_plain(&b.p, 0);
    step(&b);
    CHECK(!b.out.en_pd);
    b.charger = false;
    run(&b, 100);
    b.charger = true;
    b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK(is(&b, "off"));

    /* At 5 V too: it said 900 mA, and says nothing now. */
    bench_init(&b, 5);
    b.says_ma = 900;
    b.charger = true;
    b.load_mw = 2 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    b.says_ma = 0;
    t = until_off(&b, 5000);
    CHECK_EQ(t, 1);
    CHECK(!power_pd_usable(&b.p));
    CHECK_EQ(b.p.fault, PWR_OK);

    /* Tiles that were too many for what it said, and then it says nothing:
     * off they stay. What the settings trust a silent supply with is not
     * what this one has. */
    bench_init(&b, 5);
    b.says_ma = 400;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.load_mw = 2 * TILE_MW;
    until_off(&b, 5000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    b.says_ma = 0;
    run(&b, PWR_PD_WORD_MS + 10);
    power_set_plain(&b.p, 3000);
    run(&b, 5000);
    CHECK(is(&b, "locked"));
    b.says_ma = 1000;                           /* its own word lifts it */
    run(&b, 5);
    CHECK(b.out.en_pd);

    /* `power off` in the moment both eFuses are on: both off. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 2000;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.deaf = true;
    run(&b, PWR_PD_FRESH_MS - PWR_OVERLAP_MS + 5);
    CHECK(b.out.en_pd && b.out.en_host);
    power_command(&b.p, PWR_CMD_OFF, b.now);
    step(&b);
    CHECK(!b.out.en_pd && !b.out.en_host);
    run(&b, 5000);
    CHECK(!b.out.en_pd && !b.out.en_host);
}

/* A charger's number is one voltage's, and one agreement's. When its
 * voltage goes somewhere else unasked, or the PD chip's PG goes, or the chip
 * says that there is no number any more, the tiles are off the charger
 * until it says what it has now. */
static void charger_moves(void)
{
    bench_t b;
    unsigned t, n;

    /* 15 V and 3 A, and 6.5 W of tiles. The charger falls back to 5 V, where
     * they are 1.3 A, and the chip has no number any more: off at the first
     * look. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 6500;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK_EQ(b.p.in.ipd_ma, 433);
    b.charger_mv = 5000;
    b.says_ma = 0;
    t = until_off(&b, 5000);
    CHECK_EQ(t, 1);
    CHECK_EQ(b.p.pd_why, PWR_SAID_NO_MORE);
    CHECK(is(&b, "off"));
    CHECK_EQ(b.p.fault, PWR_OK);
    b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK_EQ(b.p.gave, 1);
    /* ... until it says what it has at 5 V */
    b.says_ma = 3000;
    run(&b, 5);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.vin, 5000);
    CHECK_EQ(b.p.in.ipd_ma, 1300);

    /* The same, and the chip does not answer just then: the number it last
     * gave is 15 V's, and goes when the voltage has stayed away for a few
     * looks. The one in the driver's memory does not come back for it. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 6500;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.deaf = true;
    run(&b, 100);
    b.charger_mv = 5000;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_PD_MOVE_MS && t <= PWR_PD_MOVE_MS + 2);
    CHECK_EQ(b.p.pd_why, PWR_SAID_MOVED);
    CHECK(is(&b, "off"));
    b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);

    /* With a computer that can carry them, the tiles are the computer's at
     * that look, with no time of both: the charger's eFuse does not stay on
     * for a number that is no more. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    b.charger_mv = 5000;
    b.says_ma = 0;
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);
    run(&b, 100);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK_EQ(b.p.fault, PWR_OK);
    /* ... and with one that cannot, nobody's */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 6500;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    b.on_ms[PWR_HOST] = 0;
    b.charger_mv = 5000;
    b.says_ma = 0;
    step(&b);
    CHECK(!b.out.en_host && !b.out.en_pd);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.p.fault_ma, 1300);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    CHECK(is(&b, "locked"));

    /* A charger that goes to another voltage and has a number there: off it
     * until the chip is asked again with the voltage at rest, and some time
     * gone. The driver asks every 200 ms. */
    bench_init(&b, 15);
    b.poll_ms = 200;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 2 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.charger_mv = 9000;
    b.says_ma = 2000;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_PD_MOVE_MS && t <= PWR_PD_MOVE_MS + 2);
    CHECK_EQ(b.p.pd_why, PWR_SAID_MOVED);
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_QUIET_MS && t <= PWR_PD_QUIET_MS + 200);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    CHECK_EQ(b.p.gave, 1);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.vin, 9000);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* One look that finds the voltage somewhere else is no move, however
     * long ago the look before was (the chip stood still: it wrote its
     * flash). Two are. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.stride = 20;
    b.charger_mv = 9000;
    step(&b);
    b.charger_mv = 15000;
    step(&b);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 3000);
    run(&b, 100);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.gave, 0);
    b.charger_mv = 9000;
    step(&b);
    CHECK(b.out.en_pd);
    step(&b);
    CHECK(!b.out.en_pd);
    CHECK_EQ(b.p.pd_why, PWR_SAID_MOVED);

    /* PG alone: voltage and number as they were, and the PD chip takes its
     * PG away. The agreement is off, whatever comes of it: off the charger,
     * until it gives a number that is asked for some time after that. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.no_pg = true;
    run(&b, PWR_PD_MOVE_MS - 2);
    b.no_pg = false;
    run(&b, 100);
    CHECK(b.out.en_pd);                         /* a glitch on the pin is nothing */
    CHECK_EQ(b.p.gave, 0);
    b.no_pg = true;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_PD_MOVE_MS && t <= PWR_PD_MOVE_MS + 2);
    CHECK_EQ(b.p.pd_why, PWR_SAID_PG);
    CHECK(is(&b, "off"));
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_QUIET_MS && t <= PWR_PD_QUIET_MS + 2);
    CHECK_EQ(b.p.gave, 1);
    run(&b, 1000);
    CHECK(b.out.en_pd);                         /* PG stays away, and is not waited for */
    /* ... three times running, and the tiles stay off: no supply to go on with */
    b.no_pg = false;
    run(&b, 1000);
    b.no_pg = true;
    run(&b, 1000);
    CHECK_EQ(b.p.gave, 2);
    CHECK(b.out.en_pd);
    b.no_pg = false;
    run(&b, 1000);
    b.no_pg = true;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_GAVE);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    b.on_ms[PWR_PD] = 0;
    run(&b, 20000);
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 5);
    CHECK(b.out.en_pd);
    /* (ten good seconds between them, and they are not in a row) */
    run(&b, PWR_HEALTHY_MS);
    b.no_pg = false;
    run(&b, 1000);
    b.no_pg = true;
    run(&b, 1000);
    CHECK_EQ(b.p.gave, 1);
    run(&b, PWR_HEALTHY_MS);
    CHECK_EQ(b.p.gave, 0);

    /* A PD chip whose PG never comes is not held to it. */
    bench_init(&b, 15);
    b.no_pg = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = TILE_MW;
    t = until_pd(&b, 5000);
    CHECK(t < 500);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.vin, 15000);
    CHECK_EQ(b.p.gave, 0);
    /* ... nor one whose PG comes late */
    b.no_pg = false;
    run(&b, 1000);
    CHECK(b.out.en_pd);

    /* Asked for another voltage with a computer there that can carry the
     * tiles: the computer's while the charger changes over, and back with
     * both on for a moment. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = b.gives[9] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.dark_ms = 0;
    power_set_pd(&b.p, 9, b.now);
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK(is(&b, "host"));
    t = until_pd(&b, 5000);
    CHECK(t >= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    CHECK_EQ(b.charger_mv, 9000);
    CHECK(b.out.en_host);
    run(&b, PWR_OVERLAP_MS + 2);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.dark_ms, 0);
    CHECK_EQ(b.p.gave, 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    /* (asked for what it gives, nothing happens) */
    power_set_pd(&b.p, 9, b.now);
    run(&b, 5);
    CHECK(b.out.en_pd && !b.out.en_host);
    /* ... with a computer that cannot carry them they are off meanwhile,
     * and the computer is not tried */
    b.load_mw = 2 * TILE_MW;
    run(&b, 500);
    b.on_ms[PWR_HOST] = 0;
    power_set_pd(&b.p, 15, b.now);
    step(&b);
    CHECK(!b.out.en_host && !b.out.en_pd);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    t = until_pd(&b, 5000);
    CHECK(t >= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.vin, 15000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    CHECK(is(&b, "pd"));

    /* The computer has the tiles and a charger takes them over: both on for
     * a moment, if the computer may still feed them. One that goes to sleep
     * in that moment is off at the next look ... */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.load_mw = TILE_MW;
    run(&b, 1000);
    CHECK(b.out.en_host);
    b.charger = true;
    n = until_pd(&b, 5000);
    CHECK(b.out.en_pd && b.out.en_host);
    run(&b, PWR_OVERLAP_MS / 2);
    CHECK(b.out.en_pd && b.out.en_host);
    b.suspended = true;
    step(&b);
    CHECK(b.out.en_pd && !b.out.en_host);
    /* ... and one that goes to sleep as the charger takes over gets no such
     * moment at all */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.load_mw = TILE_MW;
    run(&b, 1000);
    b.charger = true;
    run(&b, n - 1);
    CHECK(b.out.en_host && !b.out.en_pd);
    b.suspended = true;
    step(&b);
    CHECK(b.out.en_pd && !b.out.en_host);
    /* ... nor is it handed the tiles when the charger's number runs out */
    run(&b, 5000);
    b.deaf = true;
    b.on_ms[PWR_HOST] = 0;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_PD_FRESH_MS && t <= PWR_PD_FRESH_MS + 2);
    run(&b, 5000);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    CHECK(is(&b, "off"));

    /* Tiles that are off for what they drew from the charger, and the
     * charger is pulled out: they are the same tiles, and the computer gets
     * them only if it has what they drew. 6 W: 400 mA at 15 V (or 460), from
     * a charger that has 400; 1.2 A at 5 V (or 1.38). */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 400;
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.load_mw = 5 * TILE_MW;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK_EQ(b.p.fault_ma, 400);
    /* ... the computer pulled out and put in again changes nothing */
    b.host = false;
    run(&b, 100);
    CHECK(is(&b, "locked"));
    b.host = true;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_PD);
    /* ... the charger pulled out: the computer has 450 mA for them */
    b.on_ms[PWR_HOST] = 0;
    b.charger = false;
    run(&b, 20000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.p.fault_ma, 1200);
    CHECK_EQ(b.p.fault_mv, 5000);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    /* ... and gets them when it says that it has 1.5 A */
    b.cc1 = 1000;
    run(&b, PWR_CC_PD_MS + PWR_CC_STABLE_MS + 5);
    CHECK(b.out.en_host);
    run(&b, 5000);
    CHECK(b.out.en_host);
    CHECK_EQ(b.p.in.ihost_ma, 1200);
    CHECK(is(&b, "host"));

    /* With nothing else plugged in, a charger pulled out and put in again is
     * a new start: for all the hub knows it is another charger, and other
     * tiles. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 400;
    b.charger = true;
    b.load_mw = 5 * TILE_MW;
    until_pd(&b, 5000);
    until_off(&b, 5000);
    CHECK(is(&b, "locked"));
    b.charger = false;
    run(&b, 100);
    CHECK(is(&b, "off"));
    b.says_ma = 3000;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd);
}

/* Tiles that are off, a computer, and a charger that is still being asked:
 * they wait for the charger. What they draw is known only once they are on,
 * and the computer's port need not be the one to find out. */
static void charger_first(void)
{
    bench_t b;
    unsigned t;

    /* ten tiles: 2.4 A at 5 V, were the computer to try them */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    run(&b, 100);
    CHECK(is(&b, "pd wait"));
    t = 100 + until_pd(&b, 5000);
    CHECK(t >= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS && t <= 300 + PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    CHECK(!b.out.en_host);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    CHECK_EQ(b.p.tries, 0);

    /* The computer sets the hub up while the charger is asked: the same. */
    bench_init(&b, 15);
    b.host = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    run(&b, 200);
    b.configured = true;
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);

    /* A charger that gives nothing that was asked for and says nothing is
     * waited for as long as the asking takes, no longer: then the tiles are
     * the computer's. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.charger = true;
    b.load_mw = TILE_MW;
    run(&b, 3 * PWR_PD_STEP_MS - 10);
    CHECK(is(&b, "pd wait"));
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
    run(&b, 20);
    CHECK(b.out.en_host && !b.out.en_pd);
    run(&b, 20000);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK_EQ(b.on_ms[PWR_PD], 0);

    /* Tiles that are on the computer stay there while a charger is asked,
     * and go over with both on for a moment. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = TILE_MW;
    run(&b, 1000);
    CHECK(b.out.en_host);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.dark_ms = 0;
    until_pd(&b, 5000);
    CHECK(b.out.en_host);
    run(&b, 1000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.dark_ms, 0);

    /* A charger plugged in while the computer's path waits for another try
     * after a fault: the try waits for the asking as well, and no longer. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = TILE_MW;
    run(&b, 1000);
    b.shorted = true;
    until_off(&b, 1000);
    b.shorted = false;
    CHECK(is(&b, "retry"));
    b.charger = true;                           /* 5 V, silent: of no use */
    run(&b, PWR_RETRY_MS - 100);
    CHECK(!b.out.en_host);
    run(&b, 3 * PWR_PD_STEP_MS + 200);
    CHECK(b.out.en_host);
}

/* The policy with its inputs set by hand, for a rule at a time: no charger
 * here that does what it is asked, no eFuse. */
typedef struct {
    power_t p;
    power_in_t in;
    power_out_t out;
    uint32_t now;
    unsigned load_mw;
    bool aging;                 /* the PD chip does not answer: its number gets older */
} hand_t;

static void hand_init(hand_t *h, uint8_t volts, uint16_t plain_ma)
{
    memset(h, 0, sizeof *h);
    h->now = 7000;
    power_init(&h->p, volts, plain_ma, h->now);
}

static void hand_step(hand_t *h)
{
    unsigned vin = h->out.en_pd ? h->in.vpd_mv : h->out.en_host ? h->in.vhost_mv : 0;

    h->now++;
    if (h->aging && h->in.pd_offer_age_ms < 0xFFFFu)
        h->in.pd_offer_age_ms++;
    h->in.vin_mv = (uint16_t)vin;
    h->in.ipd_ma = (uint16_t)(h->out.en_pd && vin ? h->load_mw * 1000 / vin : 0);
    h->in.ihost_ma = (uint16_t)(!h->out.en_pd && vin ? h->load_mw * 1000 / vin : 0);
    power_step(&h->p, &h->in, h->now, &h->out);
}

static void hand_run(hand_t *h, unsigned ms)
{
    while (ms--)
        hand_step(h);
}

/* The charger's voltage, its PD chip's PG, and the number the chip gives
 * when asked, which is now. */
static void hand_charger(hand_t *h, unsigned mv, bool pg, unsigned ma)
{
    h->in.vpd_mv = (uint16_t)mv;
    h->in.pd_good = pg;
    h->in.pd_offer_ma = (uint16_t)ma;
    h->in.pd_offer_age_ms = 0;
}

static void offer_rules(void)
{
    hand_t h;
    unsigned mv;

    /* A number the chip gives in a charger's first moments counts once the
     * voltage has been there a while; and a supply that speaks is none for
     * the settings to vouch for meanwhile. */
    hand_init(&h, 5, 1000);
    hand_run(&h, 200);
    hand_charger(&h, 5000, false, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, PWR_PD_STABLE_MS);
    CHECK_EQ(h.p.pd_ma, 0);
    CHECK(h.p.pd_mute);
    CHECK_EQ(power_budget_ma(&h.p, PWR_PD), 0);
    CHECK(!h.out.en_pd);
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(!h.p.pd_mute);
    CHECK(h.out.en_pd);
    CHECK_EQ(h.p.pd_backs, 0);
    /* The number goes with the tiles on it: a while of quiet before one
     * counts again. A charger put in anew is a new one, though. */
    hand_run(&h, 1000);
    h.in.pd_offer_ma = 0;
    hand_step(&h);
    CHECK_EQ(h.p.pd_why, PWR_SAID_NO_MORE);
    CHECK(!h.out.en_pd);
    CHECK_EQ(h.p.pd_wait_ms, PWR_PD_QUIET_MS);
    CHECK_EQ(h.p.pd_backs, 1);
    CHECK_EQ(h.p.pd_back_why, PWR_SAID_NO_MORE);
    hand_charger(&h, 0, false, 0);
    hand_run(&h, 100);
    hand_charger(&h, 5000, false, 3000);
    hand_run(&h, PWR_PD_STABLE_MS);
    CHECK_EQ(h.p.pd_ma, 0);
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(h.out.en_pd);
    /* (the count of numbers taken back is the console's, and stays) */
    CHECK_EQ(h.p.pd_why, PWR_SAID);
    CHECK_EQ(h.p.pd_backs, 1);
    CHECK_EQ(h.p.pd_back_why, PWR_SAID_NO_MORE);

    /* How far is somewhere else: an eighth of the voltage, and a volt at the
     * least. 15 V that sags to 13.2 is 15 V still; at 12.9 it is not. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 15000, true, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, 3000);
    CHECK(h.out.en_pd);
    h.in.vpd_mv = 13200;
    hand_run(&h, 200);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(h.out.en_pd);
    h.in.vpd_mv = 15000;
    hand_run(&h, 200);
    h.in.vpd_mv = 12900;
    hand_run(&h, PWR_PD_MOVE_MS - 1);
    CHECK_EQ(h.p.pd_ma, 3000);
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 0);
    CHECK_EQ(h.p.pd_why, PWR_SAID_MOVED);
    CHECK_EQ(h.p.pd_backs, 1);
    CHECK_EQ(h.p.pd_back_why, PWR_SAID_MOVED);
    CHECK(!h.out.en_pd);
    /* (the count of these stops at the most it holds) */
    hand_run(&h, 3000);
    CHECK_EQ(h.p.pd_ma, 3000);
    h.p.pd_backs = 0xFFFF;
    h.in.vpd_mv = 15000;
    hand_run(&h, PWR_PD_MOVE_MS + 1);
    CHECK_EQ(h.p.pd_ma, 0);
    CHECK_EQ(h.p.pd_backs, 0xFFFF);
    /* ... and 5 V that sags to 4.1 under the tiles is 5 V still; at 6.2 it
     * is not. */
    hand_init(&h, 5, 0);
    hand_charger(&h, 5000, false, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, 3000);
    CHECK(h.out.en_pd);
    h.in.vpd_mv = 4100;
    hand_run(&h, 200);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(h.out.en_pd);
    CHECK_EQ(h.p.gave, 0);
    h.in.vpd_mv = 5000;
    hand_run(&h, 200);
    h.in.vpd_mv = 6200;
    hand_run(&h, PWR_PD_MOVE_MS);
    CHECK_EQ(h.p.pd_ma, 0);
    CHECK_EQ(h.p.pd_why, PWR_SAID_MOVED);

    /* A charger on its way from 5 V to 15, a third of a volt a millisecond:
     * wherever the hub catches it, the voltage its number belongs to is the
     * one it comes to rest at. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 5000, false, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, 300);
    for (mv = 5000; mv < 15000; mv += 330) {
        h.in.vpd_mv = (uint16_t)mv;
        hand_step(&h);
    }
    hand_charger(&h, 15000, true, 3000);
    hand_run(&h, 200);
    CHECK_EQ(h.p.pd_at_mv, 15000);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(h.out.en_pd);
    h.in.vpd_mv = 15400;
    hand_run(&h, 200);
    CHECK(h.out.en_pd);
    CHECK_EQ(h.p.gave, 0);

    /* The chip stops answering: its last number stands PWR_PD_FRESH_MS from
     * when it was asked, whatever the driver still holds. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 15000, true, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, 3000);
    h.aging = true;
    hand_run(&h, PWR_PD_FRESH_MS - 1);
    CHECK_EQ(h.in.pd_offer_age_ms, PWR_PD_FRESH_MS - 1);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(h.out.en_pd);
    hand_step(&h);
    CHECK_EQ(h.in.pd_offer_ma, 3000);
    CHECK_EQ(h.p.pd_ma, 0);
    CHECK_EQ(h.p.pd_why, PWR_SAID_NO_MORE);
    CHECK(!h.out.en_pd);

    /* A number the chip was asked for before the voltage had come to rest
     * does not count, though the hub hears of it later. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 5000, false, 0);
    hand_run(&h, 200);
    hand_charger(&h, 15000, true, 0);
    hand_run(&h, PWR_PD_MOVE_MS + 60);
    CHECK_EQ(since(h.now, h.p.pd_level_since), 60);
    h.in.pd_offer_ma = 3000;
    h.in.pd_offer_age_ms = 30;
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 0);
    h.in.pd_offer_age_ms = 0;
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 3000);
    /* ... nor one it was asked for before the quiet after a number taken
     * back was over. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 15000, true, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, 3000);
    h.in.pd_offer_ma = 0;
    hand_step(&h);
    CHECK_EQ(h.p.pd_why, PWR_SAID_NO_MORE);
    hand_run(&h, PWR_PD_QUIET_MS + 19);
    h.in.pd_offer_ma = 3000;
    h.in.pd_offer_age_ms = 100;
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 0);
    h.in.pd_offer_age_ms = 0;
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 3000);

    /* After a number was taken back the chip may say the old one for a
     * while yet: the lowest it says holds, as after an ask. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 15000, true, 3000);
    hand_run(&h, 3000);
    hand_charger(&h, 9000, true, 3000);
    hand_run(&h, PWR_PD_MOVE_MS);
    CHECK_EQ(h.p.pd_why, PWR_SAID_MOVED);
    CHECK_EQ(h.p.pd_ma, 0);
    hand_run(&h, PWR_PD_QUIET_MS);
    CHECK_EQ(h.p.pd_ma, 3000);
    h.in.pd_offer_ma = 2000;
    hand_run(&h, 100);
    CHECK_EQ(h.p.pd_ma, 2000);
    h.in.pd_offer_ma = 2500;
    hand_run(&h, PWR_PD_STEP_MS - PWR_PD_QUIET_MS - 100 - 1);
    CHECK_EQ(h.p.pd_ma, 2000);
    hand_step(&h);
    CHECK_EQ(h.p.pd_ma, 2500);
    /* ... and as long as the hub is still asking for one voltage after the
     * other, however long ago that was. This charger stays at 5 V. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 5000, false, 3000);
    hand_run(&h, PWR_PD_STEP_MS + 100);
    CHECK_EQ(h.out.pd_volts, 12);
    CHECK_EQ(h.p.pd_ma, 3000);
    h.in.pd_offer_ma = 2000;
    hand_run(&h, 100);
    h.in.pd_offer_ma = 3000;
    hand_run(&h, 100);
    CHECK_EQ(h.p.pd_ma, 2000);
    hand_run(&h, 3 * PWR_PD_STEP_MS);
    CHECK(h.p.pd_ready);
    CHECK_EQ(h.p.pd_ma, 3000);

    /* PG that goes while the charger changes over is part of that, and no
     * loss: it counts once it has been there with the changeover well past. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 5000, false, 0);
    h.load_mw = TILE_MW;
    hand_run(&h, 300);
    hand_charger(&h, 15000, true, 3000);
    hand_run(&h, 300);
    CHECK(h.out.en_pd);
    h.in.pd_good = false;
    hand_run(&h, 50);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK(h.out.en_pd);
    h.in.pd_good = true;
    hand_run(&h, PWR_PD_STEP_MS);
    CHECK(h.out.en_pd);
    CHECK_EQ(h.p.gave, 0);
    h.in.pd_good = false;
    hand_run(&h, PWR_PD_MOVE_MS);
    CHECK_EQ(h.p.pd_why, PWR_SAID_PG);
    CHECK_EQ(h.p.pd_backs, 1);
    CHECK_EQ(h.p.pd_back_why, PWR_SAID_PG);
    CHECK(!h.out.en_pd);
    /* ... and so after a changeover the hub asked for: PG that was there
     * before the ask says nothing about the time after it. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 15000, true, 3000);
    h.load_mw = TILE_MW;
    hand_run(&h, 3000);
    power_set_pd(&h.p, 9, h.now);
    hand_run(&h, 300);
    CHECK(!h.out.en_pd);
    hand_charger(&h, 9000, true, 3000);
    hand_run(&h, 100);
    CHECK(h.out.en_pd);
    CHECK_EQ(h.p.pd_backs, 1);
    CHECK_EQ(h.p.pd_back_why, PWR_SAID_EARLY);
    h.in.pd_good = false;
    hand_run(&h, 50);
    CHECK(h.out.en_pd);
    CHECK_EQ(h.p.pd_ma, 3000);
    CHECK_EQ(h.p.gave, 0);

    /* Tiles over what the charger has, and it takes its number back before
     * they are off for that (in a look that comes late, too): with no
     * number there is nothing to be over. They are off, and it is the
     * charger's doing, not theirs. */
    hand_init(&h, 15, 0);
    hand_charger(&h, 15000, true, 400);
    h.load_mw = TILE_MW;
    hand_run(&h, 3000);
    CHECK(h.out.en_pd);
    h.load_mw = 5 * TILE_MW;
    hand_run(&h, PWR_BUDGET_MS - 10);
    CHECK(h.out.en_pd);
    CHECK(power_counting(&h.p));
    h.in.pd_offer_ma = 0;
    h.now += 19;
    hand_step(&h);
    CHECK(!h.out.en_pd);
    CHECK_EQ(h.p.fault, PWR_OK);
    CHECK(strcmp(power_state_name(&h.p), "off") == 0);
}

/* A supply on the charger's socket that stays at 5 V and says nothing may be
 * anything, a computer's port too. */
static void budget_plain(void)
{
    bench_t b;
    unsigned t;

    bench_init(&b, 15);
    power_set_plain(&b.p, 500);
    b.charger = true;
    b.load_mw = TILE_MW;
    until_pd(&b, 10000);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 500);

    b.load_mw = 2 * TILE_MW;                    /* 480 mA, or 552 */
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK_EQ(b.p.fault_budget_ma, 500);

    /* the settings know better: on again without another word */
    power_set_plain(&b.p, 551);
    run(&b, 5);
    CHECK(is(&b, "locked"));
    power_set_plain(&b.p, 552);
    run(&b, 5);
    CHECK(b.out.en_pd);
    power_set_plain(&b.p, 2000);
    b.load_mw = 6 * TILE_MW;                    /* 1.44 A, or 1.66 */
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.fault_budget_ma, 500);         /* the last fault is still the old one */
    power_set_plain(&b.p, 1655);
    run(&b, PWR_BUDGET_MS + 5);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_budget_ma, 1655);

    /* a 5 V supply that does say what it has: that counts, not the setting */
    bench_init(&b, 5);
    power_set_plain(&b.p, 2000);
    b.says_ma = 900;
    b.says_after = 400;
    b.charger = true;
    b.load_mw = 3 * TILE_MW;                    /* 720 mA, or 828 */
    until_pd(&b, 5000);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 900);
    b.load_mw = 4 * TILE_MW;
    run(&b, PWR_BUDGET_MS + 5);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_budget_ma, 900);

    /* It said nothing through all the asking, was used as a plain supply,
     * found too small for two tiles, and then says it has 3 A. */
    bench_init(&b, 15);
    power_set_plain(&b.p, 500);
    b.says_ma = 3000;
    b.says_after = 2000;                        /* after the last thing asked, at 3 s */
    b.charger = true;
    b.load_mw = 2 * TILE_MW;
    t = until_pd(&b, 10000);
    CHECK(t >= 3 * PWR_PD_STEP_MS && t <= 3 * PWR_PD_STEP_MS + 5);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);    /* from the first moment */
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_budget_ma, 500);
    run(&b, 500);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 3000);
    run(&b, 20000);
    CHECK(b.out.en_pd);

    /* The same supply with settings that say nothing: not used until it
     * says what it has. */
    bench_init(&b, 15);
    b.says_ma = 3000;
    b.says_after = 2000;
    b.charger = true;
    b.load_mw = 2 * TILE_MW;
    t = until_pd(&b, 10000);
    CHECK(t >= 2 * PWR_PD_STEP_MS + 2000 && t <= 2 * PWR_PD_STEP_MS + 2000 + 5);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* Off at 5 V for 480 mA, and then the charger is asked for 15 V and
     * gives it: the same 2.4 W are 160 mA there, which may be 184. */
    bench_init(&b, 5);
    power_set_plain(&b.p, 500);
    b.gives[15] = true;
    b.charger = true;
    b.load_mw = 2 * TILE_MW;
    run(&b, 5000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_mv, 5000);
    b.says_ma = 183;
    b.says_after = 100;
    power_set_pd(&b.p, 15, b.now);
    run(&b, 3000);
    CHECK_EQ(b.charger_mv, 15000);
    CHECK(is(&b, "locked"));
    b.says_ma = 184;
    run(&b, 5);
    CHECK(b.out.en_pd);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.in.ipd_ma, 160);
}

/* The computer was too little, and a charger comes. */
static void budget_charger_comes(void)
{
    bench_t b;
    unsigned t;

    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = 2 * TILE_MW;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);

    /* there, but not ready: nothing yet */
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    run(&b, 300);
    CHECK(is(&b, "locked"));
    t = until_pd(&b, 5000);
    CHECK(t <= PWR_PD_MOVE_MS + PWR_PD_STABLE_MS + 5);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.vin, 15000);

    /* It goes. The computer is as little as it was, and what the tiles draw
     * is known by now: it is not tried again. */
    b.charger = false;
    b.on_ms[PWR_HOST] = 0;
    step(&b);
    CHECK(!b.out.en_host && !b.out.en_pd);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.p.fault_ma, 480);
    CHECK_EQ(b.p.fault_mv, 5000);
    CHECK_EQ(b.p.fault_budget_ma, 450);
    run(&b, PWR_BUDGET_MS + 5);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.on_ms[PWR_HOST], 0);

    /* a 5 V supply of which nothing is known comes instead: nothing */
    b.gives[15] = false;
    b.says_ma = 0;
    b.charger = true;
    b.on_ms[PWR_HOST] = b.on_ms[PWR_PD] = 0;
    run(&b, 30000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD], 0);

    /* ... one the settings vouch for, and it is too little too: what the
     * tiles drew is known, 480 mA or 552, and it is not tried either */
    power_set_plain(&b.p, 500);
    run(&b, 30000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD], 0);
    power_set_plain(&b.p, 551);
    run(&b, 100);
    CHECK(is(&b, "locked"));
    /* ... and one that has enough gets them, whenever that shows */
    power_set_plain(&b.p, 552);
    run(&b, 5);
    CHECK(b.out.en_pd);
    run(&b, 30000);
    CHECK(b.out.en_pd && !b.out.en_host);

    /* What the tiles drew is watts: the computer's 480 mA at 5 V are 160 at
     * 15 V (or 184), and a charger that has 300 mA there has enough ... */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = 2 * TILE_MW;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_ma, 480);
    b.gives[15] = true;
    b.says_ma = 300;
    b.charger = true;
    t = until_pd(&b, 5000);
    CHECK(t < 500);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.p.in.ipd_ma, 160);
    /* ... and one that has 150 has not */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = 2 * TILE_MW;
    run(&b, 1000);
    b.gives[15] = true;
    b.says_ma = 150;
    b.charger = true;
    run(&b, 20000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.on_ms[PWR_PD], 0);

    /* Tiles on a computer that has 1.5 A, and a charger with 1 A at 5 V
     * waits to take them over. What they draw is the most of late: it gets
     * them when they have been under what it has for two whiles, not at the
     * first look that finds them so. */
    bench_init(&b, 5);
    b.host = b.configured = true;
    b.cc1 = 1000;
    b.load_mw = TILE_MW;
    run(&b, 1000);
    b.load_mw = 5 * TILE_MW;
    run(&b, 1000);
    CHECK(b.out.en_host);
    b.says_ma = 1000;
    b.charger = true;
    run(&b, 1000);
    CHECK(b.out.en_host && !b.out.en_pd);
    CHECK(b.p.kept);
    for (t = 0; t < 2 * PWR_LOAD_MS && b.p.load_at != b.now; t++)
        step(&b);
    CHECK_EQ(b.p.load_at, b.now);
    b.load_mw = TILE_MW;
    b.dark_ms = 0;
    t = until_pd(&b, 5000);
    CHECK(t >= 2 * PWR_LOAD_MS - 1 && t <= 2 * PWR_LOAD_MS + 1);
    CHECK(!b.p.kept);
    run(&b, PWR_OVERLAP_MS + 2);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.dark_ms, 0);
}

/* A supply that cannot carry the tiles and has no way of saying so goes
 * away under them and comes back when they are off. Three rounds of that
 * are enough. */
static void gave_way(void)
{
    bench_t b;

    /* a 5 V supply the settings call strong */
    bench_init(&b, 5);
    power_set_plain(&b.p, 3000);
    b.charger = true;
    b.folds_ma = 700;
    b.folds_ms = 400;
    b.load_mw = 4 * TILE_MW;                    /* 960 mA */
    run(&b, 2 * (PWR_PD_STEP_MS + 400) + 200);
    CHECK_EQ(b.folds, 2);
    CHECK_EQ(b.p.gave, 2);
    CHECK(is(&b, "pd wait"));
    run(&b, 30000);
    CHECK_EQ(b.folds, 3);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_GAVE);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK_EQ(b.p.gave, 3);
    CHECK_EQ(b.charger_mv, 5000);               /* it is there, and is left alone */
    CHECK(!b.out.en_pd);

    /* the console may try again: three more */
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    CHECK_EQ(b.p.gave, 0);
    run(&b, 30000);
    CHECK_EQ(b.folds, 6);
    CHECK(is(&b, "locked"));
    /* ... and with tiles it can carry it stays on, and all is forgotten */
    b.load_mw = 2 * TILE_MW;
    power_command(&b.p, PWR_CMD_RETRY, b.now);
    run(&b, 30000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.folds, 6);
    CHECK_EQ(b.p.gave, 0);

    /* two rounds (the first at once: it is on), ten good seconds, two more:
     * not three in a row */
    b.load_mw = 4 * TILE_MW;
    run(&b, PWR_PD_STEP_MS + 2 * 400 + 100);
    CHECK_EQ(b.folds, 8);
    CHECK_EQ(b.p.gave, 2);
    b.load_mw = 2 * TILE_MW;
    run(&b, PWR_PD_STEP_MS + PWR_HEALTHY_MS - 300);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.gave, 2);
    run(&b, 300);
    CHECK_EQ(b.p.gave, 0);
    b.load_mw = 4 * TILE_MW;
    run(&b, PWR_PD_STEP_MS + 2 * 400 + 100);
    CHECK_EQ(b.folds, 10);
    CHECK_EQ(b.p.gave, 2);
    CHECK(!is(&b, "locked"));
    /* `power auto` forgets too */
    power_command(&b.p, PWR_CMD_AUTO, b.now);
    CHECK_EQ(b.p.gave, 0);

    /* locked, and the plug pulled: a new start */
    run(&b, 30000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.folds, 13);
    b.charger = false;
    run(&b, 10);
    CHECK(is(&b, "off"));
    CHECK_EQ(b.p.gave, 0);

    /* A plug pulled under the load and pushed back in is no supply giving
     * way, if it takes a while ... */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 3000;
    b.charger = true;
    b.load_mw = 4 * TILE_MW;
    until_pd(&b, 5000);
    for (int i = 0; i < 5; i++) {
        run(&b, 1000);
        b.charger = false;
        run(&b, PWR_BACK_MS - 5);
        CHECK_EQ(b.p.gone_path, PWR_PD);
        run(&b, 10);
        CHECK_EQ(b.p.gone_path, PWR_NONE);
        b.charger = true;
        until_pd(&b, 5000);
        CHECK(b.out.en_pd);
        CHECK_EQ(b.p.gave, 0);
    }
    /* ... and a quick hand is counted, and forgiven after ten seconds */
    for (int i = 0; i < 2; i++) {
        run(&b, 1000);
        b.charger = false;
        run(&b, PWR_BACK_MS - 5);
        b.charger = true;
        until_pd(&b, 5000);
        CHECK(b.out.en_pd);
        CHECK_EQ(b.p.gave, i + 1);
    }
    run(&b, PWR_HEALTHY_MS + 5);
    CHECK_EQ(b.p.gave, 0);
    CHECK_EQ(b.p.fault, PWR_OK);
    /* ... or at once, when the plug then stays out */
    for (int i = 0; i < 2; i++) {
        run(&b, 1000);
        b.charger = false;
        run(&b, PWR_BACK_MS - 5);
        b.charger = true;
        until_pd(&b, 5000);
    }
    CHECK_EQ(b.p.gave, 2);
    run(&b, 1000);
    b.charger = false;
    run(&b, PWR_BACK_MS - 5);
    CHECK_EQ(b.p.gave, 2);
    run(&b, 10);
    CHECK_EQ(b.p.gave, 0);
    b.charger = true;
    until_pd(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.gave, 0);

    /* An input that is not the one feeding the tiles may come and go. */
    b.host = b.configured = true;
    for (int i = 0; i < 6; i++) {
        run(&b, 300);
        b.host = !b.host;
    }
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.gave, 0);

    /* The computer's port sags under the tiles and the hub lives through it:
     * the same count. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.load_mw = TILE_MW;
    for (int i = 0; i < 3; i++) {
        run(&b, 500);
        CHECK(b.out.en_host);
        b.host = false;
        run(&b, 30);
        b.host = true;
    }
    run(&b, 5000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_GAVE);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK(!b.out.en_host);

    /* The computer has sagged twice, and sags again in the moment a charger
     * takes over. The charger feeds the tiles then, and what the computer
     * does is of no matter. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 3000;
    b.load_mw = TILE_MW;
    for (int i = 0; i < 2; i++) {
        run(&b, 500);
        b.host = false;
        run(&b, 30);
        b.host = true;
    }
    run(&b, 500);
    CHECK_EQ(b.p.gave, 2);
    b.charger = true;
    run(&b, 340);
    CHECK(b.out.en_host && !b.out.en_pd);
    b.host = false;
    run(&b, 30);
    CHECK(b.out.en_pd);
    b.host = true;
    run(&b, 5000);
    CHECK(is(&b, "pd"));
    CHECK_EQ(b.vin, 15000);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* The computer carries a tile; a supply is plugged in that cannot,
     * though the settings say it can. The computer takes over each time,
     * three times, and then it is off: the supply has to go. */
    bench_init(&b, 15);
    power_set_plain(&b.p, 500);
    b.host = b.configured = true;
    b.load_mw = TILE_MW;                        /* 240 mA */
    run(&b, 1000);
    b.charger = true;
    b.folds_ma = 100;
    b.folds_ms = 400;
    run(&b, 3 * PWR_PD_STEP_MS + 100);
    CHECK_EQ(b.folds, 1);
    CHECK(b.out.en_host);                       /* meanwhile */
    run(&b, 60000);
    CHECK_EQ(b.folds, 3);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_GAVE);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK(!b.out.en_host && !b.out.en_pd);
    b.charger = false;
    run(&b, 10);
    CHECK(b.out.en_host);
    run(&b, 20000);
    CHECK(b.out.en_host);
    /* ... and a fault on the computer's path in the moment the charger is
     * back for the third time changes nothing of that */
    for (unsigned k = 4; k <= 14; k++) {
        bench_init(&b, 15);
        power_set_plain(&b.p, 500);
        b.host = b.configured = true;
        b.load_mw = TILE_MW;
        run(&b, 1000);
        b.charger = true;
        b.folds_ma = 100;
        b.folds_ms = 400;
        for (int i = 0; i < 60000 && b.folds < 3; i++)
            step(&b);
        CHECK_EQ(b.folds, 3);
        CHECK(b.out.en_host);
        for (int i = 0; i < 1000 && b.now + k != b.folded_until; i++)
            step(&b);
        CHECK_EQ(b.now + k, b.folded_until);
        b.shorted = true;
        run(&b, 30);
        b.shorted = false;
        CHECK(is(&b, "locked"));
        CHECK_EQ(b.p.fault, PWR_FAULT_GAVE);
        CHECK_EQ(b.p.fault_path, PWR_PD);
        run(&b, 5000);
        CHECK(is(&b, "locked"));
        CHECK(!b.out.en_host && !b.out.en_pd);
    }

    /* The computer is too little for two tiles; the charger, which lifts
     * that, cannot carry them either. No going round for ever. */
    bench_init(&b, 5);
    power_set_plain(&b.p, 3000);
    b.host = b.configured = true;
    b.load_mw = 2 * TILE_MW;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    b.charger = true;
    b.folds_ma = 300;
    b.folds_ms = 2000;
    b.on_ms[PWR_HOST] = 0;
    run(&b, 60000);
    CHECK_EQ(b.folds, 3);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_GAVE);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK(b.on_ms[PWR_HOST] <= 3 * (PWR_GRACE_MS + PWR_BUDGET_MS + 5));
    b.on_ms[PWR_HOST] = b.on_ms[PWR_PD] = 0;
    run(&b, 60000);
    CHECK_EQ(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD], 0);

    /* `power off` in the middle of it: nothing is locked behind its back */
    bench_init(&b, 5);
    power_set_plain(&b.p, 3000);
    b.charger = true;
    b.folds_ma = 700;
    b.folds_ms = 400;
    b.load_mw = 4 * TILE_MW;
    run(&b, 2 * (PWR_PD_STEP_MS + 400) + 200);
    CHECK_EQ(b.p.gave, 2);
    run(&b, PWR_PD_STEP_MS);
    CHECK_EQ(b.folds, 3);
    CHECK_EQ(b.charger_mv, 0);                  /* away for the third time */
    power_command(&b.p, PWR_CMD_OFF, b.now);
    run(&b, 5000);
    CHECK_EQ(b.charger_mv, 5000);
    CHECK(is(&b, "manual off"));
    CHECK_EQ(b.p.fault, PWR_OK);
    power_command(&b.p, PWR_CMD_AUTO, b.now);
    run(&b, PWR_PD_STEP_MS - 100);
    CHECK(!is(&b, "locked"));
}

static void console_commands(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.host = b.configured = true;
    run(&b, 100);
    CHECK(b.out.en_host);
    power_command(&b.p, PWR_CMD_OFF, b.now);
    run(&b, 5000);
    CHECK(!b.out.en_host && !b.out.en_pd);
    CHECK(strcmp(power_state_name(&b.p), "manual off") == 0);
    power_command(&b.p, PWR_CMD_RETRY, b.now);  /* retry is not "on" */
    run(&b, 100);
    CHECK(!b.out.en_host);
    power_command(&b.p, PWR_CMD_AUTO, b.now);
    run(&b, 5);
    CHECK(b.out.en_host);
}

/* ---- the CH224A ---- */

typedef struct {
    bool powered;
    uint8_t addr;
    uint8_t status, amps;
    uint8_t volts_code;         /* what was last written, 0xFF: nothing */
    unsigned transfers, while_off;
    unsigned writes;            /* times the voltage was written */
    bool deaf;                  /* it answers nothing */
    bool no_write;              /* it does not take the voltage */
    unsigned fail_status, fail_amps;    /* so many of the next reads of each fail */
    uint32_t last_at, min_gap;
    uint32_t *now;
} chip_t;

static bool chip_xfer(void *ctx, uint8_t addr, const uint8_t *w, size_t wn, uint8_t *r, size_t rn)
{
    chip_t *c = ctx;

    if (c->transfers && since(*c->now, c->last_at) < c->min_gap)
        c->min_gap = since(*c->now, c->last_at);
    c->last_at = *c->now;
    c->transfers++;
    if (!c->powered) {
        c->while_off++;
        return false;
    }
    if (addr != c->addr || wn < 1 || c->deaf)
        return false;
    if (w[0] == CH224_REG_VOLTS && wn == 2 && rn == 0) {
        if (c->no_write)
            return false;
        c->volts_code = w[1];
        c->writes++;
        return true;
    }
    if (wn == 1 && rn == 1 && w[0] == CH224_REG_STATUS) {
        if (c->fail_status) {
            c->fail_status--;
            return false;
        }
        r[0] = c->status;
        return true;
    }
    if (wn == 1 && rn == 1 && w[0] == CH224_REG_AMPS) {
        if (c->fail_amps) {
            c->fail_amps--;
            return false;
        }
        r[0] = c->amps;
        return true;
    }
    return false;
}

static unsigned chip_dumb;      /* after chip_run: for how long, at the end, the status was 0 */

/* So many milliseconds of polling; how long ago, at the end, the hub's
 * record of the charger's offer last differed from `ma`. */
static unsigned chip_run(ch224_t *c, uint32_t *now, uint8_t volts, unsigned ms, uint16_t ma)
{
    unsigned same = 0;

    chip_dumb = 0;
    while (ms--) {
        ch224_poll(c, true, volts, ++*now);
        same = c->max_ma == ma ? same + 1 : 0;
        chip_dumb = c->status == 0 ? chip_dumb + 1 : 0;
    }
    return same;
}

static void ch224(void)
{
    for (uint8_t addr = CH224_ADDR_A; addr <= CH224_ADDR_B; addr++) {
        uint32_t now = 100;
        chip_t chip = { .addr = addr, .status = CH224_ST_PD, .amps = 60, .volts_code = 0xFF,
                        .min_gap = 1000000, .now = &now };
        ch224_t c;

        ch224_init(&c, chip_xfer, &chip, now);

        /* no charger: not a single transfer */
        for (int i = 0; i < 3000; i++)
            ch224_poll(&c, false, 15, ++now);
        CHECK_EQ(chip.transfers, 0);

        /* charger in: found, told the voltage, read */
        chip.powered = true;
        for (int i = 0; i < 1000; i++)
            ch224_poll(&c, true, 15, ++now);
        CHECK_EQ(c.addr, addr);
        CHECK_EQ(chip.volts_code, 3);
        CHECK_EQ(c.asked, 15);
        CHECK_EQ(c.status, CH224_ST_PD);
        CHECK_EQ(c.max_ma, 3000);
        CHECK(chip.transfers <= 11);
        CHECK(chip.min_gap >= CH224_PERIOD_MS);

        /* another voltage: written once */
        unsigned before = chip.transfers;
        for (int i = 0; i < 1000; i++)
            ch224_poll(&c, true, 9, ++now);
        CHECK_EQ(chip.volts_code, 1);
        CHECK(chip.transfers - before <= 11);

        /* charger out and in again: the chip forgot, so it is told again */
        chip.powered = false;
        ch224_poll(&c, false, 9, ++now);
        chip.volts_code = 0xFF;
        CHECK_EQ(c.addr, 0);
        CHECK_EQ(c.max_ma, 0);
        chip.powered = true;
        unsigned at = chip.transfers;
        for (unsigned i = 0; i < CH224_START_MS - 1; i++)
            ch224_poll(&c, true, 9, ++now);
        CHECK_EQ(chip.transfers, at);           /* it gets time to wake up */
        for (int i = 0; i < 1000; i++)
            ch224_poll(&c, true, 9, ++now);
        CHECK_EQ(chip.volts_code, 1);
        CHECK_EQ(chip.while_off, 0);

        /* no PD: the current register is left alone */
        chip.status = CH224_ST_BC;
        chip.amps = 10;
        for (int i = 0; i < 1000; i++)
            ch224_poll(&c, true, 9, ++now);
        CHECK_EQ(c.status, CH224_ST_BC);
        CHECK_EQ(c.max_ma, 0);
    }

    CHECK_EQ(ch224_code(5), 0);
    CHECK_EQ(ch224_code(9), 1);
    CHECK_EQ(ch224_code(12), 2);
    CHECK_EQ(ch224_code(15), 3);
    CHECK_EQ(ch224_code(20), 4);
    CHECK_EQ(ch224_code(13), 0xFF);
}

/* A chip that never answers costs a transfer every period and nothing else. */
/* What the chip said counts for as long as it keeps saying it. A charger's
 * offer that was read once and never again is not an offer. */
static void ch224_stale(void)
{
    uint32_t now = 100;
    chip_t chip = { .addr = CH224_ADDR_A, .status = CH224_ST_PD, .amps = 60, .volts_code = 0xFF,
                    .powered = true, .min_gap = 1000000, .now = &now };
    ch224_t c;
    unsigned same;

    ch224_init(&c, chip_xfer, &chip, now);
    for (int i = 0; i < 3000; i++)              /* the charger is plugged in later */
        ch224_poll(&c, false, 15, ++now);
    while (c.addr == 0 && now < 10000)
        ch224_poll(&c, true, 15, ++now);
    for (int i = 0; i < 1000; i++) {            /* found: its status is known from then on */
        CHECK_EQ(c.status, CH224_ST_PD);
        ch224_poll(&c, true, 15, ++now);
    }
    CHECK_EQ(c.max_ma, 3000);
    CHECK_EQ(c.status, CH224_ST_PD);
    CHECK_EQ(chip.writes, 1);

    /* one read that fails, of either register, is nothing */
    for (int i = 0; i < 20; i++) {
        chip.fail_status = i & 1;
        chip.fail_amps = !(i & 1);
        same = chip_run(&c, &now, 15, 400, 3000);
        CHECK_EQ(same, 400);
        CHECK_EQ(c.status, CH224_ST_PD);
    }
    CHECK_EQ(c.errors, 20);
    CHECK_EQ(chip.writes, 1);                   /* and the voltage is not said again for it */

    /* the chip answers no more: what it said is void soon, and stays so */
    chip.deaf = true;
    same = chip_run(&c, &now, 15, 2000, 0);
    CHECK(same >= 2000 - CH224_FRESH_MS - CH224_PERIOD_MS);
    CHECK(same <= 2000 - CH224_FRESH_MS + 2 * CH224_PERIOD_MS);
    CHECK(chip_dumb >= 2000 - CH224_FRESH_MS - CH224_PERIOD_MS);
    CHECK(chip_dumb <= 2000 - CH224_FRESH_MS + 2 * CH224_PERIOD_MS);
    CHECK_EQ(c.max_ma, 0);
    CHECK_EQ(c.addr, CH224_ADDR_A);             /* it is not looked for again: it is there */
    same = chip_run(&c, &now, 15, 20000, 0);
    CHECK_EQ(same, 20000);
    CHECK_EQ(chip.writes, 1);
    CHECK(chip.min_gap >= CH224_PERIOD_MS);

    /* It answers again. It may have started afresh meanwhile, with its
     * resistor's voltage: it is told the voltage again, once, and what it
     * says counts again. */
    chip.deaf = false;
    chip.amps = 40;
    chip.volts_code = 0xFF;
    chip_run(&c, &now, 15, 1000, 0);
    CHECK_EQ(chip.volts_code, 3);
    CHECK_EQ(chip.writes, 2);
    CHECK_EQ(c.status, CH224_ST_PD);
    CHECK_EQ(c.max_ma, 2000);
    chip_run(&c, &now, 15, 20000, 0);
    CHECK_EQ(chip.writes, 2);
    CHECK_EQ(c.max_ma, 2000);

    /* Only the offer cannot be read: the offer is void, the rest is not. */
    chip.fail_amps = 1000;
    same = chip_run(&c, &now, 15, 2000, 0);
    CHECK(same >= 2000 - CH224_FRESH_MS - CH224_PERIOD_MS);
    CHECK(same <= 2000 - CH224_FRESH_MS + 2 * CH224_PERIOD_MS);
    CHECK_EQ(c.status, CH224_ST_PD);
    CHECK_EQ(c.max_ma, 0);
    CHECK_EQ(chip.writes, 2);
    chip.fail_amps = 0;
    chip_run(&c, &now, 15, 400, 0);
    CHECK_EQ(c.max_ma, 2000);

    /* Only the status cannot be read: nothing is known, the offer neither
     * (it means something only under PD). */
    chip.fail_status = 1000;
    same = chip_run(&c, &now, 15, 2000, 0);
    CHECK(chip_dumb >= 2000 - CH224_FRESH_MS - CH224_PERIOD_MS);
    CHECK(same >= 2000 - CH224_FRESH_MS - CH224_PERIOD_MS);     /* both at once */
    chip.fail_status = 0;
    chip_run(&c, &now, 15, 1000, 0);
    CHECK_EQ(c.status, CH224_ST_PD);
    CHECK_EQ(c.max_ma, 2000);
    CHECK_EQ(chip.writes, 3);                   /* silence is silence: told again */

    /* Another voltage is asked for: the offer on record stays while the
     * chip keeps saying one (whose it is, is for power.c to mind), ... */
    same = chip_run(&c, &now, 9, 3000, 2000);
    CHECK_EQ(same, 3000);
    CHECK_EQ(chip.volts_code, 1);
    CHECK_EQ(chip.writes, 4);
    /* ... and a chip that does not take the voltage is asked again and
     * again, with nothing read in between: void, then */
    chip.no_write = true;
    chip_run(&c, &now, 12, 2000, 0);
    CHECK_EQ(c.asked, 9);
    CHECK_EQ(c.status, 0);
    CHECK_EQ(c.max_ma, 0);
    chip.no_write = false;
    chip_run(&c, &now, 12, 1000, 0);
    CHECK_EQ(c.asked, 12);
    CHECK_EQ(chip.volts_code, 2);
    CHECK_EQ(c.status, CH224_ST_PD);
    CHECK_EQ(c.max_ma, 2000);
    CHECK(chip.min_gap >= CH224_PERIOD_MS);

    /* The charger and the chip agree no more: the offer goes with the
     * agreement, at the next look. */
    chip.status = CH224_ST_BC;
    same = chip_run(&c, &now, 12, 1000, 0);
    CHECK(same >= 1000 - 2 * CH224_PERIOD_MS);
    CHECK_EQ(c.status, CH224_ST_BC);
}

/* How old the hub's record of the number is: the policy counts a number
 * only if the chip was asked for it with the voltage at rest (power.c). */
static void ch224_age(void)
{
    uint32_t now = 100;
    chip_t chip = { .addr = CH224_ADDR_A, .status = CH224_ST_PD, .amps = 60, .volts_code = 0xFF,
                    .powered = true, .min_gap = 1000000, .now = &now };
    ch224_t c;
    unsigned most = 0, reads = 0;

    ch224_init(&c, chip_xfer, &chip, now);
    chip_run(&c, &now, 15, 1000, 3000);
    CHECK_EQ(c.max_ma, 3000);

    /* asked every other period: 0 at that moment, and never older */
    for (int i = 0; i < 1000; i++) {
        ch224_poll(&c, true, 15, ++now);
        unsigned age = ch224_offer_age_ms(&c, now);
        most = age > most ? age : most;
        reads += age == 0;
    }
    CHECK_EQ(most, 2 * CH224_PERIOD_MS - 1);
    CHECK_EQ(reads, 5);

    /* another number: the hub has it from the moment the age says */
    chip.amps = 40;
    while (c.max_ma != 2000 && now < 10000)
        ch224_poll(&c, true, 15, ++now);
    CHECK_EQ(c.max_ma, 2000);
    CHECK_EQ(ch224_offer_age_ms(&c, now), 0);

    /* a read that fails, and the status read in between, make it no younger */
    chip.fail_amps = 1;
    most = 0;
    for (int i = 0; i < 4 * (int)CH224_PERIOD_MS - 1; i++) {
        ch224_poll(&c, true, 15, ++now);
        unsigned age = ch224_offer_age_ms(&c, now);
        CHECK_EQ(age, (unsigned)i + 1);
        CHECK_EQ(c.max_ma, 2000);
    }
    ch224_poll(&c, true, 15, ++now);
    CHECK_EQ(ch224_offer_age_ms(&c, now), 0);

    /* a chip gone quiet: the age counts on, as far as it can say */
    chip.deaf = true;
    for (int i = 0; i < 70000; i++)
        ch224_poll(&c, true, 15, ++now);
    CHECK_EQ(c.max_ma, 0);
    CHECK_EQ(ch224_offer_age_ms(&c, now), 0xFFFF);
}

static void ch224_missing(void)
{
    uint32_t now = 0;
    chip_t chip = { .addr = 0x55, .powered = true, .min_gap = 1000000, .now = &now };
    ch224_t c;

    ch224_init(&c, chip_xfer, &chip, now);
    for (int i = 0; i < 5000; i++)
        ch224_poll(&c, true, 15, ++now);
    CHECK_EQ(c.addr, 0);
    CHECK(chip.transfers >= 45 && chip.transfers <= 50);
    CHECK(chip.min_gap >= CH224_PERIOD_MS);
}

int main(void)
{
    RUN(nothing_plugged);
    RUN(charger_15v);
    RUN(charger_lower);
    RUN(charger_stuck_at_5v);
    RUN(charger_unknown);
    RUN(charger_too_high);
    RUN(computer_only);
    RUN(suspend);
    RUN(fault_and_retry);
    RUN(fault_on_computer);
    RUN(reverse_blocking);
    RUN(budget_computer);
    RUN(budget_charger);
    RUN(charger_mute);
    RUN(charger_moves);
    RUN(charger_first);
    RUN(offer_rules);
    RUN(budget_plain);
    RUN(budget_charger_comes);
    RUN(gave_way);
    RUN(console_commands);
    RUN(ch224);
    RUN(ch224_stale);
    RUN(ch224_age);
    RUN(ch224_missing);
    return T_DONE();
}
