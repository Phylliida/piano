/* Tests for synth/tuning.c: tunings, the pitch nearest to a partial, and
 * Scala scale files.
 *
 * No scale of the Scala archive is here. The files the tests read are
 * written in them, and the intervals they are held against are the ones
 * anybody can work out: 3/2 is 701.955 cents. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "tuning.h"
#include "t.h"

static uint32_t seed;

static unsigned rnd(unsigned n)     /* 0..n-1 */
{
    seed = seed * 1664525u + 1013904223u;
    return (unsigned)((seed >> 8) % n);
}

static bool about(double a, double b, double tol)
{
    return fabs(a - b) <= tol;
}

/* A tuning that no call has written to: every byte of it the same. */
static void untouched(tuning_t *t)
{
    memset(t, 0x5a, sizeof *t);
}

static bool is_untouched(const tuning_t *t)
{
    const unsigned char *b = (const unsigned char *)t;

    for (size_t i = 0; i < sizeof *t; i++)
        if (b[i] != 0x5a)
            return false;
    return true;
}

/* What every tuning that was taken must be. */
static bool sound(const tuning_t *t)
{
    float period;

    if (t->n < 1 || t->n > TUNING_MAX)
        return false;
    period = t->cents[t->n - 1];
    if (!(period >= TUNING_PERIOD_MIN && period <= TUNING_CENTS_MAX))
        return false;
    for (int i = 0; i < t->n; i++) {
        if (!(fabsf(t->cents[i]) <= TUNING_CENTS_MAX))
            return false;
        if (!(t->sorted[i] >= 0.0f && t->sorted[i] < period))
            return false;
        if (i && t->sorted[i] < t->sorted[i - 1])
            return false;
    }
    return t->sorted[0] == 0.0f;
}

/* Read a file that is a string. */
static scl_error_t scl(tuning_t *t, const char *text, char *said, size_t size, int *line)
{
    return tuning_scl(t, text, strlen(text), said, size, line);
}

/* ---------------------------------------------------------------- tests --- */

static void equal_steps(void)
{
    tuning_t t;

    CHECK(tuning_equal(&t, 12, 1200.0f));
    CHECK_EQ(t.n, 12);
    CHECK(sound(&t));
    CHECK(tuning_cents(&t, 0) == 0.0f);
    CHECK(tuning_cents(&t, 1) == 100.0f);
    CHECK(tuning_cents(&t, 7) == 700.0f);
    CHECK(tuning_cents(&t, 12) == 1200.0f);
    CHECK(tuning_cents(&t, 13) == 1300.0f);
    CHECK(tuning_cents(&t, -1) == -100.0f);
    CHECK(tuning_cents(&t, -12) == -1200.0f);
    CHECK(tuning_cents(&t, -13) == -1300.0f);
    CHECK(tuning_cents(&t, 1000) == 100000.0f);
    CHECK(tuning_cents(&t, -1000) == -100000.0f);
    for (int i = 0; i < 12; i++)
        CHECK(t.sorted[i] == 100.0f * (float)i);

    CHECK(tuning_equal(&t, 5, 1200.0f));
    CHECK_EQ(t.n, 5);
    CHECK(tuning_cents(&t, 1) == 240.0f);
    CHECK(tuning_cents(&t, 7) == 1680.0f);
    CHECK(tuning_cents(&t, -3) == -720.0f);

    /* thirteen steps to a twelfth (3/1), Bohlen and Pierce's */
    CHECK(tuning_equal(&t, 13, 1901.955f));
    CHECK(sound(&t));
    CHECK(about(tuning_cents(&t, 1), 146.3042, 0.0005));
    CHECK(about(tuning_cents(&t, 13), 1901.955, 0.0005));
    CHECK(about(tuning_cents(&t, 14), 2048.2592, 0.0005));
    CHECK(about(tuning_cents(&t, -1), -146.3042, 0.0005));

    /* the most and the least there can be */
    CHECK(tuning_equal(&t, TUNING_MAX, 1200.0f));
    CHECK(sound(&t));
    CHECK(tuning_cents(&t, TUNING_MAX) == 1200.0f);
    CHECK(about(tuning_cents(&t, 1), 4.6875, 1e-6));
    CHECK(tuning_equal(&t, 1, 1200.0f));
    CHECK(sound(&t));
    CHECK(tuning_cents(&t, 3) == 3600.0f);
    CHECK(tuning_equal(&t, 3, TUNING_PERIOD_MIN));
    CHECK(sound(&t));
    CHECK(tuning_equal(&t, 3, TUNING_CENTS_MAX));
    CHECK(sound(&t));

    untouched(&t);
    CHECK(!tuning_equal(&t, 0, 1200.0f));
    CHECK(!tuning_equal(&t, -1, 1200.0f));
    CHECK(!tuning_equal(&t, TUNING_MAX + 1, 1200.0f));
    CHECK(!tuning_equal(&t, 12, 0.0f));
    CHECK(!tuning_equal(&t, 12, -1200.0f));
    CHECK(!tuning_equal(&t, 12, 0.009f));
    CHECK(!tuning_equal(&t, 12, 100001.0f));
    CHECK(!tuning_equal(&t, 12, NAN));
    CHECK(!tuning_equal(&t, 12, INFINITY));
    CHECK(is_untouched(&t));
}

static const float just[7] = {203.910f, 386.314f, 498.045f, 701.955f, 884.359f, 1088.269f,
                              1200.0f};

