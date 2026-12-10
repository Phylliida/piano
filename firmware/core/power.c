#include "power.h"

#include <string.h>

void power_init(power_t *p, uint8_t pd_volts, uint16_t plain_ma, uint32_t now)
{
    memset(p, 0, sizeof *p);
    p->pd_set = pd_volts;
    p->pd_ask = pd_volts;
    p->plain_ma = plain_ma;
    p->host_ma = p->cc_offer = p->cc_says = 500;
    p->pd_since = p->pd_good_since = p->on_since = now;
    p->flag_since = p->low_since = p->cc_since = p->cc_says_since = p->stepped_at = now;
    p->pd_said_at = p->pd_void_at = p->pd_level_since = p->load_at = now;
    p->pd_wait_ms = PWR_PD_STABLE_MS;
}

static uint32_t apart(uint32_t a, uint32_t b)
{
    return a > b ? a - b : b - a;
}

/* Does a current, as an eFuse reports it, fit a budget? */
static bool fits(uint32_t ma, uint32_t budget)
{
    return budget == 0 || ma * PWR_READING_PCT <= budget * 100u;
}

uint16_t power_budget_ma(const power_t *p, uint8_t path)
{
    if (path == PWR_HOST) {
        /* the offer that was taken, or what the pins say at this moment if
         * that is less: time over a smaller offer counts from its first sign */
        uint16_t ma = p->cc_says < p->host_ma ? p->cc_says : p->host_ma;
        return (uint16_t)(ma - PWR_OWN_MA);
    }
    if (path != PWR_PD)
        return 0;
    if (p->pd_ma)
        return p->pd_ma;
    if (p->pd_mute)
        return 0;
    /* A supply that does not say what it has may be anything, at any
     * voltage: it has what the settings say it has, and if they say
     * nothing, nothing. Above 5 V that is the same watts. */
    if (p->in.vpd_mv <= PWR_PD_5V_MAX_MV)
        return p->plain_ma;
    return (uint16_t)((uint32_t)p->plain_ma * 5000u / p->in.vpd_mv);
}

bool power_pd_usable(const power_t *p)
{
    return power_budget_ma(p, PWR_PD) != 0;
}

bool power_counting(const power_t *p)
{
    return p->path != PWR_NONE && p->over_ms != 0;
}

/* Is the charger's number the one for the voltage it gives? After it was
 * asked for another, the one it says may be the old voltage's for a while. */
static bool pd_settled(const power_t *p, uint32_t now)
{
    return since(now, p->pd_since) >= PWR_PD_STEP_MS;
}

/* The charger's number is taken back. If the tiles were on it, it gave way
 * under them as much as one that went away (power_step), and it gets some
 * time to finish whatever it is doing before a number of its counts again. */
static void take_back(power_t *p, uint8_t why, uint32_t now)
{
    p->pd_wait_ms = PWR_PD_STABLE_MS;
    if (p->path == PWR_PD) {
        p->gone_path = PWR_PD;
        p->gone_at = now;
        p->pd_wait_ms = PWR_PD_QUIET_MS;
    }
    p->pd_ma = 0;
    p->pd_mute = true;
    p->pd_why = p->pd_back_why = why;
    p->pd_void_at = now;
    if (p->pd_backs < 0xFFFFu)
        p->pd_backs++;
}

/* How far from a voltage is somewhere else. */
static uint32_t band_of(uint32_t mv)
{
    return mv / 8u > PWR_PD_BAND_MV ? mv / 8u : PWR_PD_BAND_MV;
}

/* The voltage the charger stays at. True when V_PD has gone somewhere else
 * and stayed there over two looks or more: a spike is not a move. */
static bool level_moved(power_t *p, uint16_t mv, uint32_t now, uint32_t dt)
{
    if (apart(mv, p->pd_at_mv) <= band_of(p->pd_at_mv)) {
        p->pd_far_ms = 0;
        if (!p->pd_rest && since(now, p->pd_level_since) >= PWR_PD_STABLE_MS) {
            p->pd_at_mv = mv;
            p->pd_rest = true;
        }
        return false;
    }
    if ((p->pd_far_ms += (uint16_t)dt) < PWR_PD_MOVE_MS)
        return false;
    p->pd_at_mv = mv;
    p->pd_far_ms = 0;
    p->pd_rest = false;
    p->pd_level_since = now;
    return true;
}

