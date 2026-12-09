/* notes.c: the lattice, the notes, tunings and their layouts, the velocity
 * curve, pressure. */
#include <math.h>

#include "notes.h"
#include "t.h"

static void logarithm(void)
{
    CHECK_EQ(notes_log2(1), 0);
    CHECK_EQ(notes_log2(2), 1 << 16);
    CHECK_EQ(notes_log2(1024), 10 << 16);
    CHECK_EQ(notes_log2(0x80000000u), 31u << 16);
    for (uint32_t x = 1; x < 70000; x += 7)
        CHECK_NEAR(notes_log2(x), log2((double)x) * 65536.0, 2);
    CHECK_NEAR(notes_log2(0xFFFFFFFFu), 32.0 * 65536.0, 2);
}

/* The same numbers as tilegeom.axial() gives for a 3 x 2 arrangement. */
static void lattice(void)
{
    int a, b;

    notes_lattice(0, 0, 0, &a, &b);
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 0);
    notes_lattice(0, 0, 4, &a, &b);             /* column 0, row 4 */
    CHECK_EQ(a, 0);
    CHECK_EQ(b, 4);
    notes_lattice(0, 0, 5, &a, &b);             /* column 1, row 0: up and to the right of key 0 */
    CHECK_EQ(a, 1);
    CHECK_EQ(b, 0);
    notes_lattice(0, 0, 39, &a, &b);            /* column 7, row 4 */
    CHECK_EQ(a, 7);
    CHECK_EQ(b, 1);
    notes_lattice(1, 0, 0, &a, &b);             /* the next tile east */
    CHECK_EQ(a, 8);
    CHECK_EQ(b, -4);
    notes_lattice(2, 1, 13, &a, &b);            /* column 2, row 3 of tile (2, 1) */
    CHECK_EQ(a, 18);
    CHECK_EQ(b, 5 + 3 - 9);
    notes_lattice(-1, 0, 5, &a, &b);            /* floor, not truncation, west of zero */
    CHECK_EQ(a, -7);
    CHECK_EQ(b, 4);

    /* the seam: the last column of one tile and the first of the next are
     * neighbours like any two columns */
    int a0, b0, a1, b1;
    for (int r = 0; r < KEYS_ROWS; r++) {
        notes_lattice(0, 0, (uint8_t)(35 + r), &a0, &b0);
        notes_lattice(1, 0, (uint8_t)r, &a1, &b1);
        CHECK_EQ(a1 - a0, 1);
        CHECK_EQ(b1 - b0, -1);                  /* column 7 is odd: the key down and to the right */
    }
    /* and the top row of one tile with the bottom row of the tile north */
    for (int c = 0; c < KEYS_COLS; c++) {
        notes_lattice(0, 0, (uint8_t)(5 * c + 4), &a0, &b0);
        notes_lattice(0, 1, (uint8_t)(5 * c), &a1, &b1);
        CHECK_EQ(a1 - a0, 0);
        CHECK_EQ(b1 - b0, 1);
    }
}

static void notes(void)
{
    hub_settings_t s;

    settings_default(&s);
    CHECK(settings_ok(&s));
    CHECK_EQ(notes_note(&s, 0, 0, 0), 48);
    CHECK_EQ(notes_note(&s, 0, 0, 1), 48 + 7);          /* straight up: a fifth */
    CHECK_EQ(notes_note(&s, 0, 0, 5), 48 + 4);          /* up and right: a major third */
    CHECK_EQ(notes_note(&s, 1, 0, 0), 48 + 8 * 4 - 4 * 7);

    /* every key of a 4 x 3 keyboard has a note or says it has none, and
     * two tiles side by side fit in MIDI's range whole (59..87 at the east
     * end, 48..76 at the west) */
    for (int u = 0; u < 4; u++) {
        for (int v = 0; v < 3; v++) {
            for (uint8_t k = 0; k < KEYS_N; k++) {
                int n = notes_note(&s, u, v, k);
                CHECK(n >= -1 && n <= 127);
                if (u < 2 && v == 0)
                    CHECK(n >= 48 - 7 * 3 && n <= 48 + 4 * 15 + 7 * 4);
            }
        }
    }
    CHECK_EQ(notes_note(&s, 1, 0, 35), 48 + 4 * 15 - 7 * 7);
    CHECK_EQ(notes_note(&s, 1, 0, 39), 48 + 4 * 15 - 7 * 3);

    s.base = 120;
    CHECK_EQ(notes_note(&s, 0, 0, 0), 120);
    CHECK_EQ(notes_note(&s, 0, 0, 1), 127);
    CHECK_EQ(notes_note(&s, 0, 0, 2), -1);              /* 134: no such note */
    s.base = -3;
    CHECK_EQ(notes_note(&s, 0, 0, 0), -1);
    CHECK_EQ(notes_note(&s, 0, 0, 5), 1);

    /* janko: every column a semitone up, a whole tone straight up */
    s.base = 60;
    s.step_a = 1;
    s.step_b = 2;
    CHECK_EQ(notes_note(&s, 0, 0, 5), 61);
    CHECK_EQ(notes_note(&s, 0, 0, 10), 60);             /* column 2, row 0: a = 2, b = -1 */
    CHECK_EQ(notes_note(&s, 0, 0, 11), 62);
}