static void notes_one_by_one(void)
{
    static const float mixed[5] = {700.0f, 200.0f, -100.0f, 1300.0f, 1200.0f};
    static const float same[3] = {600.0f, 600.0f, 1200.0f};
    static const float round[4] = {1200.0f, 2400.0f, -1e-6f, 1200.0f};
    float many[TUNING_MAX + 1];
    float bad[3] = {100.0f, 200.0f, 300.0f};
    tuning_t t;

    CHECK(tuning_set(&t, just, 7));
    CHECK_EQ(t.n, 7);
    CHECK(sound(&t));
    CHECK(tuning_cents(&t, 0) == 0.0f);
    for (int i = 0; i < 7; i++) {
        CHECK(tuning_cents(&t, i + 1) == just[i]);
        CHECK(about(tuning_cents(&t, i + 8), 1200.0 + just[i], 1e-3));
        CHECK(about(tuning_cents(&t, i - 6), just[i] - 1200.0, 1e-3));
        CHECK(about(tuning_cents(&t, i + 1 - 70), just[i] - 12000.0, 1e-3));
    }
    CHECK(about(tuning_cents(&t, -1), -111.731, 1e-3));
    CHECK(t.sorted[0] == 0.0f);
    for (int i = 1; i < 7; i++)
        CHECK(t.sorted[i] == just[i - 1]);

    /* notes that do not go upward, one under the first and one over the
     * period: each note keeps its number, and the pitches there are within
     * a period are in order */
    CHECK(tuning_set(&t, mixed, 5));
    CHECK(sound(&t));
    CHECK(tuning_cents(&t, 1) == 700.0f);
    CHECK(tuning_cents(&t, 2) == 200.0f);
    CHECK(tuning_cents(&t, 3) == -100.0f);
    CHECK(tuning_cents(&t, 4) == 1300.0f);
    CHECK(tuning_cents(&t, 5) == 1200.0f);
    CHECK(tuning_cents(&t, 6) == 1900.0f);
    CHECK(tuning_cents(&t, 8) == 1100.0f);
    CHECK(tuning_cents(&t, -2) == -1300.0f);
    CHECK(tuning_cents(&t, -5) == -1200.0f);
    CHECK(t.sorted[0] == 0.0f);
    CHECK(t.sorted[1] == 100.0f);
    CHECK(t.sorted[2] == 200.0f);
    CHECK(t.sorted[3] == 700.0f);
    CHECK(t.sorted[4] == 1100.0f);

    /* two notes of one pitch; notes that are the first note again, one of
     * them by less than a float tells apart */
    CHECK(tuning_set(&t, same, 3));
    CHECK(sound(&t));
    CHECK(t.sorted[1] == 600.0f && t.sorted[2] == 600.0f);
    CHECK(tuning_set(&t, round, 4));
    CHECK(sound(&t));
    CHECK(t.sorted[1] == 0.0f && t.sorted[2] == 0.0f && t.sorted[3] == 0.0f);

    /* from its own notes, one of them changed */
    CHECK(tuning_set(&t, just, 7));
    t.cents[0] = 150.0f;
    CHECK(tuning_set(&t, t.cents, 7));
    CHECK(sound(&t));
    CHECK(t.sorted[1] == 150.0f && t.sorted[2] == 386.314f);

    for (int i = 0; i <= TUNING_MAX; i++)
        many[i] = (float)(TUNING_MAX + 1 - i);      /* downward, but for the last */
    many[TUNING_MAX - 1] = 1000.0f;
    CHECK(tuning_set(&t, many, TUNING_MAX));
    CHECK(sound(&t));
    CHECK(t.sorted[1] == 3.0f && t.sorted[TUNING_MAX - 1] == (float)(TUNING_MAX + 1));

    untouched(&t);
    CHECK(!tuning_set(&t, just, 0));
    CHECK(!tuning_set(&t, just, -1));
    CHECK(!tuning_set(&t, many, TUNING_MAX + 1));
    bad[2] = 0.0f;
    CHECK(!tuning_set(&t, bad, 3));             /* no period */
    bad[2] = -1200.0f;
    CHECK(!tuning_set(&t, bad, 3));
    bad[2] = 0.009f;
    CHECK(!tuning_set(&t, bad, 3));
    bad[2] = NAN;
    CHECK(!tuning_set(&t, bad, 3));
    bad[2] = INFINITY;
    CHECK(!tuning_set(&t, bad, 3));
    bad[2] = 100001.0f;
    CHECK(!tuning_set(&t, bad, 3));
    bad[2] = 1200.0f;
    bad[0] = NAN;
    CHECK(!tuning_set(&t, bad, 3));
    bad[0] = -100001.0f;
    CHECK(!tuning_set(&t, bad, 3));
    bad[0] = 100.0f;
    bad[1] = -INFINITY;
    CHECK(!tuning_set(&t, bad, 3));
    CHECK(is_untouched(&t));
    bad[1] = -100000.0f;                        /* as far as a note may be */
    bad[2] = 100000.0f;
    CHECK(tuning_set(&t, bad, 3));
    CHECK(sound(&t));
}

/* The nearest pitch by trying every one of them, some periods either way. */
static double nearest_plainly(const tuning_t *t, double cents)
{
    const double period = (double)t->cents[t->n - 1];
    const double q0 = floor(cents / period);
    double best = 0.0, d = -1.0;

    for (int q = -2; q <= 2; q++)
        for (int i = 0; i < t->n; i++) {
            double p = (q0 + q) * period + (double)t->sorted[i];
            double e = fabs(p - cents);

            if (d < 0.0 || e < d || (e == d && p < best)) {
                d = e;
                best = p;
            }
        }
    return best;
}

/* `got` is a pitch of the tuning, and none is nearer to `cents` by more
 * than `tol`. Where two are all but as near, a float's rounding may choose
 * either, and either is right. */
