#include "power.h"

#include <string.h>

void power_init(power_t *p, uint8_t pd_volts, uint16_t plain_ma, uint32_t now)
{
    memset(p, 0, sizeof *p);
    p->pd_set = pd_volts;
    p->pd_ask = pd_volts;
    p->plain_ma = plain_ma;
    p->host_ma = p->cc_offer = 500;
    p->pd_since = p->pd_good_since = p->on_since = now;
    p->flag_since = p->low_since = p->cc_since = p->cc_says_since = p->stepped_at = now;
}

/* Does a current, as an eFuse reports it, fit a budget? */
static bool fits(uint32_t ma, uint32_t budget)
{
    return budget == 0 || ma * PWR_READING_PCT <= budget * 100u;
}

uint16_t power_budget_ma(const power_t *p, uint8_t path)
{
    if (path == PWR_HOST)
        return (uint16_t)(p->host_ma - PWR_OWN_MA);
    if (path != PWR_PD)
        return 0;
    if (p->pd_ma)
        return p->pd_ma;
    /* A supply that raised its voltage and has not said what it has is a
     * charger, and looks after itself. One that stays at 5 V may be
     * anything, a computer's port too: it has what the settings say it
     * has, and if they say nothing, nothing. */
    return p->in.vpd_mv <= PWR_PD_5V_MAX_MV ? p->plain_ma : 0;
}

bool power_pd_usable(const power_t *p)
{
    if (p->pd_mute)
        return false;
    return p->in.vpd_mv > PWR_PD_5V_MAX_MV || power_budget_ma(p, PWR_PD) != 0;
}

/* Is the charger's number the one for the voltage it gives? After it was
 * asked for another, the one it says may be the old voltage's for a while. */
static bool pd_settled(const power_t *p, uint32_t now)
{
    return since(now, p->pd_since) >= PWR_PD_STEP_MS;
}

/* What the charger is held to. Its number, as long as it says one. While
 * that may be the old voltage's or the new one's, the lowest it has said:
 * never more than either. When it stops saying one, the last for a while
 * (it may be busy with the charger), and then the tiles are taken off it:
 * what it has now, nobody knows. */
static void keep_offer(power_t *p, bool here, uint16_t said, uint32_t now)
{
    if (!here) {
        p->pd_ma = 0;
        p->pd_mute = false;
        return;
    }
    if (said) {
        if (pd_settled(p, now) || p->pd_ma == 0 || said < p->pd_ma)
            p->pd_ma = said;
        p->pd_said_at = now;
        p->pd_mute = false;
    } else if (p->pd_ma && since(now, p->pd_said_at) >= PWR_PD_WORD_MS) {
        p->pd_ma = 0;
        p->pd_mute = true;
    }
}

static void start_asking(power_t *p, uint32_t now)
{
    p->pd_asking = true;
    p->pd_ask = p->pd_set;
    p->pd_since = now;
    p->pd_good_since = now;
}

/* The charger: ask for the voltage the settings want; if it stays at 5 V,
 * ask for less; if nothing helps, take what there is. It is not used
 * before it has said what it can give, or had the time to. */
