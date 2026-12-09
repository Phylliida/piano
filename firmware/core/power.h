/* The hub's power policy: which of its two inputs feeds the tiles.
 * DESIGN.md, "Power".
 *
 * One state machine, fed about once a millisecond with what the board
 * measures and answering with what its pins should do. It touches no
 * hardware, so the tests can plug chargers in and short the output. */
#ifndef PIANO_POWER_H
#define PIANO_POWER_H

#include "util.h"

#define PWR_PRESENT_MV    4000u   /* above this an input is plugged in */
#define PWR_PD_GOOD_MV    8000u   /* above this the charger gave more than 5 V */
#define PWR_PD_MAX_MV     17000u  /* the board itself cuts off at 17.8 V */
#define PWR_PD_5V_MAX_MV  6500u
#define PWR_PD_STEP_MS    1500u   /* how long the charger gets to give what was asked */
#define PWR_PD_STABLE_MS  50u     /* ... and how long it has to hold it */
#define PWR_PD_WORD_MS    1000u   /* how long it gets to say what it has: before it is taken
                                   * without, and again whenever it stops saying it */
#define PWR_GRACE_MS      100u    /* VIN has this long to come up after switching on */
#define PWR_LOW_MS        10u     /* VIN has to be low this long to count */
#define PWR_FLAG_MS       20u     /* and a fault flag this long */
#define PWR_OVERLAP_MS    20u     /* both paths on while one takes over from the other */
#define PWR_RETRY_MS      1000u   /* off this long after a fault */
#define PWR_TRIES         3       /* faults in a row before staying off */
#define PWR_HEALTHY_MS    10000u  /* on this long: the faults before are forgotten */
#define PWR_CC_1A5_MV     660u    /* the computer offers 1.5 A above this (Type-C table 4-36) */
#define PWR_CC_3A_MV      1230u   /* and 3 A above this */
#define PWR_CC_PD_MS      12u     /* the pins have to say a thing this long: a PD message on them
                                   * is shorter (Type-C table 4-29, tPDDebounce: 10 to 20 ms) */
#define PWR_CC_STABLE_MS  100u    /* and a larger offer this long before it is taken */
#define PWR_LIMIT_PD_MA   1670u   /* what the eFuses' resistors let through: the charger's path, */
#define PWR_LIMIT_HOST_MA 500u    /* the computer's, */
#define PWR_LIMIT_HI_MA   1430u   /* and the computer's when it offers 1.5 A or more */
#define PWR_OWN_MA        50u     /* the hub's own share of what the computer gives */
#define PWR_READING_PCT   115u    /* the current may be this much of what an eFuse reports (its
                                   * limit's tolerance at 0.5 A; the monitor's is +-10 % above that) */
#define PWR_BUDGET_MS     40u     /* over what the source offers for this long: off (a sink has
                                   * 60 ms to follow a smaller offer: Type-C table 4-29, tSinkAdj) */
#define PWR_STEP_MAX_MS   5u      /* one reading stands for no more time than this */
#define PWR_PLAIN_MAX_MA  3000u   /* the `plain` setting goes up to this; 0: not set */
#define PWR_BACK_MS       3000u   /* an input gone under load and back within this gave way */

typedef struct {
    uint16_t vin_mv;            /* the output to the tiles */
    uint16_t vpd_mv;            /* the charger's socket, after the CH224A */
    uint16_t vhost_mv;          /* the computer's socket */
    uint16_t ipd_ma, ihost_ma;  /* what each path carries, as its eFuse reports it */
    uint16_t pd_offer_ma;       /* what the charger says, at this moment, that it can give at its
                                 * voltage; 0: it does not say */
    uint16_t cc1_mv, cc2_mv;    /* the computer's socket's CC pins */
    bool pd_good;               /* the CH224A says the charger agreed; shown, not acted on */
    bool flt_pd, flt_host;      /* an eFuse's fault flag is up */
    bool usb_configured;        /* the computer has set the device up */
    bool usb_suspended;
} power_in_t;

typedef struct {
    bool en_pd, en_host;        /* the two eFuses */
    bool ilim_hi;               /* let the computer's path carry 1.43 A instead of 0.5 A */
    uint8_t pd_volts;           /* what to ask the charger for */
} power_out_t;