static bool as_near(const tuning_t *t, double got, double cents, double tol)
{
    return about(nearest_plainly(t, got), got, tol) &&
           fabs(got - cents) <= fabs(nearest_plainly(t, cents) - cents) + tol;
}

static void the_nearest_pitch(void)
{
    static const float mixed[5] = {700.0f, 200.0f, -100.0f, 1300.0f, 1200.0f};
    static const float one[1] = {1200.0f};
    tuning_t t;

    CHECK(tuning_equal(&t, 12, 1200.0f));
    CHECK(tuning_nearest(&t, 0.0f) == 0.0f);
    CHECK(tuning_nearest(&t, 49.0f) == 0.0f);
    CHECK(tuning_nearest(&t, 51.0f) == 100.0f);
    CHECK(tuning_nearest(&t, 50.0f) == 0.0f);           /* as near to both: the lower */
    CHECK(tuning_nearest(&t, 150.0f) == 100.0f);
    CHECK(tuning_nearest(&t, 1150.0f) == 1100.0f);
    CHECK(tuning_nearest(&t, 1151.0f) == 1200.0f);
    CHECK(tuning_nearest(&t, 1199.0f) == 1200.0f);
    CHECK(tuning_nearest(&t, 1200.0f) == 1200.0f);
    CHECK(tuning_nearest(&t, -1.0f) == 0.0f);
    CHECK(tuning_nearest(&t, -49.0f) == 0.0f);
    CHECK(tuning_nearest(&t, -50.0f) == -100.0f);
    CHECK(tuning_nearest(&t, -51.0f) == -100.0f);
    CHECK(tuning_nearest(&t, -1250.0f) == -1300.0f);
    CHECK(tuning_nearest(&t, 1901.955f) == 1900.0f);    /* the third partial */
    CHECK(tuning_nearest(&t, 2786.314f) == 2800.0f);    /* the fifth */
    CHECK(tuning_nearest(&t, 3368.826f) == 3400.0f);    /* the seventh */
    CHECK(tuning_nearest(&t, 98765.4f) == 98800.0f);
    /* what is no pitch, or further off than any is, makes nothing worse */
    CHECK(isnan(tuning_nearest(&t, NAN)));
    CHECK(tuning_nearest(&t, INFINITY) == INFINITY);
    CHECK(tuning_nearest(&t, -INFINITY) == -INFINITY);
    CHECK(tuning_nearest(&t, 3e38f) > 2.9e38f);
    CHECK(tuning_nearest(&t, -3e38f) < -2.9e38f);
    CHECK(tuning_nearest(&t, 1e-30f) == 0.0f);
    CHECK(tuning_nearest(&t, -1e-30f) == 0.0f);

    CHECK(tuning_equal(&t, 13, 1200.0f));
    CHECK(about(tuning_nearest(&t, 1901.955f), 21.0 * 1200.0 / 13.0, 1e-3));
    CHECK(about(tuning_nearest(&t, 2786.314f), 30.0 * 1200.0 / 13.0, 1e-3));
    CHECK(tuning_equal(&t, 5, 1200.0f));
    CHECK(tuning_nearest(&t, 1901.955f) == 1920.0f);
    CHECK(tuning_nearest(&t, 2786.314f) == 2880.0f);
    CHECK(tuning_nearest(&t, 3368.826f) == 3360.0f);

    /* steps that are not equal */
    CHECK(tuning_set(&t, just, 7));
    CHECK(tuning_nearest(&t, 968.826f) == 884.359f);
    CHECK(about(tuning_nearest(&t, 3368.826f), 3284.359, 1e-3));
    CHECK(tuning_nearest(&t, 1150.0f) == 1200.0f);      /* the next period's first note */
    CHECK(tuning_nearest(&t, -50.0f) == 0.0f);
    CHECK(about(tuning_nearest(&t, -150.0f), -111.731, 1e-3));
    CHECK(tuning_nearest(&t, 700.0f) == 701.955f);
    CHECK(tuning_set(&t, mixed, 5));
    CHECK(tuning_nearest(&t, 1000.0f) == 1100.0f);
    CHECK(tuning_nearest(&t, 450.0f) == 200.0f);        /* 200 and 700 are as near */
    CHECK(tuning_nearest(&t, 451.0f) == 700.0f);
    CHECK(tuning_nearest(&t, 1160.0f) == 1200.0f);
    CHECK(tuning_set(&t, one, 1));
    CHECK(tuning_nearest(&t, 700.0f) == 1200.0f);
    CHECK(tuning_nearest(&t, 600.0f) == 0.0f);
    CHECK(tuning_nearest(&t, -601.0f) == -1200.0f);

    /* a period that is next to nothing */
    CHECK(tuning_equal(&t, 2, TUNING_PERIOD_MIN));
    CHECK(about(tuning_nearest(&t, 1234.567f), 1234.567, 0.003));

    /* any tuning, any pitch: what trying them all finds, and where the
     * numbers are whole ones, so that nothing is rounded, the lower of two
     * that are as near */
    seed = 7;
    for (int round = 0; round < 300; round++) {
        float c[24];
        int n = 1 + (int)rnd(24);

        for (int i = 0; i < n; i++)
            c[i] = (float)rnd(30000) * 0.1f - 900.0f;
        c[n - 1] = 50.0f + (float)rnd(20000) * 0.1f;
        if (round % 3 == 0)
            for (int i = 0; i < n; i++)             /* whole numbers: many are as near */
                c[i] = (float)(10 * (int)(c[i] / 10.0f));
        CHECK(tuning_set(&t, c, n));
        CHECK(sound(&t));
        for (int i = 0; i < 200; i++) {
            float x = round % 3 ? (float)rnd(200000) * 0.05f - 5000.0f
                                : (float)(5 * (int)rnd(2000)) - 5000.0f;
            double got = (double)tuning_nearest(&t, x);

            CHECK(as_near(&t, got, (double)x, 2e-3));
            if (round % 3 == 0)
                CHECK(got == nearest_plainly(&t, (double)x));
        }
    }
}