static void step_charger(power_t *p, bool here, uint16_t mv, bool said, uint32_t now)
{
    if (!here) {
        p->pd_asking = false;
        p->pd_ready = false;
        p->pd_ask = p->pd_set;
        return;
    }
    if (!p->pd_was)
        start_asking(p, now);

    bool good = p->pd_ask == 5 ? mv <= PWR_PD_5V_MAX_MV
                               : mv >= PWR_PD_GOOD_MV && mv <= PWR_PD_MAX_MV;
    if (!good)
        p->pd_good_since = now;
    if (!p->pd_asking)
        return;

    bool word = said || (p->pd_ask != 5 && since(now, p->pd_since) >= PWR_PD_WORD_MS);
    if (good && word && since(now, p->pd_good_since) >= PWR_PD_STABLE_MS) {
        p->pd_asking = false;
        p->pd_ready = true;
    } else if (since(now, p->pd_since) >= PWR_PD_STEP_MS) {
        uint8_t next = p->pd_ask > 12 ? 12 : p->pd_ask > 9 ? 9 : 0;
        if (next) {
            p->pd_ask = next;
            p->pd_since = now;
        } else {
            p->pd_asking = false;       /* as it is, then */
            p->pd_ready = true;
        }
    }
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
     * is switched on: what the tiles take to start is over in less. */
    uint16_t ma = p->path == PWR_PD ? in->ipd_ma : in->ihost_ma;
    uint16_t budget = power_budget_ma(p, p->path);
    if (fits(ma, budget))
        p->over_ms -= (uint16_t)(p->over_ms < dt ? p->over_ms : dt);
    else if ((p->over_ms += (uint16_t)dt) >= PWR_BUDGET_MS)
        fault = PWR_FAULT_BUDGET;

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

void power_step(power_t *p, const power_in_t *in, uint32_t now, power_out_t *out)
{
    bool pd_here = in->vpd_mv >= PWR_PRESENT_MV;
    bool host_here = in->vhost_mv >= PWR_PRESENT_MV;

    bool pd_was_use = p->pd_use;
    uint32_t dt = since(now, p->stepped_at);

    p->stepped_at = now;
    p->in = *in;

    /* The input that feeds the tiles is gone. Somebody pulled the plug, or
     * the supply gave way under the load: then it is back within moments,
     * and after a few rounds of that the tiles stay off. */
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

    /* An input pulled out: what was wrong may have gone with it. */
    if ((p->pd_was && !pd_here) || (p->host_was && !host_here)) {
        if (p->hold == PWR_LOCKED)
            p->gave = 0;
        if (p->hold == PWR_RETRY || p->hold == PWR_LOCKED)
            p->hold = PWR_GO;
        p->tries = 0;
    }

    step_charger(p, pd_here, in->vpd_mv, in->pd_offer_ma != 0, now);
    keep_offer(p, pd_here, in->pd_offer_ma, now);
    p->pd_use = p->pd_ready && power_pd_usable(p);

    if (p->path != PWR_NONE) {
        uint8_t fault = check_fault(p, in, p->path == PWR_PD ? pd_here : host_here, now,
                                    dt < PWR_STEP_MAX_MS ? dt : PWR_STEP_MAX_MS);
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
     * ready: it may have what the computer had not. */
    if (p->hold == PWR_LOCKED && p->fault_path == PWR_HOST && p->pd_use && !pd_was_use) {
        p->hold = PWR_GO;
        p->tries = 0;
    }

    /* Which path should be on: the charger's if it is ready and it is known
     * what it has, else the computer's if the computer allows it. */
    uint8_t want = PWR_NONE;
    if (p->hold == PWR_GO) {
        if (p->pd_use && in->vpd_mv <= PWR_PD_MAX_MV)
            want = PWR_PD;
        else if (host_here && in->usb_configured && !in->usb_suspended)
            want = PWR_HOST;
    }
    if (want != p->path) {
        /* From one input to the other: both on for a moment, so the tiles
         * never see the power go. The eFuses block reverse current, and one
         * that is on and blocking takes over in 50 us where one that has to
         * start takes milliseconds (TPS25947 sec. 8.2.5, tSWRCB). Not from a
         * charger that is gone, or gives more than it should. */
        p->also = PWR_NONE;
        if (p->path == PWR_HOST && want == PWR_PD)
            p->also = PWR_HOST;
        else if (p->path == PWR_PD && want == PWR_HOST && pd_here && in->vpd_mv <= PWR_PD_MAX_MV)
            p->also = PWR_PD;
        p->overlap_until = now + PWR_OVERLAP_MS;
        p->path = want;
        p->on_since = p->flag_since = p->low_since = now;
        p->over_ms = 0;
    }
    if (p->also != PWR_NONE && (p->path == PWR_NONE || reached(now, p->overlap_until)))
        p->also = PWR_NONE;

    /* The computer's offer, and with it the current limit. What the pins
     * say counts once they have said it for a while: a computer that speaks
     * PD sends its messages on one of them, and the pin reads as anything
     * meanwhile. Then a smaller offer is taken at once, a larger one after
     * it has been steady. */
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
    p->pd_set = volts;
    p->pd_ask = volts;
    if (p->pd_was)
        start_asking(p, now);   /* pd_ready stays: a path that is on stays on */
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
