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
    in.pd_good = b->charger_mv > 5000;
    if (charger && b->told && b->says_ma && since(b->now, b->told_at) >= b->says_after)
        in.pd_offer_ma = (uint16_t)b->says_ma;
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
    unsigned t = 100 + until_pd(&b, 5000);
    CHECK(t >= 300 + PWR_PD_STABLE_MS && t <= 300 + PWR_PD_STABLE_MS + 5);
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

    /* One that raises its voltage and does not say what it has gets the
     * time to say it, and is taken without. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.charger = true;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 5);
    CHECK(PWR_PD_WORD_MS < PWR_PD_STEP_MS);     /* or it would be asked for less first */
    CHECK_EQ(b.nasks, 1);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK(power_pd_usable(&b.p));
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
    CHECK(t >= 2 * PWR_PD_STEP_MS + 300 && t <= 2 * PWR_PD_STEP_MS + 300 + PWR_PD_STABLE_MS + 5);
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
    b.charger = true;
    until_pd(&b, 10000);
    CHECK_EQ(b.nasks, 2);
    run(&b, 100);
    CHECK_EQ(b.vin, 12000);

    /* settings that want 9 V do not ask for more */
    bench_init(&b, 9);
    b.gives[15] = b.gives[12] = b.gives[9] = true;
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
    /* ... and no more when they say nothing again: the computer's then,
     * who has too little */
    power_set_plain(&b.p, 0);
    run(&b, 5);
    CHECK(b.out.en_pd && b.out.en_host);        /* both, while the one takes over */
    run(&b, PWR_OVERLAP_MS);
    CHECK(!b.out.en_pd && b.out.en_host);
    run(&b, PWR_BUDGET_MS + 5);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);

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
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 100);
    CHECK(b.out.en_pd);
    b.charger_mv = 20000;
    run(&b, 50);
    CHECK(!b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.p.tries, 0);
    b.charger_mv = 15000;
    run(&b, 50);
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
    b.charger = true;
    b.shorted = true;
    run(&b, 20000);
    CHECK(strcmp(power_state_name(&b.p), "locked") == 0);
    CHECK(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD] <= 4 * 60);
}

/* A charger stepping down under a light load: the output stays above the
 * input for a while and the eFuse flags that. Not a fault. */