/* What the charger is held to: its number, as long as it says one and the
 * number is this voltage's.
 *
 * A number is one voltage's. So one counts only if the chip was asked for
 * it once V_PD had come to rest, and the one that stands is taken back the
 * moment V_PD goes somewhere else, or the CH224A's PG goes, or the chip
 * says that it has none: the charger has agreed to something else, and
 * what it has there, nobody knows yet. (When the hub itself asks for
 * another voltage the tiles are off the charger first: power_set_pd.) For
 * a while after such an ask, or after a number was taken back, the chip may
 * still say the one from before: then the lowest it says holds. And a chip
 * that does not answer leaves the last number standing for a while, no
 * more. dt: the time since the last look, no more than PWR_STEP_MAX_MS. */
static void keep_offer(power_t *p, const power_in_t *in, uint32_t now, uint32_t dt)
{
    uint16_t said = in->pd_offer_ma, age = in->pd_offer_age_ms;
    bool moved = level_moved(p, in->vpd_mv, now, dt), lost = false;

    if (in->pd_good == p->pg) {
        p->pg_ms = 0;
    } else if ((p->pg_ms += (uint16_t)dt) >= PWR_PD_MOVE_MS) {
        p->pg = in->pd_good;
        p->pg_ms = 0;
        lost = p->pg_seen;
        p->pg_seen = false;
    }

    if (p->pd_ma && moved)
        take_back(p, p->pd_asking ? PWR_SAID_EARLY : PWR_SAID_MOVED, now);
    else if (p->pd_ma && lost)
        take_back(p, PWR_SAID_PG, now);

    /* A number counts if the chip was asked for it once V_PD had been at
     * rest for a while, and a while after the last one was taken back; and
     * V_PD is there at this moment. */
    uint32_t rest_ms = since(now, p->pd_level_since), void_ms = since(now, p->pd_void_at);
    if (said && age < PWR_PD_FRESH_MS && p->pd_far_ms == 0 && age + PWR_PD_STABLE_MS <= rest_ms
        && (uint32_t)age + p->pd_wait_ms <= void_ms) {
        bool own = pd_settled(p, now) && void_ms >= PWR_PD_STEP_MS;
        if (own || p->pd_ma == 0 || said < p->pd_ma)
            p->pd_ma = said;
        p->pd_said_at = now - age;
        p->pd_mute = false;
        p->pd_why = PWR_SAID;
    } else if (p->pd_ma) {
        if (said == 0 || since(now, p->pd_said_at) >= PWR_PD_FRESH_MS)
            take_back(p, PWR_SAID_NO_MORE, now);
    } else if (said && !p->pd_mute) {
        p->pd_mute = true;              /* it speaks: no supply for `plain` to vouch for */
        p->pd_why = PWR_SAID_EARLY;
    }

    /* PG going means something once it was there with the charger done
     * changing over: a chip that never raises it is not held to it. */
    if (p->pg && pd_settled(p, now))
        p->pg_seen = true;
}

static void ask(power_t *p, uint8_t volts, uint32_t now)
{
    p->pd_ask = volts;
    p->pd_since = now;
    p->pg_seen = false;         /* PG may well go while the charger changes over */
}

static void start_asking(power_t *p, uint32_t now)
{
    p->pd_asking = true;
    ask(p, p->pd_set, now);
    p->pd_good_since = now;
}

static void charger_gone(power_t *p)
{
    p->pd_asking = false;
    p->pd_ready = false;
    p->pd_ask = p->pd_set;
    p->pd_ma = 0;
    p->pd_mute = false;
    p->pd_why = PWR_SAID;
    p->pg = p->pg_seen = false;
}

static void charger_came(power_t *p, uint16_t mv, uint32_t now)
{
    start_asking(p, now);
    p->pd_at_mv = mv;
    p->pd_far_ms = p->pg_ms = 0;
    p->pd_rest = false;
    p->pd_level_since = p->pd_void_at = now;
    p->pd_wait_ms = PWR_PD_STABLE_MS;
}

/* The charger: ask for the voltage the settings want; if it does not give
 * that, ask for less; if nothing helps, take what there is. It is not
 * ready before a number of its stands, or it has had the time to say one. */