/* A ratio in cents. */
static float cents_of(double ratio)
{
    return (float)(1200.0 * log2(ratio));
}

static void partials_moved(void)
{
    tuning_t t;

    CHECK(tuning_equal(&t, 12, 1200.0f));
    /* the octaves stand where they stood, to the last bit */
    CHECK(tuning_match(&t, 0.0f, 0.0f, 1.0f) == 0.0f);
    CHECK(tuning_match(&t, 0.0f, 1200.0f, 1.0f) == 1200.0f);
    CHECK(tuning_match(&t, 0.0f, 2400.0f, 1.0f) == 2400.0f);
    CHECK(tuning_match(&t, 0.0f, 4800.0f, 1.0f) == 4800.0f);
    CHECK(tuning_match(&t, 0.0f, -1200.0f, 1.0f) == -1200.0f);
    /* the third partial is 2 cents above a note, the fifth 14 under one,
     * the seventh 31 under */
    CHECK(tuning_match(&t, 0.0f, cents_of(3.0), 1.0f) == 1900.0f);
    CHECK(tuning_match(&t, 0.0f, cents_of(5.0), 1.0f) == 2800.0f);
    CHECK(tuning_match(&t, 0.0f, cents_of(7.0), 1.0f) == 3400.0f);
    CHECK(tuning_match(&t, 0.0f, cents_of(0.75), 1.0f) == -500.0f);
    CHECK(tuning_match(&t, 0.0f, cents_of(2.76), 1.0f) == 1800.0f);
    /* and so they are from every note of it, below the first too */
    for (int i = -30; i <= 30; i++) {
        CHECK(tuning_match(&t, 100.0f * (float)i, cents_of(3.0), 1.0f) == 1900.0f);
        CHECK(tuning_match(&t, 100.0f * (float)i, cents_of(7.0), 1.0f) == 3400.0f);
    }
    /* a note between two of the tuning's: as from the nearer of them */
    CHECK(tuning_match(&t, 730.0f, cents_of(7.0), 1.0f) == 3400.0f);
    CHECK(tuning_match(&t, 751.0f, cents_of(7.0), 1.0f) == 3400.0f);

    /* none of the way, half of it, more than all of it */
    CHECK(tuning_match(&t, 0.0f, cents_of(7.0), 0.0f) == cents_of(7.0));
    CHECK(tuning_match(&t, 300.0f, 1234.5f, 0.0f) == 1234.5f);
    CHECK(tuning_match(&t, 0.0f, cents_of(7.0), -1.0f) == cents_of(7.0));
    CHECK(tuning_match(&t, 0.0f, cents_of(7.0), NAN) == cents_of(7.0));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(7.0), 0.5f), 3368.826 + 15.587, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(7.0), 0.25f), 3368.826 + 7.7935, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(7.0), 0.999f), 3400.0 - 0.0312, 1e-3));
    CHECK(tuning_match(&t, 0.0f, cents_of(7.0), 2.0f) == 3400.0f);
    CHECK(tuning_match(&t, 0.0f, cents_of(7.0), INFINITY) == 3400.0f);

    /* what is no pitch */
    CHECK(isnan(tuning_match(&t, 0.0f, NAN, 1.0f)));
    CHECK(isnan(tuning_match(&t, 0.0f, NAN, 0.5f)));
    CHECK(isnan(tuning_match(&t, 0.0f, NAN, 0.0f)));

    CHECK(tuning_equal(&t, 13, 1200.0f));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(3.0), 1.0f), 21.0 * 1200.0 / 13.0, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(5.0), 1.0f), 30.0 * 1200.0 / 13.0, 1e-3));
    CHECK(tuning_match(&t, 0.0f, 1200.0f, 1.0f) == 1200.0f);
    for (int i = -20; i <= 20; i++) {
        float at = tuning_cents(&t, i);

        CHECK(about(tuning_match(&t, at, cents_of(3.0), 1.0f), 21.0 * 1200.0 / 13.0, 1e-3));
        CHECK(about(tuning_match(&t, at, 1200.0f, 1.0f), 1200.0, 1e-3));
    }
    CHECK(tuning_equal(&t, 5, 1200.0f));
    CHECK(tuning_match(&t, 0.0f, cents_of(5.0), 1.0f) == 2880.0f);      /* 94 cents up */
    CHECK(tuning_match(&t, 0.0f, cents_of(3.0), 1.0f) == 1920.0f);
    CHECK(tuning_match(&t, 480.0f, cents_of(7.0), 1.0f) == 3360.0f);

    /* thirteen steps to 3/1: the third partial is at home, the second is not */
    CHECK(tuning_equal(&t, 13, 1901.955f));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(3.0), 1.0f), 1901.955, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(9.0), 1.0f), 3803.910, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, 1200.0f, 1.0f), 8.0 * 1901.955 / 13.0, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(7.0), 1.0f), 23.0 * 1901.955 / 13.0, 1e-3));

    /* Steps that are not equal: each note's partials go to the pitches
     * there are above that note. From the first note of a just scale the
     * third and fifth partials are at home and the seventh goes down to
     * 5/3. From its second note, 9/8, the third partial would be 27/16,
     * which the scale has not: it goes down to 5/3 as well. From its third
     * note, 5/4, the third partial is 15/8, which it has. */
    CHECK(tuning_set(&t, just, 7));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(3.0), 1.0f), 1901.955, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(5.0), 1.0f), 2786.314, 1e-3));
    CHECK(about(tuning_match(&t, 0.0f, cents_of(7.0), 1.0f), 3284.359, 1e-3));
    CHECK(about(tuning_match(&t, 203.910f, cents_of(3.0), 1.0f), 2084.359 - 203.910, 1e-3));
    CHECK(about(tuning_match(&t, 386.314f, cents_of(3.0), 1.0f), 1901.955, 1e-3));
    CHECK(about(tuning_match(&t, 1403.910f, cents_of(3.0), 1.0f), 2084.359 - 203.910, 1e-3));
    CHECK(about(tuning_match(&t, -996.090f, cents_of(3.0), 1.0f), 2084.359 - 203.910, 1e-3));
    /* a note that the scale has not: as from the nearest that it has, and
     * part of the way is counted from where the partial was */
    CHECK(about(tuning_match(&t, 215.0f, cents_of(3.0), 1.0f), 2084.359 - 203.910, 1e-3));
    CHECK(about(tuning_match(&t, 190.0f, cents_of(3.0), 1.0f), 2084.359 - 203.910, 1e-3));
    CHECK(about(tuning_match(&t, 215.0f, cents_of(3.0), 0.5f), 1901.955 - 21.506 / 2.0, 1e-3));

    /* Moved all the way, a partial stands on a pitch of the tuning, as far
     * above the note's own pitch as it is said to be, and that is the pitch
     * that was nearest; part of the way, it is between where it was and
     * there. */
    seed = 11;
    for (int round = 0; round < 200; round++) {
        float c[16];
        int n = 1 + (int)rnd(16);

        for (int i = 0; i < n; i++)
            c[i] = (float)rnd(24000) * 0.1f;
        c[n - 1] = 100.0f + (float)rnd(20000) * 0.1f;
        CHECK(tuning_set(&t, c, n));
        for (int i = 0; i < 50; i++) {
            float at = tuning_cents(&t, (int)rnd(40) - 20);
            float off = at + (float)rnd(2000) * 0.01f - 10.0f;
            float was = (float)rnd(60000) * 0.1f - 1200.0f;
            float all = tuning_match(&t, at, was, 1.0f);
            float part = tuning_match(&t, at, was, 0.25f);
            double home = (double)tuning_nearest(&t, off);

            CHECK(as_near(&t, (double)at + (double)all, (double)at + (double)was, 0.02));
            CHECK(about(part, (double)was + 0.25 * ((double)all - (double)was), 0.02));
            /* all of the way is the pitch itself, not one that sums have rounded */
            CHECK(tuning_match(&t, 0.0f, was, 1.0f) == tuning_nearest(&t, was));
            CHECK(as_near(&t, home + (double)tuning_match(&t, off, was, 1.0f),
                          home + (double)was, 0.02));
        }
    }
}