static void reverse_blocking(void)
{
    bench_t b;

    bench_init(&b, 15);
    b.gives[15] = b.gives[9] = true;
    b.charger = true;
    until_pd(&b, 5000);
    run(&b, 500);

    b.held_mv = 15000;
    power_set_pd(&b.p, 9, b.now);
    run(&b, 2000);
    CHECK_EQ(b.charger_mv, 9000);
    CHECK(b.out.en_pd);                         /* through the change and the flag */
    CHECK_EQ(b.p.tries, 0);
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

    /* Each path's time is its own. Three tiles are more than this charger's
     * 200 mA for 30 ms; then one goes, the charger is pulled, and the two
     * that stay are too much for the computer: for its 40 ms, not for 10. */
    bench_init(&b, 15);
    b.host = b.configured = true;
    b.gives[15] = true;
    b.says_ma = 200;
    b.charger = true;
    b.load_mw = 2 * TILE_MW;                    /* 160 mA at 15 V, or 184 */
    until_pd(&b, 5000);
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    b.load_mw = 3 * TILE_MW;
    run(&b, PWR_BUDGET_MS - 10);
    CHECK(b.out.en_pd);
    b.load_mw = 2 * TILE_MW;
    b.charger = false;
    b.on_ms[PWR_HOST] = 0;
    run(&b, 1000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK(b.on_ms[PWR_HOST] >= PWR_BUDGET_MS && b.on_ms[PWR_HOST] <= PWR_BUDGET_MS + 2);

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

    /* the hub looks less often than every millisecond for once: the time
     * between two looks counts, up to 5 ms of it */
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
    CHECK_EQ(until_off(&b, 500), PWR_BUDGET_MS / PWR_STEP_MAX_MS);
    b.stride = 0;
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
    CHECK(t >= PWR_CC_PD_MS + PWR_BUDGET_MS && t <= PWR_CC_PD_MS + PWR_BUDGET_MS + 2);
    CHECK(t < 60);                              /* what Type-C gives a sink for it */
    CHECK_EQ(b.p.fault_budget_ma, 450);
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

    /* a charger that says it late: the tiles are on by then, and go off */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.says_after = 2000;
    b.charger = true;
    b.load_mw = 11 * TILE_MW;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 5);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    t += until_off(&b, 5000);
    CHECK(t >= 2000 + PWR_BUDGET_MS && t <= 2000 + PWR_BUDGET_MS + 5);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);

    /* one that raises its voltage and never says a number is a charger all
     * the same, and looks after itself: the eFuse's limit is all there is */
    bench_init(&b, 15);
    b.gives[12] = true;
    b.charger = true;
    b.load_mw = 16 * TILE_MW;                   /* 1.6 A at 12 V */
    until_pd(&b, 5000);
    run(&b, 20000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.vin, 12000);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    CHECK_EQ(b.p.fault, PWR_OK);

    /* For a while after another voltage was asked for, the number it says
     * may be the old voltage's or the new one's: the tiles are held to the
     * lowest it says in that time, which is never more than either. Up from
     * 9 V, where this charger has 2 A, to 15 V, where it has 1 A: 12 W are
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
    run(&b, 200);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);      /* still the old one's */
    run(&b, 200);
    CHECK_EQ(b.vin, 15000);
    b.says_ma = 1000;
    run(&b, 2);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);      /* the new one's, at once */
    b.says_ma = 2000;                                   /* (whatever it says after) */
    run(&b, 200);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    b.says_ma = 1000;
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK_EQ(b.p.fault, PWR_OK);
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

    /* Down from 15 V to 9 V the same 12 W are more than the old number, and
     * the tiles go off until it is certain that the number is 9 V's: then
     * they are on again, unasked. */
    power_set_pd(&b.p, 9, b.now);
    run(&b, 300 - 2);
    CHECK(b.out.en_pd);
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 5);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_ma, 1333);
    CHECK_EQ(b.p.fault_mv, 9000);
    CHECK_EQ(b.p.fault_budget_ma, 1000);
    b.says_ma = 2000;
    b.on_ms[PWR_PD] = 0;
    run(&b, PWR_PD_STEP_MS - 300 - PWR_BUDGET_MS - 20);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.on_ms[PWR_PD], 0);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1000);
    run(&b, 30);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    run(&b, 5000);
    CHECK(b.out.en_pd);
    /* ... and had it stayed at 1 A, that would have been that */
    b.says_ma = 1000;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_BUDGET_MS && t <= PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault_ma, 1333);
    CHECK_EQ(b.p.fault_mv, 9000);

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
}