static void step_charger(power_t *p, uint16_t mv, uint32_t now)
{
    uint32_t asked = p->pd_ask * 1000u;
    bool good = p->pd_ask == 5 ? mv <= PWR_PD_5V_MAX_MV : apart(mv, asked) <= band_of(asked);
    if (!good)
        p->pd_good_since = now;
    if (!p->pd_asking)
        return;

    bool word = p->pd_ma != 0 || (p->pd_ask != 5 && since(now, p->pd_since) >= PWR_PD_WORD_MS);
    if (good && word && since(now, p->pd_good_since) >= PWR_PD_STABLE_MS) {
        p->pd_asking = false;
        p->pd_ready = true;
    } else if (since(now, p->pd_since) >= PWR_PD_STEP_MS) {
        uint8_t next = p->pd_ask > 12 ? 12 : p->pd_ask > 9 ? 9 : 0;
        if (next) {
            ask(p, next, now);
        } else {
            p->pd_asking = false;       /* as it is, then */
            p->pd_ready = true;
        }
    }
}

/* What the tiles draw, in mW: the most of late, on whichever path. */
static void note_load(power_t *p, const power_in_t *in, uint32_t now)
{
    uint32_t mw = 0;

    if (p->path == PWR_PD || p->also == PWR_PD)
        mw += (uint32_t)in->ipd_ma * in->vpd_mv / 1000u;
    if (p->path == PWR_HOST || p->also == PWR_HOST)
        mw += (uint32_t)in->ihost_ma * in->vhost_mv / 1000u;
    if (since(now, p->load_at) >= PWR_LOAD_MS) {
        p->load_was_mw = since(now, p->load_at) >= 2 * PWR_LOAD_MS ? 0 : p->load_mw;
        p->load_mw = 0;
        p->load_at = now;
    }
    if (mw > p->load_mw)
        p->load_mw = mw;
}

/* Is the path that is on in trouble? dt: the time since the last look. */
static uint8_t check_fault(power_t *p, const power_in_t *in, bool here, uint32_t now, uint32_t dt)
{
    uint32_t src = p->path == PWR_PD ? in->vpd_mv : in->vhost_mv;
    bool flag = p->path == PWR_PD ? in->flt_pd : in->flt_host;
    uint32_t vin = in->vin_mv;
    uint8_t fault = PWR_OK;

    if (!here) {
        /* the input was pulled out: nothing wrong with that */
        p->flag_since = p->low_since = now;
        return PWR_OK;
    }

    /* More than the source offers. An eFuse's limit is a resistor's, and
     * knows nothing of offers. Time over the budget adds up and time under
     * it takes as much away: tiles that fall over at an eFuse's limit and
     * get up again are over it on and off. It counts from the moment a path
     * is switched on: what the tiles take to start is over in less.
     *
     * A look that finds them over counts all the time since the look
     * before, however long that was (the chip stands still while it writes
     * its flash): they may have been over all along. One that finds them
     * under takes a few milliseconds off at most. */
    uint16_t ma = p->path == PWR_PD ? in->ipd_ma : in->ihost_ma;
    uint16_t budget = power_budget_ma(p, p->path);
    if (fits(ma, budget)) {
        uint32_t under = dt < PWR_STEP_MAX_MS ? dt : PWR_STEP_MAX_MS;
        p->over_ms -= (uint16_t)(p->over_ms < under ? p->over_ms : under);
    } else {
        uint32_t over = p->over_ms + dt;
        p->over_ms = (uint16_t)(over < 0xFFFFu ? over : 0xFFFFu);
        if (over >= PWR_BUDGET_MS)
            fault = PWR_FAULT_BUDGET;
    }

    /* An eFuse also raises its flag while it blocks reverse current, which
     * happens whenever a charger steps its voltage down under a light load.
     * Then the output is above the input. In a real fault it is below. */
    if (!(flag && vin * 100u < src * 95u))
        p->flag_since = now;
    else if (since(now, p->flag_since) >= PWR_FLAG_MS)
        fault = PWR_FAULT_FLAG;

    if (!(vin * 5u < src * 4u) || since(now, p->on_since) < PWR_GRACE_MS)
        p->low_since = now;
    else if (since(now, p->low_since) >= PWR_LOW_MS)
        fault = PWR_FAULT_LOW;

    if (fault != PWR_OK) {
        p->fault_ma = ma;
        p->fault_mv = (uint16_t)src;
        p->fault_budget_ma = budget;
    }
    return fault;
}