/* What a synth plays for a note and a bend, in cents above note 0. */
static double sounds(const hub_settings_t *s, int note, uint16_t bend)
{
    return note * 100.0 + (bend - 8192.0) * 100.0 * s->pitch_range / 8192.0;
}

static void pitches(void)
{
    hub_settings_t s;
    uint16_t bend;

    /* twelve to the octave: the same notes as without MPE, and nothing bent */
    settings_default(&s);
    for (int u = -1; u < 3; u++) {
        for (uint8_t k = 0; k < KEYS_N; k++) {
            bend = 0;
            CHECK_EQ(notes_pitch(&s, u, 0, k, &bend), notes_note(&s, u, 0, k));
            CHECK_EQ(bend, NOTES_BEND_NONE);
        }
    }

    /* 31 to the octave: the fifth is 18 steps, 696.774 cents: G, 3.226 cents flat */
    s.base = 60;
    s.divisions = 31;
    s.step_a = 10;
    s.step_b = 18;
    CHECK_EQ(notes_steps(&s, 0, 0, 1), 18);
    CHECK_EQ(notes_steps(&s, 1, 0, 0), 8 * 10 - 4 * 18);
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 60);
    CHECK_EQ(bend, 8192);
    CHECK_EQ(notes_pitch(&s, 0, 0, 1, &bend), 67);
    CHECK_EQ(bend, 8192 - 6);                   /* 3.226 of 4800 cents: 5.5 of 8192 */
    CHECK_EQ(notes_pitch(&s, 0, 0, 5, &bend), 64);      /* 387.1 cents: E, 12.9 flat */
    CHECK_EQ(bend, 8192 - 22);
    /* where the synth has the tuning, the same key is a step number */
    CHECK_EQ(notes_note(&s, 0, 0, 1), 78);

    /* a smaller range, a larger bend */
    s.pitch_range = 2;
    CHECK_EQ(notes_pitch(&s, 0, 0, 1, &bend), 67);
    CHECK_EQ(bend, 8192 - 132);                 /* 3.226 of 200 cents */
    s.pitch_range = 48;

    /* the whole keyboard a little sharp or flat; half way, the note above */
    settings_default(&s);
    s.base = 60;
    s.tune = 25;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 60);
    CHECK_EQ(bend, 8192 + 43);                  /* 25 of 4800 cents: 42.7 */
    s.tune = 50;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 61);
    CHECK_EQ(bend, 8192 - 85);
    s.tune = -50;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 60);
    CHECK_EQ(bend, 8192 - 85);
    s.tune = -51;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 59);
    CHECK_EQ(bend, 8192 + 84);                  /* 49 of 4800 cents: 83.6 */

    /* outside MIDI's notes: none, where the nearest of the twelve is */
    s.tune = 0;
    s.base = 127;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 127);
    s.tune = 50;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), -1);
    s.base = 0;
    s.tune = -50;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), 0);
    s.tune = -51;
    CHECK_EQ(notes_pitch(&s, 0, 0, 0, &bend), -1);

    /* any tuning, any range: what sounds is the pitch wanted, to within
     * half a step of the pitch bend */
    static const struct { uint16_t divisions, period; int16_t a, b; } tuning[] = {
        {12, 1200, 4, 7}, {19, 1200, 6, 11}, {22, 1200, 7, 13}, {31, 1200, 10, 18},
        {53, 1200, 17, 31}, {5, 1200, 1, 3}, {13, 1902, 3, 4}, {1200, 1200, 386, 702},
        {1, 100, 1, -3}, {1200, 4800, -7, 1200}, {17, 1200, -1200, 1200}, {41, 1200, 13, 24},
    };
    static const uint8_t range[] = {1, 2, 12, 24, 48, 96};
    for (unsigned t = 0; t < sizeof tuning / sizeof tuning[0]; t++) {
        for (unsigned r = 0; r < sizeof range; r++) {
            settings_default(&s);
            s.divisions = tuning[t].divisions;
            s.period = tuning[t].period;
            s.step_a = tuning[t].a;
            s.step_b = tuning[t].b;
            s.pitch_range = range[r];
            s.tune = (int8_t)((int)(t * 37 + r * 11) % 201 - 100);
            s.base = (int16_t)(60 + (int)t - (int)r);
            CHECK(settings_ok(&s));
            for (int u = -2; u < 3; u++) {
                for (int v = -1; v < 2; v++) {
                    for (uint8_t k = 0; k < KEYS_N; k++) {
                        double want = s.base * 100.0 + s.tune
                                    + (double)notes_steps(&s, u, v, k) * s.period / s.divisions;
                        int n = notes_pitch(&s, u, v, k, &bend);
                        CHECK(bend >= 4096 && bend <= 12288);
                        if (n < 0) {
                            CHECK(want < -49.99 || want > 12749.99);
                            continue;
                        }
                        CHECK(fabs(sounds(&s, n, bend) - want) <= 50.0 * range[r] / 8192.0 + 1e-6);
                    }
                }
            }
        }
    }

    /* the steps the hub allows, as far out as a keyboard goes: no overflow */
    settings_default(&s);
    s.base = 500;
    s.step_a = -1200;
    s.step_b = -1200;
    s.divisions = 1;
    s.period = 4800;
    CHECK_EQ(notes_pitch(&s, 31, 31, 39, &bend), -1);
    s.base = -500;
    s.step_a = 1200;
    s.step_b = 1200;
    CHECK_EQ(notes_pitch(&s, 31, 31, 39, &bend), -1);
    CHECK_EQ(notes_note(&s, 31, 31, 39), -1);
}