static const char a_file[] =
    "! mine.scl\n"
    "!\n"
    "Just major, and the seventh partial\n"
    " 8\n"
    "!\n"
    " 9/8\n"
    " 5/4 E\n"
    " 498.045 cents\n"
    " 3/2\n"
    "! a line in between that is not a note\n"
    " 5/3\n"
    " 7/4   the seventh partial\n"
    " 15/8\n"
    " 2\n";

static const double a_file_cents[8] = {203.910, 386.314, 498.045, 701.955, 884.359, 968.826,
                                       1088.269, 1200.0};

static void a_scale_file(void)
{
    char said[64];
    tuning_t t;
    int line = -1;

    untouched(&t);
    CHECK_EQ(scl(&t, a_file, said, sizeof said, &line), SCL_OK);
    CHECK_EQ(line, 0);
    CHECK(!strcmp(said, "Just major, and the seventh partial"));
    CHECK_EQ(t.n, 8);
    CHECK(sound(&t));
    for (int i = 0; i < 8; i++)
        CHECK(about(tuning_cents(&t, i + 1), a_file_cents[i], 1e-3));
    CHECK(tuning_cents(&t, 8) == 1200.0f);
    CHECK(about(tuning_cents(&t, 14), 2168.826, 1e-3));

    /* nothing need be told about it, and where there is no room nothing is */
    untouched(&t);
    CHECK_EQ(scl(&t, a_file, NULL, 0, NULL), SCL_OK);
    CHECK_EQ(t.n, 8);
    CHECK_EQ(scl(&t, a_file, NULL, 10, NULL), SCL_OK);
    strcpy(said, "as it was");
    CHECK_EQ(scl(&t, a_file, said, 0, NULL), SCL_OK);
    CHECK(!strcmp(said, "as it was"));
}

/* A file of two notes whose first is `note`: that note in cents, or NAN if
 * the file is refused, which must then be for that line. */
static double one_note(const char *note)
{
    char text[600];
    tuning_t t;
    int line = -1;
    scl_error_t e;

    untouched(&t);
    snprintf(text, sizeof text, "two notes\n2\n%s\n2400.0\n", note);
    e = scl(&t, text, NULL, 0, &line);
    if (e == SCL_OK) {
        CHECK_EQ(line, 0);
        CHECK(sound(&t));
        return (double)tuning_cents(&t, 1);
    }
    CHECK_EQ(e, SCL_BAD_PITCH);
    CHECK_EQ(line, 3);
    CHECK(is_untouched(&t));
    return NAN;
}

