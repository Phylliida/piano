#include "notes.h"

#include "power.h"

void settings_default(hub_settings_t *s)
{
    s->base = 48;               /* C3 at the south-west key */
    s->step_a = 4;              /* the harmonic table */
    s->step_b = 7;
    s->channel = 0;
    s->aftertouch = 0;
    s->vel1 = 100;              /* one full travel a second: as soft as it gets */
    s->vel127 = 12000;          /* full travel in 8 ms */
    s->bend = 0;
    s->pd_volts = 15;
    s->divisions = 12;          /* twelve steps to the octave */
    s->period = 1200;
    s->tune = 0;
    s->mpe = 0;
    s->pitch_range = 48;        /* what an MPE synth has unless told */
    s->at_from = 0;             /* a tile's `posmode 1` counts from where a note starts already */
    s->plain_ma = 0;            /* a 5 V supply on PWR that says nothing: nobody knows what it has */
}

bool settings_ok(const hub_settings_t *s)
{
    return s->base >= -500 && s->base <= 500 &&
           s->step_a >= -NOTES_STEP_MAX && s->step_a <= NOTES_STEP_MAX &&
           s->step_b >= -NOTES_STEP_MAX && s->step_b <= NOTES_STEP_MAX &&
           s->channel <= 15 && s->aftertouch <= 1 &&
           s->vel1 >= 1 && s->vel127 > s->vel1 &&
           s->bend >= -100 && s->bend <= 100 &&
           (s->pd_volts == 5 || s->pd_volts == 9 || s->pd_volts == 12 || s->pd_volts == 15) &&
           s->period >= NOTES_PERIOD_MIN && s->period <= NOTES_PERIOD_MAX &&
           /* a step is a cent or more: so no named layout's step is past NOTES_STEP_MAX */
           s->divisions >= 1 && s->divisions <= s->period &&
           s->divisions <= NOTES_DIVISIONS_MAX &&
           s->tune >= -NOTES_TUNE_MAX && s->tune <= NOTES_TUNE_MAX &&
           s->mpe <= NOTES_MPE_MAX &&
           s->pitch_range >= 1 && s->pitch_range <= NOTES_RANGE_MAX &&
           s->at_from <= 254 &&
           s->plain_ma <= PWR_PLAIN_MAX_MA;
}

void notes_lattice(int u, int v, uint8_t key, int *a, int *b)
{
    int c = key / KEYS_ROWS, r = key % KEYS_ROWS;
    int ga = KEYS_COLS * u + c;
    int half = ga >= 0 ? ga / 2 : -((1 - ga) / 2);      /* floor(ga / 2) */

    *a = ga;
    *b = KEYS_ROWS * v + r - half;
}

int32_t notes_steps(const hub_settings_t *s, int u, int v, uint8_t key)
{
    int a, b;

    notes_lattice(u, v, key, &a, &b);
    return (int32_t)a * s->step_a + (int32_t)b * s->step_b;
}

int notes_note(const hub_settings_t *s, int u, int v, uint8_t key)
{
    int32_t n = s->base + notes_steps(s, u, v, key);

    return n >= 0 && n <= 127 ? (int)n : -1;
}

/* n / d to the nearest whole number, halves upwards; d > 0. */
static int64_t nearest(int64_t n, int64_t d)
{
    int64_t x = 2 * n + d, y = 2 * d;

    return x >= 0 ? x / y : -((y - 1 - x) / y);         /* floor(x / y) */
}

int notes_pitch(const hub_settings_t *s, int u, int v, uint8_t key, uint16_t *bend)
{
    /* the pitch in cents above MIDI note 0, times `divisions`: so a step,
     * which need not be a whole number of cents, is a whole number here */
    int64_t unit = s->divisions;
    int64_t pitch = ((int64_t)s->base * 100 + s->tune) * unit
                  + (int64_t)notes_steps(s, u, v, key) * s->period;
    int64_t note = nearest(pitch, 100 * unit);
    int64_t off = pitch - note * 100 * unit;            /* -50 to 50 cents, times unit */

    /* half a semitone of a range of one or more: 4096 to 12288 */
    *bend = (uint16_t)(NOTES_BEND_NONE + nearest(off * 8192, 100 * unit * s->pitch_range));
    return note >= 0 && note <= 127 ? (int)note : -1;
}