static void layouts(void)
{
    static const struct { uint16_t divisions, period; int16_t step[LAYOUTS][2]; } want[] = {
        /*            harmonic   janko    wicki     fifths */
        {12, 1200, {{4, 7},   {1, 2}, {7, 2},  {7, 12}}},
        {19, 1200, {{6, 11},  {2, 3}, {11, 3}, {11, 19}}},
        {22, 1200, {{7, 13},  {1, 4}, {13, 4}, {13, 22}}},
        {31, 1200, {{10, 18}, {3, 5}, {18, 5}, {18, 31}}},
        {41, 1200, {{13, 24}, {3, 7}, {24, 7}, {24, 41}}},
        {53, 1200, {{17, 31}, {4, 9}, {31, 9}, {31, 53}}},
        /* a step of a cent: the pure intervals to the cent */
        {1200, 1200, {{386, 702}, {90, 204}, {702, 204}, {702, 1200}}},
        /* 24 steps to two octaves is the twelve again */
        {24, 2400, {{4, 7}, {1, 2}, {7, 2}, {7, 12}}},
    };
    hub_settings_t s;
    int16_t a, b;

    for (unsigned t = 0; t < sizeof want / sizeof want[0]; t++) {
        settings_default(&s);
        s.divisions = want[t].divisions;
        s.period = want[t].period;
        for (int i = 0; i < LAYOUTS; i++) {
            notes_layout(&s, i, &a, &b);
            CHECK_EQ(a, want[t].step[i][0]);
            CHECK_EQ(b, want[t].step[i][1]);
            s.step_a = a;
            s.step_b = b;
            CHECK(settings_ok(&s));
            CHECK_EQ(notes_layout_of(&s), i);
        }
    }
    settings_default(&s);
    CHECK_EQ(notes_layout_of(&s), LAYOUT_HARMONIC);
    s.step_a = 5;
    CHECK_EQ(notes_layout_of(&s), -1);

    /* every tuning the hub allows gives steps the hub allows */
    for (unsigned period = NOTES_PERIOD_MIN; period <= NOTES_PERIOD_MAX; period += 47) {
        for (unsigned d = 1; d <= NOTES_DIVISIONS_MAX && d <= period; d += d < 60 ? 1 : 29) {
            settings_default(&s);
            s.divisions = (uint16_t)d;
            s.period = (uint16_t)period;
            for (int i = 0; i < LAYOUTS; i++) {
                notes_layout(&s, i, &s.step_a, &s.step_b);
                CHECK(settings_ok(&s));
            }
        }
    }
}

static void pressure(void)
{
    hub_settings_t s;

    /* as a tile's `posmode 1` gives it: from where the note started */
    settings_default(&s);
    CHECK_EQ(notes_pressure(&s, 0), 0);
    CHECK_EQ(notes_pressure(&s, 1), 0);         /* 0.498 */
    CHECK_EQ(notes_pressure(&s, 2), 1);
    CHECK_EQ(notes_pressure(&s, 128), 64);
    CHECK_EQ(notes_pressure(&s, 255), 127);
    /* as `posmode 2` gives it, from the top: nothing down to where a note starts */
    s.at_from = 153;
    CHECK_EQ(notes_pressure(&s, 0), 0);
    CHECK_EQ(notes_pressure(&s, 153), 0);
    CHECK_EQ(notes_pressure(&s, 154), 1);
    CHECK_EQ(notes_pressure(&s, 204), 64);      /* half of what is left: 63.5 */
    CHECK_EQ(notes_pressure(&s, 255), 127);
    s.at_from = 254;
    CHECK_EQ(notes_pressure(&s, 254), 0);
    CHECK_EQ(notes_pressure(&s, 255), 127);
    for (int from = 0; from < 255; from += 7) {
        s.at_from = (uint8_t)from;
        for (int d = 1; d < 256; d++)
            CHECK(notes_pressure(&s, (uint8_t)d) >= notes_pressure(&s, (uint8_t)(d - 1)));
        CHECK_EQ(notes_pressure(&s, 255), 127);
    }
}