static void the_lines_of_a_note(void)
{
    static const char *const no_notes[] = {
        "", " ", "\t", "abc", "x 3/2", "-5/4", "-5", "+5/4", "+5", "3/", "/2", "3/0", "0/3", "0",
        "0/0", ".", "-.", "+.", "- 5.0", "3/2/2", "3/2.5", "3/-2", "3 /2", "3/ 2", "3 / 2",
        "3\t/2", "cents 100.0", "#100.0", "/", "-", "--5.0",
    };
    char big[405];

    /* the lines the format's own page gives as right */
    CHECK(about(one_note("81/64"), 407.820, 1e-3));
    CHECK(about(one_note("408.0"), 408.0, 1e-4));
    CHECK(about(one_note("408."), 408.0, 1e-4));
    CHECK(about(one_note("5"), 2786.314, 1e-3));
    CHECK(about(one_note("-5.0"), -5.0, 1e-6));
    CHECK(about(one_note("10/20"), -1200.0, 1e-4));
    CHECK(about(one_note("100.0 cents"), 100.0, 1e-5));
    CHECK(about(one_note(" 100.0 C#"), 100.0, 1e-5));
    CHECK(about(one_note(" 5/4   E\\"), 386.314, 1e-3));

    /* and more */
    CHECK(about(one_note(".5"), 0.5, 1e-6));
    CHECK(about(one_note("0.0"), 0.0, 1e-9));
    CHECK(about(one_note("-.25"), -0.25, 1e-6));
    CHECK(about(one_note("+3.5"), 3.5, 1e-6));
    CHECK(about(one_note("\t 3/2"), 701.955, 1e-3));
    CHECK(about(one_note("3/2\t! a fifth"), 701.955, 1e-3));
    CHECK(about(one_note("3/2!"), 701.955, 1e-3));
    CHECK(about(one_note("3/2 /2"), 701.955, 1e-3));
    CHECK(about(one_note("3 2"), 1901.955, 1e-3));
    CHECK(about(one_note("3 halves / 2"), 1901.955, 1e-3));
    CHECK(about(one_note("100.0cents"), 100.0, 1e-5));
    CHECK(about(one_note("1/1"), 0.0, 1e-9));
    CHECK(about(one_note("1"), 0.0, 1e-9));
    CHECK(about(one_note("007/004"), 968.826, 1e-3));
    CHECK(about(one_note("1234.5678"), 1234.5678, 2e-4));
    CHECK(about(one_note("0.001"), 0.001, 1e-7));
    CHECK(about(one_note("701.9550008653874178"), 701.955, 1e-4));
    CHECK(about(one_note("1200.000000000000000000000000000000000000000000001"), 1200.0, 1e-4));
    CHECK(about(one_note("0000000000000000000000000000000000000000700.5"), 700.5, 1e-4));
    /* four hundred figures after the point: more than a number can be told
     * to, and it is the number still */
    memcpy(big, "100.", 4);
    memset(big + 4, '3', sizeof big - 5);
    big[sizeof big - 1] = 0;
    CHECK(about(one_note(big), 100.3333, 1e-3));
    memset(big + 4, '0', sizeof big - 5);
    big[sizeof big - 2] = '1';
    CHECK(about(one_note(big), 100.0, 1e-5));
    /* whole numbers as large as 2^31 - 1, which every reader must take, and larger */
    CHECK(about(one_note("2147483647/1073741824"), 1200.0, 1e-4));
    CHECK(about(one_note("2147483647/2147483646"), 0.0, 1e-5));
    CHECK(one_note("2147483647/2147483646") > 0.0);
    CHECK(about(one_note("8589934592/4294967296"), 1200.0, 1e-4));
    CHECK(about(one_note("3000000000000000000000000000000/2000000000000000000000000000000"),
                701.955, 1e-3));

    for (size_t i = 0; i < sizeof no_notes / sizeof no_notes[0]; i++)
        CHECK(isnan(one_note(no_notes[i])));

    /* A number with hundreds of figures is a number still, but no note:
     * the file is refused for what its notes come to, not for a line. */
    for (int kind = 0; kind < 4; kind++) {
        char text[900];
        tuning_t t;
        int line = -1;

        memset(big, '9', sizeof big - 1);
        big[sizeof big - 1] = 0;
        snprintf(text, sizeof text, "two notes\n2\n%s%s%s\n2400.0\n", kind == 2 ? "7/" : "", big,
                 kind == 0 ? "" : kind == 1 ? "/7" : kind == 2 ? "" : ".0");
        untouched(&t);
        CHECK_EQ(scl(&t, text, NULL, 0, &line), SCL_BAD_NOTES);
        CHECK_EQ(line, 4);
        CHECK(is_untouched(&t));
    }
}

/* A file that must be refused, for this and at this line. */
static void refused(const char *text, scl_error_t why, int at)
{
    char said[16] = "as it was";
    tuning_t t;
    int line = -1;

    untouched(&t);
    CHECK_EQ(scl(&t, text, said, sizeof said, &line), why);
    CHECK_EQ(line, at);
    CHECK(is_untouched(&t));
    CHECK(!strcmp(said, "as it was"));
}