/* How many steps of the tuning come nearest to an interval, given in
 * thousandths of a cent. */
static int interval(const hub_settings_t *s, int32_t millicents)
{
    return (int)nearest((int64_t)s->divisions * millicents, (int64_t)s->period * 1000);
}

void notes_layout(const hub_settings_t *s, int which, int16_t *a, int16_t *b)
{
    int fifth = interval(s, 701955), third = interval(s, 386314), octave = interval(s, 1200000);
    int tone = 2 * fifth - octave;

    switch (which) {
    case LAYOUT_HARMONIC:
        *a = (int16_t)third;
        *b = (int16_t)fifth;
        break;
    case LAYOUT_JANKO:
        *a = (int16_t)(3 * octave - 5 * fifth);
        *b = (int16_t)tone;
        break;
    case LAYOUT_WICKI:
        *a = (int16_t)fifth;
        *b = (int16_t)tone;
        break;
    default:
        *a = (int16_t)fifth;
        *b = (int16_t)octave;
        break;
    }
}

int notes_layout_of(const hub_settings_t *s)
{
    for (int i = 0; i < LAYOUTS; i++) {
        int16_t a, b;

        notes_layout(s, i, &a, &b);
        if (a == s->step_a && b == s->step_b)
            return i;
    }
    return -1;
}

uint8_t notes_pressure(const hub_settings_t *s, uint8_t depth)
{
    if (depth <= s->at_from)
        return 0;
    return (uint8_t)(((depth - s->at_from) * 127 + (255 - s->at_from) / 2) / (255 - s->at_from));
}

uint32_t notes_log2(uint32_t x)
{
    uint32_t n = 0;

    if (x == 0)
        return 0;
    while (n < 31 && (x >> (n + 1)) != 0)
        n++;                            /* the whole part: where the top bit is */

    /* The fraction, a bit at a time: square the number (kept between 1 and
     * 2); if that passes 2, the next bit is 1 and the number is halved. */
    uint32_t y = x << (31 - n);         /* 1.0 is 1 << 31 */
    uint32_t r = n << 16;
    for (int i = 15; i >= 0; i--) {
        uint64_t sq = ((uint64_t)y * y) >> 31;
        if (sq >> 32) {
            r |= 1u << i;
            sq >>= 1;
        }
        y = (uint32_t)sq;
    }
    return r;
}

/* Bend a fraction t (0..65536) of the way: Schlick's bias curve, which is a
 * straight line for bend 0 and lifts the middle for a positive bend. */
static uint8_t bent(int32_t t, int bend)
{
    int64_t b = 500 + 4 * bend;         /* thousandths: 100..900 */
    int64_t den = (1000 - 2 * b) * (65536 - t) + b * 65536;

    return (uint8_t)(1 + (126 * (int64_t)t * b + den / 2) / den);
}

uint8_t notes_velocity(const hub_settings_t *s, uint16_t speed)
{
    uint32_t l1 = notes_log2(s->vel1), l127 = notes_log2(s->vel127);
    uint32_t ls = notes_log2(speed ? speed : 1u);

    if (l127 <= l1)
        return 64;                      /* settings_ok() does not let this happen */
    if (ls <= l1)
        return 1;
    if (ls >= l127)
        return 127;
    return bent((int32_t)(((uint64_t)(ls - l1) << 16) / (l127 - l1)), s->bend);
}

uint8_t notes_velocity_mid(const hub_settings_t *s)
{
    return bent(32768, s->bend);
}