static void bad_settings(void)
{
    hub_settings_t s;

    settings_default(&s);
    s.vel127 = s.vel1;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.vel1 = 0;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.channel = 16;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.bend = 101;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.step_a = 1201;
    CHECK(!settings_ok(&s));
    s.step_a = -1200;
    CHECK(settings_ok(&s));
    settings_default(&s);
    s.divisions = 0;
    CHECK(!settings_ok(&s));
    s.divisions = 1200;
    CHECK(settings_ok(&s));
    s.period = 1199;                    /* a step under a cent */
    CHECK(!settings_ok(&s));
    s.divisions = 1201;
    s.period = 4800;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.period = 99;
    CHECK(!settings_ok(&s));
    s.period = 4801;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.tune = 101;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.mpe = 16;
    CHECK(!settings_ok(&s));
    s.mpe = 15;
    CHECK(settings_ok(&s));
    settings_default(&s);
    s.pitch_range = 0;
    CHECK(!settings_ok(&s));
    s.pitch_range = 97;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.at_from = 255;
    CHECK(!settings_ok(&s));
    settings_default(&s);
    s.pd_volts = 20;                    /* the board cuts off above 17.8 V */
    CHECK(!settings_ok(&s));
    s.pd_volts = 9;
    CHECK(settings_ok(&s));
    s.plain_ma = 99;                    /* what a silent 5 V supply is trusted with: power.h */
    CHECK(!settings_ok(&s));
    s.plain_ma = 3001;
    CHECK(!settings_ok(&s));
    s.plain_ma = 3000;
    CHECK(settings_ok(&s));
    s.plain_ma = 100;
    CHECK(settings_ok(&s));
}

static void velocity(void)
{
    hub_settings_t s;

    settings_default(&s);
    CHECK_EQ(notes_velocity(&s, 0), 1);
    CHECK_EQ(notes_velocity(&s, 1), 1);
    CHECK_EQ(notes_velocity(&s, 100), 1);
    CHECK_EQ(notes_velocity(&s, 12000), 127);
    CHECK_EQ(notes_velocity(&s, 65535), 127);
    CHECK_EQ(notes_velocity_mid(&s), 64);

    /* against the formula, and never going down as the speed goes up */
    int last = 1;
    for (uint32_t v = 100; v <= 12000; v += 13) {
        double t = (log((double)v) - log(100.0)) / (log(12000.0) - log(100.0));
        int vel = notes_velocity(&s, (uint16_t)v);
        CHECK_NEAR(vel, 1 + 126.0 * t + 0.5, 1);
        CHECK(vel >= last);
        last = vel;
    }
    /* the middle of the curve is the geometric mean of the two speeds */
    CHECK_NEAR(notes_velocity(&s, 1095), 64, 1);

    /* a bend moves the middle and leaves the ends */
    for (int bend = -100; bend <= 100; bend += 10) {
        s.bend = (int8_t)bend;
        CHECK_EQ(notes_velocity(&s, 100), 1);
        CHECK_EQ(notes_velocity(&s, 12000), 127);
        double b = 0.5 + bend / 250.0;
        CHECK_NEAR(notes_velocity_mid(&s), 1 + 126.0 * b + 0.5, 1);
        last = 1;
        for (uint32_t v = 100; v <= 12000; v += 97) {
            int vel = notes_velocity(&s, (uint16_t)v);
            CHECK(vel >= last && vel >= 1 && vel <= 127);
            last = vel;
        }
    }
    s.bend = 50;
    CHECK(notes_velocity(&s, 1095) > 64 + 20);
    s.bend = -50;
    CHECK(notes_velocity(&s, 1095) < 64 - 20);

    /* a narrow range still works */
    s.bend = 0;
    s.vel1 = 1000;
    s.vel127 = 1001;
    CHECK_EQ(notes_velocity(&s, 999), 1);
    CHECK_EQ(notes_velocity(&s, 1001), 127);
}

int main(void)
{
    RUN(logarithm);
    RUN(lattice);
    RUN(notes);
    RUN(pitches);
    RUN(layouts);
    RUN(pressure);
    RUN(bad_settings);
    RUN(velocity);
    return T_DONE();
}