static void files_refused(void)
{
    char text[64];

    refused("", SCL_NO_COUNT, 1);
    refused("! nothing but\n! lines to pass over\n", SCL_NO_COUNT, 3);
    refused("what it is\n", SCL_NO_COUNT, 2);
    refused("what it is", SCL_NO_COUNT, 2);
    refused("what it is\n! and\n", SCL_NO_COUNT, 3);
    refused("what it is\ntwelve\n", SCL_NO_COUNT, 2);
    refused("what it is\n\n3/2\n2/1\n", SCL_NO_COUNT, 2);
    refused("what it is\n-2\n3/2\n2/1\n", SCL_NO_COUNT, 2);
    refused("what it is\n2.0\n3/2\n2/1\n", SCL_NO_COUNT, 2);
    refused("what it is\n2notes\n3/2\n2/1\n", SCL_NO_COUNT, 2);
    refused("2\n3/2\n2/1\n", SCL_NO_COUNT, 2);      /* the count is taken for what it is */

    refused("what it is\n0\n", SCL_NO_NOTES, 2);
    refused("what it is\n 000 \n2/1\n", SCL_NO_NOTES, 2);

    snprintf(text, sizeof text, "what it is\n%d\n2/1\n", TUNING_MAX + 1);
    refused(text, SCL_TOO_MANY, 2);
    refused("what it is\n99999999999999999999999999\n2/1\n", SCL_TOO_MANY, 2);

    refused("what it is\n3\n9/8\n3/2\n", SCL_TOO_SHORT, 5);
    refused("what it is\n3\n9/8\n3/2", SCL_TOO_SHORT, 5);
    refused("what it is\n3\n", SCL_TOO_SHORT, 3);
    refused("what it is\n3", SCL_TOO_SHORT, 3);
    refused("what it is\n3\n9/8\n! 3/2\n! 2/1\n", SCL_TOO_SHORT, 6);

    refused("what it is\n3\n9/8\nthree halves\n2/1\n", SCL_BAD_PITCH, 4);
    refused("what it is\n3\n9/8\n\n3/2\n2/1\n", SCL_BAD_PITCH, 4);   /* an empty line is no note */
    refused("what it is\n3\n9/8\n3/2\n-2/1\n", SCL_BAD_PITCH, 5);
    refused("! a\n! b\nwhat it is\n! c\n3\n! d\n9/8\n! e\nx\n", SCL_BAD_PITCH, 9);

    refused("what it is\n2\n3/2\n1/1\n", SCL_BAD_NOTES, 4);         /* no period */
    refused("what it is\n2\n3/2\n1/2\n", SCL_BAD_NOTES, 4);
    refused("what it is\n2\n3/2\n-1200.0\n", SCL_BAD_NOTES, 4);
    refused("what it is\n2\n3/2\n0.009\n", SCL_BAD_NOTES, 4);
    refused("what it is\n2\n100000.5\n1200.0\n", SCL_BAD_NOTES, 4);
    refused("what it is\n2\n-100000.5\n1200.0\n", SCL_BAD_NOTES, 4);
    refused("what it is\n2\n3/2\n100000.5\n", SCL_BAD_NOTES, 4);
}