/* A charger that said what it has, and stops saying it: the PD chip no
 * longer answers, or no longer has an agreement with the charger. The
 * last number holds for a while, and then the tiles are taken off it: what
 * it has now, nobody knows. */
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

    /* a moment of silence is nothing */
    b.says_ma = 0;
    run(&b, PWR_PD_WORD_MS - 5);
    CHECK(b.out.en_pd);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 2000);
    b.says_ma = 2000;
    run(&b, 5000);
    CHECK(b.out.en_pd);
    CHECK(power_pd_usable(&b.p));

    /* Longer: the computer has the tiles. Its eFuse is on before the
     * charger's goes off, so they never lose power: at 15 V it blocks, and
     * lets through the moment the 15 V are gone. */
    b.says_ma = 0;
    b.dark_ms = 0;
    t = 0;
    while (!b.out.en_host && t < 5000) {
        step(&b);
        t++;
    }
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 2);
    CHECK(b.out.en_pd);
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
    /* ... it speaks again: the charger's again, with what it says now */
    b.says_ma = 1500;
    run(&b, PWR_OVERLAP_MS + 5);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 1500);
    CHECK_EQ(b.dark_ms, 0);
    /* (pulled out, its eFuse is off at once: there is nothing to hand over) */
    b.charger = false;
    step(&b);
    CHECK(b.out.en_host && !b.out.en_pd);

    /* The number holds while it is silent: eleven tiles are more than the
     * 1 A it last said. */
    bench_init(&b, 15);
    b.gives[15] = true;
    b.says_ma = 1000;
    b.charger = true;
    b.load_mw = 10 * TILE_MW;
    until_pd(&b, 5000);
    run(&b, 5000);
    b.says_ma = 0;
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
    b.says_ma = 0;
    t = until_off(&b, 5000);
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 2);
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
    b.says_ma = 1000;
    run(&b, 5);
    CHECK(b.out.en_pd);

    /* With a computer that cannot carry them they are off, locked, until
     * the charger speaks: it may have what the computer had not. */
    b.host = b.configured = true;
    run(&b, 5000);
    CHECK(b.out.en_pd && !b.out.en_host);
    b.says_ma = 0;
    b.load_mw = 2 * TILE_MW;
    b.on_ms[PWR_HOST] = 0;
    run(&b, PWR_PD_WORD_MS + PWR_OVERLAP_MS + PWR_BUDGET_MS + 10);
    CHECK(is(&b, "locked"));
    CHECK(b.on_ms[PWR_HOST] <= PWR_OVERLAP_MS + PWR_BUDGET_MS + 2);
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    run(&b, 20000);
    CHECK(is(&b, "locked"));
    b.says_ma = 1000;
    run(&b, 5);
    CHECK(b.out.en_pd);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);

    /* Pulled out and put in again it is another charger, of which nothing
     * is known yet: one that never says a number is used as such. */
    b.host = false;
    b.says_ma = 0;
    run(&b, PWR_PD_WORD_MS + 10);
    CHECK(!b.out.en_pd);
    CHECK(!power_pd_usable(&b.p));
    b.charger = false;
    run(&b, 100);
    b.charger = true;
    t = until_pd(&b, 5000);
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 5);
    CHECK(power_pd_usable(&b.p));
    CHECK_EQ(power_budget_ma(&b.p, PWR_PD), 0);
    run(&b, 20000);
    CHECK(b.out.en_pd);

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
    CHECK(t >= PWR_PD_WORD_MS && t <= PWR_PD_WORD_MS + 2);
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
    b.says_ma = 0;
    run(&b, PWR_PD_WORD_MS + 5);
    CHECK(b.out.en_pd && b.out.en_host);
    power_command(&b.p, PWR_CMD_OFF, b.now);
    step(&b);
    CHECK(!b.out.en_pd && !b.out.en_host);
    run(&b, 5000);
    CHECK(!b.out.en_pd && !b.out.en_host);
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
    unsigned t = until_pd(&b, 5000);
    CHECK(t <= PWR_PD_STABLE_MS + 5);
    run(&b, 20000);
    CHECK(b.out.en_pd && !b.out.en_host);
    CHECK_EQ(b.vin, 15000);

    /* it goes: the computer is tried, and is as little as it was */
    b.charger = false;
    run(&b, 5);
    CHECK(b.out.en_host);
    run(&b, PWR_BUDGET_MS + 5);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);

    /* a 5 V supply of which nothing is known comes instead: nothing */
    b.gives[15] = false;
    b.says_ma = 0;
    b.charger = true;
    b.on_ms[PWR_HOST] = b.on_ms[PWR_PD] = 0;
    run(&b, 30000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault_path, PWR_HOST);
    CHECK_EQ(b.on_ms[PWR_HOST] + b.on_ms[PWR_PD], 0);

    /* ... one the settings vouch for, and it is too little too: off for
     * good, with no going round */
    power_set_plain(&b.p, 500);
    until_pd(&b, 10);
    CHECK(b.out.en_pd);
    run(&b, 30000);
    CHECK(is(&b, "locked"));
    CHECK_EQ(b.p.fault, PWR_FAULT_BUDGET);
    CHECK_EQ(b.p.fault_path, PWR_PD);
    CHECK(b.on_ms[PWR_PD] <= PWR_BUDGET_MS + 5);
    CHECK_EQ(b.on_ms[PWR_HOST], 0);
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
    RUN(budget_plain);
    RUN(budget_charger_comes);
    RUN(gave_way);
    RUN(console_commands);
    RUN(ch224);
    RUN(ch224_stale);
    RUN(ch224_missing);
    return T_DONE();
}