/* Tiles that are off for what they drew, and their source is pulled out
 * with the other input there: the fault is that one's now, at its voltage.
 * Whether it has enough for them is looked at as for any source. */
static void pass_fault(power_t *p, uint8_t to, const power_in_t *in)
{
    uint32_t mv = to == PWR_PD ? in->vpd_mv : in->vhost_mv;
    uint32_t ma = (uint32_t)p->fault_ma * p->fault_mv / mv;

    p->fault_path = to;
    p->fault_ma = (uint16_t)(ma < 0xFFFFu ? ma : 0xFFFFu);
    p->fault_mv = (uint16_t)mv;
    p->fault_budget_ma = power_budget_ma(p, to);
}

void power_step(power_t *p, const power_in_t *in, uint32_t now, power_out_t *out)
{
    bool pd_here = in->vpd_mv >= PWR_PRESENT_MV;
    bool host_here = in->vhost_mv >= PWR_PRESENT_MV;
    bool host_ok = host_here && in->usb_configured && !in->usb_suspended;

    bool pd_was_use = p->pd_use;
    uint32_t dt = since(now, p->stepped_at);

    p->stepped_at = now;
    p->in = *in;

    /* The computer's offer, and with it the current limit. What the pins
     * say counts once they have said it for a while: a computer that speaks
     * PD sends its messages on one of them, and the pin reads as anything
     * meanwhile. Then a smaller offer is taken at once, a larger one after
     * it has been steady. (The time over a smaller offer counts from the
     * first look that shows it all the same: power_budget_ma.) */
    uint16_t says = power_host_offer_ma(p);
    if (says != p->cc_says) {
        p->cc_says = says;
        p->cc_says_since = now;
    }
    if (says != p->cc_offer && since(now, p->cc_says_since) >= PWR_CC_PD_MS) {
        p->cc_offer = says;
        p->cc_since = now;
    }
    if (p->cc_offer < p->host_ma || since(now, p->cc_since) >= PWR_CC_STABLE_MS)
        p->host_ma = p->cc_offer;
    p->ilim_hi = p->host_ma > 500;

    /* The input that feeds the tiles is gone. Somebody pulled the plug, or
     * the supply gave way under the load: then it is back within moments,
     * and after a few rounds of that the tiles stay off. (A charger whose
     * number was taken back under the load is put down here as well:
     * take_back.) */
    if ((p->path == PWR_PD && !pd_here) || (p->path == PWR_HOST && !host_here)) {
        p->gone_path = p->path;
        p->gone_at = now;
    }
    if (p->gone_path != PWR_NONE) {
        if (since(now, p->gone_at) >= PWR_BACK_MS) {
            p->gone_path = PWR_NONE;            /* pulled out, then */
            p->gave = 0;
        } else if (p->gone_path == PWR_PD ? pd_here : host_here) {
            /* back. (A computer that comes back while the charger feeds the
             * tiles is of no matter: nothing goes round in circles then.) */
            if (p->path != PWR_PD && ++p->gave >= PWR_TRIES && p->hold != PWR_MANUAL) {
                p->fault = PWR_FAULT_GAVE;
                p->fault_path = p->gone_path;
                p->hold = PWR_LOCKED;
                p->path = PWR_NONE;         /* and no fault of this moment undoes that */
            }
            p->gone_path = PWR_NONE;
        }
    }

    /* An input pulled out: what was wrong may have gone with it. Not tiles
     * that drew more than a source has: they are still there, whichever
     * input went, and the one that is left gets them only if it has what
     * they drew (below). */
    if ((p->pd_was && !pd_here) || (p->host_was && !host_here)) {
        bool drew = p->hold == PWR_LOCKED && p->fault == PWR_FAULT_BUDGET;
        uint8_t other = p->fault_path == PWR_PD ? PWR_HOST : PWR_PD;
        if (drew && !(p->fault_path == PWR_PD ? pd_here : host_here)) {
            if (other == PWR_PD ? pd_here : host_here)
                pass_fault(p, other, in);
            else
                drew = false;           /* nothing is plugged in: a new start */
        }
        if (!drew) {
            if (p->hold == PWR_LOCKED)
                p->gave = 0;
            if (p->hold == PWR_RETRY || p->hold == PWR_LOCKED)
                p->hold = PWR_GO;
        }
        p->tries = 0;
    }

    if (!pd_here) {
        charger_gone(p);
    } else {
        if (!p->pd_was)
            charger_came(p, in->vpd_mv, now);
        keep_offer(p, in, now, dt < PWR_STEP_MAX_MS ? dt : PWR_STEP_MAX_MS);
        step_charger(p, in->vpd_mv, now);
    }
    p->pd_use = p->pd_ready && power_pd_usable(p);

    if (p->path != PWR_NONE) {
        uint8_t fault;

        note_load(p, in, now);
        fault = check_fault(p, in, p->path == PWR_PD ? pd_here : host_here, now, dt);
        if (fault != PWR_OK) {
            p->fault = fault;
            p->fault_path = p->path;
            p->path = PWR_NONE;
            p->on_since = now;
            if (fault == PWR_FAULT_BUDGET) {
                p->hold = PWR_LOCKED;           /* another try would find the same tiles */
            } else if (++p->tries >= PWR_TRIES) {
                p->hold = PWR_LOCKED;
            } else {
                p->hold = PWR_RETRY;
                p->hold_until = now + PWR_RETRY_MS;
            }
        } else if (since(now, p->on_since) >= PWR_HEALTHY_MS) {
            p->tries = 0;
            p->gave = 0;
        }
    }
    if (p->hold == PWR_RETRY && reached(now, p->hold_until))
        p->hold = PWR_GO;

    /* Off because the tiles drew more than the source offers: on again when
     * the same source says it has enough for what they drew (the same watts,
     * at the voltage it has now). */
    if (p->hold == PWR_LOCKED && p->fault == PWR_FAULT_BUDGET) {
        bool here = p->fault_path == PWR_PD ? pd_here : host_here;
        uint32_t mv = p->fault_path == PWR_PD ? in->vpd_mv : in->vhost_mv;
        uint16_t budget = power_budget_ma(p, p->fault_path);
        if (here && budget && (p->fault_path != PWR_PD || (p->pd_use && pd_settled(p, now)))
            && fits((uint32_t)p->fault_ma * p->fault_mv / mv, budget))
            p->hold = PWR_GO;
    }
    /* Off for whatever it was on the computer's path, and a charger becomes
     * ready: it may have what the computer had not. If it was what the
     * tiles drew, the charger has to have that much. */
    if (p->hold == PWR_LOCKED && p->fault_path == PWR_HOST && p->pd_use
        && (p->fault == PWR_FAULT_BUDGET
                ? fits((uint32_t)p->fault_ma * p->fault_mv / in->vpd_mv, power_budget_ma(p, PWR_PD))
                : !pd_was_use)) {
        p->hold = PWR_GO;
        p->tries = 0;
    }

    /* Which path should be on: the charger's if it is ready and it is known
     * what it has, else the computer's if the computer allows it. A charger
     * that has not said its number again for almost as long as the number
     * stands hands the tiles to the computer while it still may: after that
     * they would have to start anew. Tiles that are off wait for a charger
     * that is still being asked: what they draw is known only once they are
     * on, and the computer need not be the one to find out. */
    bool pd_ok = p->pd_use && in->vpd_mv <= PWR_PD_MAX_MV;
    bool pd_last = pd_ok && p->pd_ma
                   && since(now, p->pd_said_at) + PWR_OVERLAP_MS >= PWR_PD_FRESH_MS;
    uint8_t want = PWR_NONE;
    if (p->hold == PWR_GO) {
        if (pd_ok && !(pd_last && host_ok))
            want = PWR_PD;
        else if (host_ok && !(p->path == PWR_NONE && pd_here && p->pd_asking))
            want = PWR_HOST;
    }

    /* Tiles that are on are known for what they draw, and an input takes
     * them over only if it has that much: no trying it out, at the eFuse's
     * limit, on a source that says it has less. If the input they are on
     * may go on feeding them, they stay there. If not, they go off and stay
     * off, as tiles do that drew too much. */
    p->kept = false;
    if (p->path != PWR_NONE && want != PWR_NONE && want != p->path) {
        uint32_t mv = want == PWR_PD ? in->vpd_mv : in->vhost_mv;
        uint32_t ma = (p->load_mw > p->load_was_mw ? p->load_mw : p->load_was_mw) * 1000u / mv;
        uint16_t budget = power_budget_ma(p, want);
        if (!fits(ma, budget)) {
            if (p->path == PWR_PD ? pd_ok : host_ok) {
                want = p->path;
                p->kept = p->path == PWR_HOST;
            } else {
                p->fault = PWR_FAULT_BUDGET;
                p->fault_path = want;
                p->fault_ma = (uint16_t)(ma < 0xFFFFu ? ma : 0xFFFFu);
                p->fault_mv = (uint16_t)mv;
                p->fault_budget_ma = budget;
                p->hold = PWR_LOCKED;
                want = PWR_NONE;
            }
        }
    }

    if (want != p->path) {
        /* From one input to the other: both on for a moment, so the tiles
         * never see the power go. The eFuses block reverse current, and one
         * that is on and blocking takes over in 50 us where one that has to
         * start takes milliseconds (TPS25947 sec. 8.2.5, tSWRCB). */
        p->also = p->path;
        p->overlap_until = now + PWR_OVERLAP_MS;
        if (p->path == PWR_NONE) {
            p->load_mw = p->load_was_mw = 0;    /* what they draw now, nobody knows yet */
            p->load_at = now;
        }
        p->path = want;
        p->on_since = p->flag_since = p->low_since = now;
        p->over_ms = 0;
    }
    /* Only beside tiles that are on, and only an input that may feed them
     * at this moment stays on like that: not a computer gone to sleep, not
     * a charger that is gone, gives more than it should, or has lost its
     * number. */
    if (p->also != PWR_NONE && (p->path == PWR_NONE || reached(now, p->overlap_until)
                                || !(p->also == PWR_PD ? pd_ok : host_ok)))
        p->also = PWR_NONE;

    p->pd_was = pd_here;
    p->host_was = host_here;

    out->en_pd = p->path == PWR_PD || p->also == PWR_PD;
    out->en_host = p->path == PWR_HOST || p->also == PWR_HOST;
    out->ilim_hi = p->ilim_hi;
    out->pd_volts = p->pd_ask;
}