static void how_a_file_may_look(void)
{
    static const char *const ends[4] = {"\n", "\r\n", "\r", "\n"};
    char text[5000], said[64];
    tuning_t t;
    int line;
    size_t at;

    /* lines that end as on Unix, on Windows and on an old Mac; and a last
     * line that does not end */
    for (int kind = 0; kind < 4; kind++) {
        const char *e = ends[kind];

        snprintf(text, sizeof text, "! mine.scl%s!%sThree notes%s3%s!%s5/4%s3/2%s2/1%s", e, e, e,
                 e, e, e, e, kind == 3 ? "" : e);
        untouched(&t);
        line = -1;
        CHECK_EQ(scl(&t, text, said, sizeof said, &line), SCL_OK);
        CHECK_EQ(line, 0);
        CHECK(!strcmp(said, "Three notes"));
        CHECK_EQ(t.n, 3);
        CHECK(about(tuning_cents(&t, 1), 386.314, 1e-3));
        CHECK(about(tuning_cents(&t, 2), 701.955, 1e-3));
        CHECK(tuning_cents(&t, 3) == 1200.0f);
    }
    /* a line wrong in a file of each kind: the line's number is the same */
    for (int kind = 0; kind < 3; kind++) {
        const char *e = ends[kind];

        snprintf(text, sizeof text, "! mine.scl%s!%sThree notes%s3%s!%s5/4%sx%s2/1%s", e, e, e, e,
                 e, e, e, e);
        CHECK_EQ(scl(&t, text, NULL, 0, &line), SCL_BAD_PITCH);
        CHECK_EQ(line, 7);
    }

    /* what comes after the last note is not looked at */
    CHECK_EQ(scl(&t, "x\n2\n3/2\n2/1\nand\n\nwhatever else\n-1/0\n", NULL, 0, &line), SCL_OK);
    CHECK_EQ(t.n, 2);
    CHECK_EQ(scl(&t, "x\n1\n2/1", NULL, 0, &line), SCL_OK);
    CHECK_EQ(t.n, 1);

    /* the line that says what it is: empty, blanks around it, letters that
     * are not ASCII's, longer than there is room for */
    strcpy(said, "as it was");
    CHECK_EQ(scl(&t, "\n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, ""));
    CHECK_EQ(scl(&t, "! x.scl\n\n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, ""));
    CHECK_EQ(scl(&t, " \t  Blanks around it \t \n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, "Blanks around it"));
    CHECK_EQ(scl(&t, " \t \n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, ""));
    CHECK_EQ(scl(&t, "Fokker\xe9s\x01 12\x7f\n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, "Fokker?s? 12?"));
    CHECK_EQ(scl(&t, "0123456789abcdefghij\n1\n2/1\n", said, 8, NULL), SCL_OK);
    CHECK(!strcmp(said, "0123456"));
    said[1] = 'x';
    CHECK_EQ(scl(&t, "0123456789abcdefghij\n1\n2/1\n", said, 1, NULL), SCL_OK);
    CHECK(said[0] == 0 && said[1] == 'x');
    /* a line that begins with `!` only after a blank is not passed over */
    CHECK_EQ(scl(&t, " ! this says what it is\n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, "! this says what it is"));

    /* the line that says how many */
    CHECK_EQ(scl(&t, "x\n \t 2 \t \n3/2\n2/1\n", NULL, 0, NULL), SCL_OK);
    CHECK_EQ(t.n, 2);
    CHECK_EQ(scl(&t, "x\n2 notes\n3/2\n2/1\n", NULL, 0, NULL), SCL_OK);
    CHECK_EQ(t.n, 2);
    CHECK_EQ(scl(&t, "x\n002\n3/2\n2/1\n", NULL, 0, NULL), SCL_OK);
    CHECK_EQ(t.n, 2);

    /* three bytes before the text, as an editor leaves them that writes UTF-8 */
    CHECK_EQ(scl(&t, "\xef\xbb\xbf! mine.scl\nMarked\n1\n2/1\n", said, sizeof said, NULL), SCL_OK);
    CHECK(!strcmp(said, "Marked"));
    CHECK_EQ(t.n, 1);

    /* as many notes as there may be */
    at = (size_t)snprintf(text, sizeof text, "many\n%d\n", TUNING_MAX);
    for (int i = 1; i <= TUNING_MAX; i++)
        at += (size_t)snprintf(text + at, sizeof text - at, "%d/%d\n", TUNING_MAX + i, TUNING_MAX);
    CHECK_EQ(scl(&t, text, NULL, 0, &line), SCL_OK);
    CHECK_EQ(t.n, TUNING_MAX);
    CHECK(sound(&t));
    CHECK(tuning_cents(&t, TUNING_MAX) == 1200.0f);
    CHECK(about(tuning_cents(&t, TUNING_MAX / 2), 1200.0 * log2(1.5), 1e-3));
}

/* A file cut off after any number of its bytes, and held in just so many:
 * nothing beyond them is read (the build's checks would say), and what is
 * taken is a tuning. */
static void not_a_byte_too_far(void)
{
    char file[2 * sizeof a_file];

    /* as it is, and with lines that end in two bytes, so that a file is cut
     * between the two as well */
    for (int kind = 0; kind < 2; kind++) {
        size_t len = 0;
        int taken = 0;

        for (const char *p = a_file; *p; p++) {
            if (*p == '\n' && kind)
                file[len++] = '\r';
            file[len++] = *p;
        }
        for (size_t n = 0; n <= len; n++) {
            char *copy = malloc(n ? n : 1);
            char *said = malloc(5);
            tuning_t t;
            int line = -1;
            scl_error_t e;

            memcpy(copy, file, n);
            untouched(&t);
            e = tuning_scl(&t, copy, n, said, 5, &line);
            if (e == SCL_OK) {
                taken++;
                CHECK(sound(&t));
                CHECK_EQ(t.n, 8);
                CHECK(!strcmp(said, "Just"));
            } else {
                CHECK(is_untouched(&t));
                CHECK(line >= 1);
            }
            free(copy);
            free(said);
        }
        CHECK_EQ(taken, kind ? 3 : 2);          /* all of it, or all but the last line's end */
    }
}

static void anything_at_all(void)
{
    static const char letters[] = "0123456789//..\n\n\n\r!  -+\tx";
    int taken = 0;

    seed = 3;
    for (int round = 0; round < 60000; round++) {
        char text[160], said[12];
        size_t n = rnd(sizeof text);
        tuning_t t;
        int line = -1;
        scl_error_t e;

        if (round % 4 == 0) {
            for (size_t i = 0; i < n; i++)
                text[i] = (char)rnd(256);
        } else {
            /* something like a file, and then a few of its bytes changed */
            size_t at = (size_t)snprintf(text, sizeof text, "%s\n%u\n", rnd(2) ? "x" : "",
                                         1 + rnd(6));
            while (at + 24 < sizeof text && rnd(8)) {
                unsigned kind = rnd(4);

                if (kind == 0)
                    at += (size_t)snprintf(text + at, sizeof text - at, "%u.%u\n", rnd(3000),
                                           rnd(1000));
                else if (kind == 1)
                    at += (size_t)snprintf(text + at, sizeof text - at, " %u/%u\n", 1 + rnd(99),
                                           1 + rnd(50));
                else if (kind == 2)
                    at += (size_t)snprintf(text + at, sizeof text - at, "%u\n", 2 + rnd(3));
                else
                    at += (size_t)snprintf(text + at, sizeof text - at, "! %u\n", rnd(100));
            }
            n = at;
            for (unsigned k = rnd(4); k > 0 && n > 0; k--)
                text[rnd((unsigned)n)] = letters[rnd(sizeof letters - 1)];
        }
        untouched(&t);
        memset(said, 0x5a, sizeof said);
        e = tuning_scl(&t, text, n, said, sizeof said, &line);
        if (e == SCL_OK) {
            taken++;
            CHECK(sound(&t));
            CHECK_EQ(line, 0);
            CHECK(memchr(said, 0, sizeof said) != NULL);
            /* and what it is can be used */
            CHECK(isfinite(tuning_cents(&t, (int)rnd(2000) - 1000)));
            CHECK(isfinite(tuning_nearest(&t, (float)rnd(10000) - 5000.0f)));
            CHECK(isfinite(tuning_match(&t, (float)rnd(10000) - 5000.0f, 1901.955f, 1.0f)));
        } else {
            CHECK(e >= SCL_NO_COUNT && e <= SCL_BAD_NOTES);
            CHECK(is_untouched(&t));
            CHECK(line >= 1);
            CHECK((unsigned char)said[0] == 0x5a);
        }
    }
    CHECK(taken > 5000);                        /* the test does try files that are right */
    CHECK(taken < 55000);                       /* and ones that are wrong */
}

int main(void)
{
    RUN(equal_steps);
    RUN(notes_one_by_one);
    RUN(the_nearest_pitch);
    RUN(partials_moved);
    RUN(a_scale_file);
    RUN(the_lines_of_a_note);
    RUN(files_refused);
    RUN(how_a_file_may_look);
    RUN(not_a_byte_too_far);
    RUN(anything_at_all);
    return T_DONE();
}