enum { PWR_NONE, PWR_HOST, PWR_PD };                        /* path */
enum { PWR_GO, PWR_RETRY, PWR_LOCKED, PWR_MANUAL };         /* hold */
enum { PWR_OK, PWR_FAULT_FLAG, PWR_FAULT_LOW,               /* fault */
       PWR_FAULT_BUDGET,        /* the tiles drew more than the source offers */
       PWR_FAULT_GAVE };        /* the source went away under the load, and came back, again and again */
enum { PWR_CMD_AUTO, PWR_CMD_OFF, PWR_CMD_RETRY };

typedef struct {
    uint8_t path;               /* which eFuse is on */
    uint8_t hold;               /* why none may be */
    uint8_t tries;              /* faults in a row */
    uint8_t fault, fault_path;  /* the last fault and where it was */
    uint16_t fault_ma;          /* what the path carried then, as reported, ... */
    uint16_t fault_mv;          /* ... from a source at this voltage, ... */
    uint16_t fault_budget_ma;   /* ... and what the tiles were allowed */
    uint8_t also;               /* the path that is still on while the other takes over */
    bool ilim_hi;
    uint16_t host_ma;           /* the computer's offer, taken: less at once, more once it is steady */
    uint16_t cc_offer;          /* ... as its pins have said for long enough to mean it, */
    uint16_t cc_says;           /* ... and as they say now */

    uint16_t plain_ma;          /* what a 5 V supply that says nothing is trusted with; 0: not set */
    uint16_t pd_ma;             /* what the charger is held to: its number, the lowest it has said
                                 * while it may be another voltage's; 0: it has not said */
    uint32_t pd_said_at;        /* when it last said one */
    bool pd_mute;               /* it said a number, and then stopped: not used until it says one */
    bool pd_use;                /* it may feed the tiles: ready, and it is known what it has */
    uint8_t gave;               /* times in a row the feeding input went away and came back */
    uint8_t gone_path;          /* the input that went away while it fed the tiles, until it is clear why */
    uint32_t gone_at;

    uint8_t pd_set;             /* the voltage the settings want */
    uint8_t pd_ask;             /* the voltage being asked for now */
    bool pd_asking;             /* waiting for the charger to give it */
    bool pd_ready;              /* the charger's voltage is the one to use */
    bool pd_was, host_was;      /* each input was plugged in at the last step */

    uint32_t pd_since;          /* when pd_ask was first asked for */
    uint32_t pd_good_since;     /* since when the charger has given it */
    uint32_t on_since;          /* when `path` last changed */
    uint32_t flag_since, low_since;
    uint16_t over_ms;           /* time over the budget, less time under it */
    uint32_t stepped_at;        /* the last step */
    uint32_t overlap_until, hold_until;
    uint32_t cc_since, cc_says_since;   /* since when cc_offer and cc_says have been what they are */

    power_in_t in;              /* the last measurements, for the console */
} power_t;

/* pd_volts: 5, 9, 12 or 15. plain_ma: see power_set_plain. Everything
 * starts off. */
void power_init(power_t *p, uint8_t pd_volts, uint16_t plain_ma, uint32_t now);

void power_step(power_t *p, const power_in_t *in, uint32_t now, power_out_t *out);

/* From the console: PWR_CMD_OFF keeps everything off until PWR_CMD_AUTO;
 * PWR_CMD_RETRY tries again now after faults. */
void power_command(power_t *p, uint8_t cmd, uint32_t now);

/* Ask the charger for another voltage. */
void power_set_pd(power_t *p, uint8_t volts, uint32_t now);

/* What a supply on the charger's socket may be asked for when it stays at
 * 5 V and does not say what it has: the hub cannot find out. 0: such a
 * supply is not used. */
void power_set_plain(power_t *p, uint16_t ma);

/* What the tiles may draw on a path (PWR_HOST, PWR_PD) as things are, in mA;
 * 0: nobody said. On the charger's path that leaves the eFuse's own limit
 * if power_pd_usable(), and nothing if not. */
uint16_t power_budget_ma(const power_t *p, uint8_t path);

/* May the supply on the charger's socket feed the tiles, as far as what it
 * has is concerned? Not one at 5 V of which nothing is known, and not one
 * that said what it has and says so no more. */
bool power_pd_usable(const power_t *p);

/* "pd", "host", "off", "pd wait", "retry", "locked", "manual off". */
const char *power_state_name(const power_t *p);

/* What the computer's CC pins offer at this moment: 500, 1500 or 3000 mA. */
uint16_t power_host_offer_ma(const power_t *p);

#endif