void power_command(power_t *p, uint8_t cmd, uint32_t now)
{
    switch (cmd) {
    case PWR_CMD_OFF:
        p->hold = PWR_MANUAL;
        p->path = PWR_NONE;
        p->also = PWR_NONE;
        p->on_since = now;
        break;
    case PWR_CMD_AUTO:
        p->hold = PWR_GO;
        p->tries = 0;
        p->gave = 0;
        break;
    case PWR_CMD_RETRY:
        if (p->hold == PWR_RETRY || p->hold == PWR_LOCKED) {
            p->hold = PWR_GO;
            p->tries = 0;
            p->gave = 0;
        }
        break;
    default:
        break;
    }
}

void power_set_plain(power_t *p, uint16_t ma)
{
    p->plain_ma = ma;           /* a lock it lifts is lifted at the next step */
}

void power_set_pd(power_t *p, uint8_t volts, uint32_t now)
{
    if (volts == p->pd_set)
        return;
    p->pd_set = volts;
    p->pd_ask = volts;
    if (p->pd_was) {
        /* The tiles are off the charger while it changes over: what it has
         * at the new voltage is known once it says so there. */
        start_asking(p, now);
        p->pd_ready = false;
    }
}

const char *power_state_name(const power_t *p)
{
    if (p->hold == PWR_MANUAL)
        return "manual off";
    if (p->hold == PWR_LOCKED)
        return "locked";
    if (p->hold == PWR_RETRY)
        return "retry";
    if (p->path == PWR_PD)
        return "pd";
    if (p->path == PWR_HOST)
        return "host";
    return p->pd_asking ? "pd wait" : "off";
}

uint16_t power_host_offer_ma(const power_t *p)
{
    uint16_t cc = p->in.cc1_mv > p->in.cc2_mv ? p->in.cc1_mv : p->in.cc2_mv;

    return cc >= PWR_CC_3A_MV ? 3000 : cc >= PWR_CC_1A5_MV ? 1500 : 500;
}
