/* The instrument with patches made of sines, and with a tuning: that the
 * voice of add.h is played as it is (test_add.c says what it is), that one
 * kind of patch follows the other, and that a tuning moves the partials of
 * the notes that begin under it, and only those. */
#include <math.h>
#include <string.h>

#include "synth.h"
#include "t.h"

#define PI      3.14159265358979323846
#define RATE    48000.0f
#define ONE     0.18            /* a voice at its loudest, in the output (VOICE_GAIN in common.h) */
#define WAVE    (10 * 48000)
#define FADE    (6 * FM_BLOCK)  /* how long a voice takes to be taken away, at this rate */

static float wave[WAVE], ref[WAVE];
static synth_t synth, twin;
static int at;                  /* how much of wave[] is played */

/* ------------------------------------------------------------ measuring --- */

/* How much of a tone of `f` Hz is in x[]: its amplitude, and its phase at
 * x[0] if asked for. */
static double tone(const float *x, int n, double f, double rate, double *phase)
{
    double re = 0.0, im = 0.0, sum = 0.0;
    double w = 2.0 * PI * f / rate;

    for (int i = 0; i < n; i++) {
        double h = 0.5 - 0.5 * cos(2.0 * PI * (i + 0.5) / n);

        re += h * x[i] * cos(w * i);
        im -= h * x[i] * sin(w * i);
        sum += h;
    }
    if (phase)
        *phase = atan2(im, re);
    return 2.0 * hypot(re, im) / sum;
}

/* The frequency of the tone in x[] that is near `f`: from how far its
 * phase has come between the first half and the second. */
static double pitch(const float *x, int n, double f, double rate)
{
    int h = n / 2;
    double p1, p2, d;

    tone(x, h, f, rate, &p1);
    tone(x + h, h, f, rate, &p2);
    d = p2 - p1 - 2.0 * PI * f * h / rate;
    d -= 2.0 * PI * floor(d / (2.0 * PI) + 0.5);
    return f + d * rate / (2.0 * PI * h);
}

static bool about(double a, double b, double tol)
{
    return fabs(a - b) <= tol;
}

static bool same(const float *a, const float *b, int n)
{
    for (int i = 0; i < n; i++)
        if (a[i] != b[i])
            return false;
    return true;
}

static bool all_zero(const float *x, int n)
{
    for (int i = 0; i < n; i++)
        if (x[i] != 0.0f)
            return false;
    return true;
}

static double hz(double note)
{
    return 440.0 * pow(2.0, (note - 69.0) / 12.0);
}

/* A frequency so many cents above another. */
static double above(double f, double cents)
{
    return f * pow(2.0, cents / 1200.0);
}

/* How loud the tone of `f` Hz is in the last `dur` seconds that were played. */
static double loud(double f, double dur)
{
    int n = (int)(dur * RATE + 0.5);

    return tone(wave + at - n, n, f, RATE, NULL);
}

/* And the frequency of the one that is near `f` there. */
static double found(double f, double dur)
{
    int n = (int)(dur * RATE + 0.5);

    return pitch(wave + at - n, n, f, RATE);
}

/* -------------------------------------------------------------- playing --- */

/* The first n whole multiples of the note, as loud as each other: up at
 * once, staying while the key is down, and gone as fast as a patch can go. */
static add_patch_t flat(int n)
{
    add_patch_t p;

    memset(&p, 0, sizeof p);
    strcpy(p.name, "TEST");
    p.partials = (uint8_t)n;
    for (int k = 0; k < n; k++)
        p.ratio[k] = (float)(k + 1);
    p.release = 10000.0f;
    return p;
}

/* A new instrument that has this patch. */
static void fresh(const add_patch_t *p)
{
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch_add(&synth, p));
    at = 0;
}

/* So many seconds more of it, into wave[]. */
static void run(double seconds)
{
    int n = (int)(seconds * RATE / FM_BLOCK + 0.5) * FM_BLOCK;

    CHECK(at + n <= WAVE);
    if (at + n > WAVE)
        return;
    synth_render(&synth, wave + at, NULL, n);
    at += n;
}

/* What one voice of sines makes by itself of the same strike, in ref[]:
 * n samples. Its key is pressed so far from the beginning. */
static void alone(const add_patch_t *p, float note, float velocity, float pressure,
                  const float *moved, int n)
{
    static add_program_t pr;
    static add_voice_t v;

    CHECK(add_program(&pr, p, RATE));
    add_voice_on(&v, &pr, note, velocity, moved);
    v.pressure_to = pressure;
    memset(ref, 0, (size_t)n * sizeof ref[0]);
    for (int i = 0; i + ADD_BLOCK <= n; i += ADD_BLOCK)
        add_voice_render(&v, &pr, ref + i, 1.0f, 1.0f);
}

/* ---------------------------------------------------- a patch of sines --- */

static void a_patch_of_sines_is_played(void)
{
    add_patch_t p = flat(4);

    p.vel_level = 12.0f;
    p.vel_tilt = 3.0f;
    fresh(&p);
    CHECK_EQ(synth_active(&synth), 0);
    synth_note_on(&synth, 1, 57.0f, 127.0f);
    CHECK_EQ(synth_active(&synth), 1);
    CHECK_EQ(synth_held(&synth), 1);
    run(0.5);
    alone(&p, 57.0f, 127.0f, 0.0f, NULL, at);
    CHECK(same(wave, ref, at));
    for (int k = 0; k < 4; k++) {       /* four that have one sine's power together */
        CHECK(about(loud(220.0 * (k + 1), 0.4), ONE / 2.0, ONE * 0.005));
        CHECK(about(found(220.0 * (k + 1), 0.4), 220.0 * (k + 1), 0.01));
    }

    synth_note_off(&synth, 1);
    CHECK_EQ(synth_active(&synth), 1);
    CHECK_EQ(synth_held(&synth), 0);
    run(0.05);                          /* it has died away, and its voice is free again */
    CHECK_EQ(synth_active(&synth), 0);
    CHECK(all_zero(wave + at - 480, 480));

    /* a softer strike, as the voice has it */
    at = 0;
    synth_note_on(&synth, 2, 64.5f, 40.0f);
    run(0.25);
    alone(&p, 64.5f, 40.0f, 0.0f, NULL, at);
    CHECK(same(wave, ref, at));
    CHECK(loud(hz(64.5), 0.2) < 0.5 * ONE / 2.0);

    /* every key up at once */
    synth_note_on(&synth, 3, 50.0f, 100.0f);
    run(0.05);
    CHECK_EQ(synth_held(&synth), 2);
    synth_all_off(&synth);
    CHECK_EQ(synth_held(&synth), 0);
    run(0.05);
    CHECK_EQ(synth_active(&synth), 0);
}

static void pressure_reaches_it(void)
{
    add_patch_t p = flat(1);

    p.press_level = 6.0f;
    fresh(&p);
    synth_note_on(&synth, 7, 69.0f, 127.0f);
    run(0.2);
    CHECK(about(loud(440.0, 0.1), ONE, ONE * 0.005));
    synth_pressure(&synth, 8, 1.0f);            /* another key: nothing */
    run(0.2);
    CHECK(about(loud(440.0, 0.1), ONE, ONE * 0.005));
    synth_pressure(&synth, 7, 1.0f);
    run(0.2);
    CHECK(about(loud(440.0, 0.1), ONE * pow(10.0, 6.0 / 20.0), ONE * 0.01));
    synth_pressure(&synth, 7, 0.5f);
    run(0.2);
    CHECK(about(loud(440.0, 0.1), ONE * pow(10.0, 3.0 / 20.0), ONE * 0.01));
    synth_pressure(&synth, 7, 7.0f);            /* more than all the way is all the way */
    run(0.2);
    CHECK(about(loud(440.0, 0.1), ONE * pow(10.0, 6.0 / 20.0), ONE * 0.01));

    /* the same from the first sample on, as the voice alone has it */
    fresh(&p);
    synth_note_on(&synth, 7, 69.0f, 127.0f);
    synth_pressure(&synth, 7, 0.75f);
    run(0.1);
    alone(&p, 69.0f, 127.0f, 0.75f, NULL, at);
    CHECK(same(wave, ref, at));

    /* a key that is up is not pressed: the note dies as one that never was */
    p.release = 60.0f;
    fresh(&p);
    synth_note_on(&synth, 7, 69.0f, 127.0f);
    synth_pressure(&synth, 7, 1.0f);
    run(0.2);
    synth_note_off(&synth, 7);
    run(0.5);
    CHECK(about(20.0 * log10(loud(440.0, 0.05) / ONE), -60.0 * 0.475, 0.3));
}

/* One kind of patch after the other: what sounds is faded out, the patch
 * changes when all is silent, and the notes that came meanwhile begin
 * then, with the new patch. */
static void one_kind_follows_the_other(void)
{
    add_patch_t p = flat(3);
    int began;

    p.press_level = 6.0f;
    CHECK(synth_init(&synth, RATE));
    at = 0;
    CHECK(synth_patch(&synth, &synth_patches[3]));      /* SINE: one carrier of the six */
    synth_note_on(&synth, 1, 69.0f, 127.0f);
    run(0.1);
    CHECK(about(loud(440.0, 0.05), ONE / 6.0, ONE * 0.01));

    CHECK(synth_patch_add(&synth, &p));
    synth_note_on(&synth, 2, 60.0f, 127.0f);
    synth_pressure(&synth, 2, 1.0f);            /* a note that waits is pressed already */
    began = at + FADE;
    run(0.3);
    CHECK(!all_zero(wave + began - FADE, FADE));        /* the FM note, going */
    CHECK(loud(440.0, 0.2) < 1e-4);
    alone(&p, 60.0f, 127.0f, 1.0f, NULL, at - began);
    CHECK(same(wave + began, ref, at - began));         /* and from then on the sines, alone */
    CHECK(loud(hz(60.0) * 3.0, 0.2) > ONE);
    CHECK_EQ(synth_active(&synth), 1);

    /* and back */
    CHECK(synth_patch(&synth, &synth_patches[3]));
    synth_note_on(&synth, 3, 69.0f, 127.0f);
    began = at + FADE;
    run(0.3);
    CHECK(!all_zero(wave + began - FADE, FADE));
    CHECK(loud(hz(60.0) * 3.0, 0.2) < 1e-4);
    CHECK(synth_init(&twin, RATE));
    CHECK(synth_patch(&twin, &synth_patches[3]));
    synth_note_on(&twin, 3, 69.0f, 127.0f);
    synth_render(&twin, ref, NULL, at - began);
    CHECK(same(wave + began, ref, at - began));
    CHECK(about(loud(440.0, 0.2), ONE / 6.0, ONE * 0.01));

    /* with nothing sounding the patch is changed at once, and a note begins at once */
    synth_all_off(&synth);
    run(0.5);
    CHECK_EQ(synth_active(&synth), 0);
    CHECK(synth_patch_add(&synth, &p));
    at = 0;
    synth_note_on(&synth, 4, 72.0f, 90.0f);
    run(0.1);
    alone(&p, 72.0f, 90.0f, 0.0f, NULL, at);
    CHECK(same(wave, ref, at));
}

/* A voice of sines that is taken away goes in a straight line, held or
 * let go, and what waited for it begins when it is gone. */
static void taken_away(void)
{
    add_patch_t p = flat(1);
    double most = 0.0;
    int began;

    fresh(&p);
    synth_note_on(&synth, 1, 69.0f, 127.0f);
    run(0.1);
    began = at;
    CHECK(synth_patch_add(&synth, &p));         /* the patch it has: what sounds goes all the same */
    run(0.1);
    alone(&p, 69.0f, 127.0f, 0.0f, NULL, at);
    for (int i = 0; i < FADE; i++)
        if (fabs(wave[began + i] - ref[began + i] * (1.0 - (double)i / FADE)) > 1e-6) {
            CHECK(fabs(wave[began + i] - ref[began + i] * (1.0 - (double)i / FADE)) <= 1e-6);
            break;
        }
    for (int i = FADE / 2; i < FADE / 2 + 55; i++)      /* half a cycle of it, halfway */
        if (fabs(wave[began + i]) > most)
            most = fabs(wave[began + i]);
    CHECK(most > ONE * 0.2 && most < ONE * 0.5);       /* and it is between a half and a fifth there */
    CHECK(all_zero(wave + began + FADE, at - began - FADE));
    CHECK_EQ(synth_active(&synth), 0);

    /* one whose key is up already, and would have rung for seconds */
    p.release = 10.0f;
    fresh(&p);
    synth_note_on(&synth, 1, 69.0f, 127.0f);
    run(0.1);
    synth_note_off(&synth, 1);
    run(0.1);
    began = at + FADE;
    CHECK(synth_patch_add(&synth, &p));
    synth_note_on(&synth, 2, 60.0f, 127.0f);
    run(0.1);
    CHECK(!all_zero(wave + began - FADE, FADE - 1));
    alone(&p, 60.0f, 127.0f, 0.0f, NULL, at - began);
    CHECK(same(wave + began, ref, at - began));
    CHECK_EQ(synth_active(&synth), 1);
}

static void a_patch_that_is_none(void)
{
    add_patch_t p = flat(2), bad = flat(2);
    static const float rates[] = { 7999.0f, 768001.0f, NAN };

    fresh(&p);
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.1);
    bad.partials = 0;
    CHECK(!synth_patch_add(&synth, &bad));
    bad = flat(2);
    bad.ratio[1] = 65.0f;
    CHECK(!synth_patch_add(&synth, &bad));
    bad = flat(2);
    bad.release = 9.0f;
    CHECK(!synth_patch_add(&synth, &bad));
    run(0.1);                                   /* and the note goes on as if nothing had been said */
    alone(&p, 60.0f, 127.0f, 0.0f, NULL, at);
    CHECK(same(wave, ref, at));
    CHECK_EQ(synth_held(&synth), 1);

    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++)
        CHECK(!synth_init(&twin, rates[i]));

    /* the rate is the instrument's, whichever patch it has */
    CHECK(synth_init(&synth, 32000.0f));
    CHECK(synth_patch_add(&synth, &p));
    synth_note_on(&synth, 1, 69.0f, 127.0f);
    synth_render(&synth, wave, NULL, 16000);
    CHECK(about(pitch(wave + 3200, 12800, 880.0, 32000.0), 880.0, 0.01));
}

/* --------------------------------------------------------------- a tuning --- */

/* Where a partial that is `cents` above its note goes in a tuning of
 * equal steps, if the note is on a step: to the nearest step. */
static double stepped(double cents, double step)
{
    return step * floor(cents / step + 0.5);
}

static void partials_go_to_the_tuning(void)
{
    static const struct { int steps; float period; int degree; } in[] = {
        { 5, 1200.0f, 2 }, { 7, 1200.0f, 3 }, { 13, 1200.0f, -4 }, { 12, 1200.0f, 7 },
        { 13, 1901.955f, 5 },                   /* Bohlen and Pierce's */
    };
    /* what is known of some of them without any arithmetic */
    static const int five[8] = { 0, 5, 8, 10, 12, 13, 14, 15 };     /* steps of 5 to the octave */
    add_patch_t p = flat(8);
    tuning_t t;

    for (size_t i = 0; i < sizeof in / sizeof in[0]; i++) {
        const double step = (double)in[i].period / in[i].steps;
        const float note = 60.0f + (float)(in[i].degree * step / 100.0);
        int moved = 0;

        CHECK(tuning_equal(&t, in[i].steps, in[i].period));
        fresh(&p);
        CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
        synth_note_on(&synth, 1, note, 127.0f);
        run(0.6);
        for (int k = 0; k < 8; k++) {
            const double was = 1200.0 * log2(k + 1.0);
            const double to = i == 0 ? 240.0 * five[k] : stepped(was, step);
            const double f = above(hz(note), to);

            CHECK(about(found(f, 0.5), f, 0.02));
            CHECK(about(loud(f, 0.5), ONE / sqrt(8.0), ONE * 0.005));
            moved += fabs(to - was) > 10.0;
        }
        CHECK(moved >= (in[i].steps == 12 ? 2 : 3));    /* or it would say little */
        CHECK(about(found(hz(note), 0.5), hz(note), 0.01));     /* the note is where it was */
    }
}

static void how_far_they_go(void)
{
    add_patch_t p = flat(5);
    tuning_t t;
    float moved[ADD_PARTIALS];
    static const float none[] = { 0.0f, -1.0f, NAN };

    /* half of the way, in cents */
    CHECK(tuning_equal(&t, 5, 1200.0f));
    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 0.5f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.6);
    CHECK(about(found(above(hz(60.0), 1910.98), 0.5), above(hz(60.0), 0.5 * (1901.955 + 1920.0)), 0.02));
    CHECK(about(found(above(hz(60.0), 2833.2), 0.5), above(hz(60.0), 0.5 * (2786.314 + 2880.0)), 0.02));

    /* all of it, which is what the voice makes when it is told as much */
    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.2);
    moved[0] = 0.0f;
    moved[1] = 0.0f;
    moved[2] = 1920.0f - 1901.955f;
    moved[3] = 0.0f;
    moved[4] = 2880.0f - 2786.314f;
    alone(&p, 60.0f, 127.0f, 0.0f, moved, at);
    for (int i = 0; i < at; i++)        /* but for the last digit of a float or two */
        if (fabs(wave[i] - ref[i]) > 2e-4) {
            CHECK(fabs(wave[i] - ref[i]) <= 2e-4);
            break;
        }
    memcpy(ref, wave, (size_t)at * sizeof wave[0]);

    /* more than all is all */
    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 2.5f));
    CHECK(synth.match == 1.0f);
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.2);
    CHECK(same(wave, ref, at));

    /* and none, or less, or no number, or no tuning, is the patch as it is */
    alone(&p, 60.0f, 127.0f, 0.0f, NULL, at);
    for (size_t i = 0; i < sizeof none / sizeof none[0]; i++) {
        fresh(&p);
        CHECK(synth_tuning(&synth, &t, 60.0f, 0.75f));
        CHECK(synth.match == 0.75f);
        CHECK(synth_tuning(&synth, &t, 60.0f, none[i]));
        CHECK(synth.match == 0.0f);
        synth_note_on(&synth, 1, 60.0f, 127.0f);
        run(0.2);
        CHECK(same(wave, ref, at));
    }
    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
    CHECK(synth_tuning(&synth, NULL, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.2);
    CHECK(same(wave, ref, at));
    fresh(&p);                          /* an instrument that was never told of one */
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.2);
    CHECK(same(wave, ref, at));
}

/* Where the steps are not equal a note's partials go by the note's place
 * in the tuning, and the place is counted from the note that is given as
 * the tuning's first. */
static void each_note_by_its_place(void)
{
    static const float notes[] = { 200.0f, 700.0f, 1200.0f };
    static const struct { float note0, note; double third; } in[] = {
        { 62.0f, 62.0f, 1900.0 },       /* the first note: 1902 is nearest 1200 + 700 */
        { 62.0f, 64.0f, 1700.0 },       /* the second, at 200: 2102 is nearest 1900 again */
        { 62.0f, 69.0f, 1900.0 },       /* the third, at 700: 2602 is nearest 2400 + 200 */
        { 62.0f, 74.0f, 1900.0 },       /* the first again, a period up */
        { 62.0f, 50.0f, 1900.0 },       /* and a period down */
        { 62.0f, 52.0f, 1700.0 },
        { 60.0f, 62.0f, 1700.0 },       /* the same key is the second note if the tuning begins at 60 */
        { 60.0f, 60.0f, 1900.0 },
        { 64.0f, 62.0f, 1900.0 },       /* 1000 above the first of the period under: nearest 1200, */
                                        /* which is the first note */
        { -22.0f, 62.0f, 1900.0 },      /* a tuning may begin under every note there is, */
        { -24.0f, 62.0f, 1700.0 },
        { 146.0f, 62.0f, 1900.0 },      /* or above them all */
        { 144.0f, 62.0f, 1700.0 },
    };
    add_patch_t p = flat(3);
    tuning_t t;

    CHECK(tuning_set(&t, notes, 3));
    for (size_t i = 0; i < sizeof in / sizeof in[0]; i++) {
        const double f = above(hz(in[i].note), in[i].third);

        fresh(&p);
        CHECK(synth_tuning(&synth, &t, in[i].note0, 1.0f));
        synth_note_on(&synth, 1, in[i].note, 127.0f);
        run(0.6);
        CHECK(about(found(f, 0.5), f, 0.02));
        CHECK(about(loud(f, 0.5), ONE / sqrt(3.0), ONE * 0.005));
        CHECK(about(found(2.0 * hz(in[i].note), 0.5), 2.0 * hz(in[i].note), 0.02));
    }
}

/* What the sines of one note turn by in a sample, when the voice is told
 * where they go: for a note that is counted as `as` in the tuning. */
static void told(const add_patch_t *p, const tuning_t *t, float note0, float note, float as,
                 uint32_t *inc)
{
    static add_program_t pr;
    static add_voice_t v;
    float moved[ADD_PARTIALS];

    CHECK(add_program(&pr, p, RATE));
    for (int k = 0; k < ADD_PARTIALS; k++)
        moved[k] = tuning_match(t, (as - note0) * 100.0f, pr.cents[k], 1.0f) - pr.cents[k];
    add_voice_on(&v, &pr, note, 127.0f, moved);
    memcpy(inc, v.inc, sizeof v.inc);
}

/* A note's place in the tuning is the place of the note that is played:
 * the one the voice makes of what it is given, which is 0 at the least and
 * 140 at the most, and exactly that. */
static void the_note_that_is_played(void)
{
    static const float notes[] = { 200.0f, 700.0f, 1200.0f };
    static const struct { float note0, note, as, not; } in[] = {
        { 60.0f, 146.0f, 140.0f, 146.0f },      /* the third note of the tuning, and not the second */
        { 60.0f, 135.0f, 135.0f, 127.0f },      /* the second, as it is */
        { 60.0f, 5.0f, 5.0f, 12.0f },           /* the third */
        { 60.0f, -7.0f, 0.0f, -7.0f },          /* the first, and not the third */
        { 60.0f, 60.95f, 60.95f, 61.15f },      /* nearest the first by 10 cents, and not the second */
        { 58.8f, -0.9f, 0.0f, -0.9f },          /* the second, where a little lower is the first */
        { 67.2f, 140.9f, 140.0f, 140.9f },      /* the first, where a little higher is the second */
    };
    add_patch_t p = flat(3);
    tuning_t t;
    uint32_t right[ADD_PARTIALS], wrong[ADD_PARTIALS];

    p.ratio[1] = 1.0f / 3.0f;           /* under the note, where the highest notes have room */
    p.ratio[2] = 1.0f / 5.0f;
    CHECK(tuning_set(&t, notes, 3));
    for (size_t i = 0; i < sizeof in / sizeof in[0]; i++) {
        told(&p, &t, in[i].note0, in[i].note, in[i].as, right);
        told(&p, &t, in[i].note0, in[i].note, in[i].not, wrong);
        CHECK(memcmp(right, wrong, sizeof right) != 0);         /* or it would say nothing */
        fresh(&p);
        CHECK(synth_tuning(&synth, &t, in[i].note0, 1.0f));
        synth_note_on(&synth, 1, in[i].note, 127.0f);
        CHECK(memcmp(synth.voice[0].of.add.inc, right, sizeof right) == 0);
        CHECK(right[1] != 0 && right[2] != 0);
    }
}

static void notes_that_sound_stay_as_they_are(void)
{
    add_patch_t p = flat(3);
    tuning_t five, seven;
    const float b = 60.0f + 3.0f * 12.0f / 7.0f;        /* three steps of seven to the octave */
    const double a3 = above(hz(60.0), 1920.0);
    const double b3 = above(hz(b), 11.0 * 1200.0 / 7.0);

    CHECK(tuning_equal(&five, 5, 1200.0f));
    CHECK(tuning_equal(&seven, 7, 1200.0f));
    fresh(&p);
    CHECK(synth_tuning(&synth, &five, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.1);
    CHECK(synth_tuning(&synth, &seven, 60.0f, 1.0f));
    synth_note_on(&synth, 2, b, 127.0f);
    run(0.6);
    CHECK(about(found(a3, 0.5), a3, 0.02));     /* the one in five still */
    CHECK(about(loud(a3, 0.5), ONE / sqrt(3.0), ONE * 0.005));
    CHECK(about(found(b3, 0.5), b3, 0.02));     /* and the other in seven */
    CHECK(about(loud(b3, 0.5), ONE / sqrt(3.0), ONE * 0.005));
    CHECK(loud(above(hz(60.0), 11.0 * 1200.0 / 7.0), 0.5) < ONE * 0.001);

    /* the tuning was copied: what becomes of the caller's is nothing to the instrument */
    memset(&seven, 0xff, sizeof seven);
    synth_note_off(&synth, 2);
    run(0.1);
    synth_note_on(&synth, 2, b, 127.0f);
    run(0.6);
    CHECK(about(found(b3, 0.5), b3, 0.02));
}

static void what_is_no_tuning(void)
{
    add_patch_t p = flat(3);
    tuning_t five, bad;
    static const float nowhere[] = { NAN, INFINITY, -INFINITY };
    const double a3 = above(hz(60.0), 1920.0);

    CHECK(tuning_equal(&five, 5, 1200.0f));
    fresh(&p);
    CHECK(synth_tuning(&synth, &five, 60.0f, 1.0f));
    for (size_t i = 0; i < sizeof nowhere / sizeof nowhere[0]; i++) {
        CHECK(!synth_tuning(&synth, &five, nowhere[i], 0.5f));
        CHECK(!synth_tuning(&synth, NULL, nowhere[i], 0.5f));
    }
    CHECK(tuning_equal(&bad, 7, 1200.0f));
    bad.n = 0;
    CHECK(!synth_tuning(&synth, &bad, 61.0f, 0.5f));
    bad.n = TUNING_MAX + 1;
    CHECK(!synth_tuning(&synth, &bad, 61.0f, 0.5f));
    bad.n = -3;
    CHECK(!synth_tuning(&synth, &bad, 61.0f, 0.5f));
    CHECK(!synth_tuning(&synth, &bad, 61.0f, 0.0f));    /* and it is none whatever is asked of it */
    CHECK(!synth_tuning(&synth, &bad, 61.0f, NAN));
    CHECK(!synth_tuning(&synth, &five, 1.0e6f, 0.5f));  /* nor is a note this far away one */
    CHECK(!synth_tuning(&synth, &five, -1.0e6f, 0.5f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);    /* and all is as it was */
    run(0.6);
    CHECK(about(found(a3, 0.5), a3, 0.02));

    /* the most notes a tuning can have */
    CHECK(tuning_equal(&bad, TUNING_MAX, 1200.0f));
    CHECK(synth_tuning(&synth, &bad, 60.0f, 1.0f));
    CHECK(tuning_equal(&bad, 1, 1200.0f));
    CHECK(synth_tuning(&synth, &bad, 60.0f, 1.0f));

    /* a note that is no number is the lowest there is, tuning or none */
    fresh(&p);
    CHECK(synth_tuning(&synth, &five, 60.0f, 1.0f));
    synth_note_on(&synth, 1, NAN, 127.0f);
    run(0.2);
    memcpy(ref, wave, (size_t)at * sizeof wave[0]);
    fresh(&p);
    CHECK(synth_tuning(&synth, &five, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 0.0f, 127.0f);
    run(0.2);
    CHECK(same(wave, ref, at));
    CHECK(!all_zero(wave, at));
}

/* ------------------------------------------------------- voices and keys --- */

/* With every voice busy a new note takes the quietest of those whose key
 * is up: which that is, is the voice's to say. */
static void the_quietest_is_taken(void)
{
    add_patch_t p = flat(1);

    p.vel_level = 40.0f;        /* sixteen of them fit under where the output bends */
    p.release = 100.0f;
    fresh(&p);
    for (int i = 0; i < SYNTH_VOICES; i++)
        synth_note_on(&synth, 10 + (uint32_t)i, 50.0f + 3.0f * (float)i, 64.0f);
    run(0.05);
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES);
    synth_note_off(&synth, 15);         /* this one has fallen 12 dB by the time, */
    run(0.1);
    synth_note_off(&synth, 19);         /* and this one 2 */
    run(0.02);
    synth_note_on(&synth, 100, 99.0f, 64.0f);
    run(0.15);
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES - 1);
    CHECK(loud(hz(65.0), 0.1) < 1e-4);          /* the one is gone: it would be at 0.0008 */
    CHECK(loud(hz(77.0), 0.1) > 1e-3);          /* the other is dying still */
    CHECK(loud(hz(99.0), 0.1) > 0.01);          /* and the new note is there */
    CHECK(loud(hz(50.0), 0.1) > 0.01);

    synth_all_off(&synth);
    run(1.0);
    CHECK_EQ(synth_active(&synth), 0);
    CHECK(all_zero(wave + at - 4800, 4800));
}

/* ------------------------------------------------- the patches of sines --- */

/* Each of the patches that come with the instrument, in each of a few
 * tunings, with all of the way to go: every sine of every note is on a
 * pitch that the tuning has. */
static void the_patches_are_in_tune(void)
{
    static const struct { int steps; float period; } in[] = {
        { 5, 1200.0f }, { 7, 1200.0f }, { 13, 1200.0f }, { 19, 1200.0f }, { 13, 1901.955f },
    };
    static const int degrees[] = { 0, 1, 4, -9, 23 };
    tuning_t t;

    CHECK(synth_add_patch_count >= 5);
    for (int n = 0; n < synth_add_patch_count; n++) {
        const add_patch_t *p = &synth_add_patches[n];

        CHECK(add_patch_ok(p));
        CHECK(p->name[0] != 0 && memchr(p->name, 0, sizeof p->name) != NULL);
        for (int m = 0; m < n; m++)
            CHECK(strcmp(p->name, synth_add_patches[m].name) != 0);
        for (int m = 0; m < synth_patch_count; m++)
            CHECK(strcmp(p->name, synth_patches[m].name) != 0);

        for (size_t i = 0; i < sizeof in / sizeof in[0]; i++) {
            const double step = (double)in[i].period / in[i].steps;

            CHECK(tuning_equal(&t, in[i].steps, in[i].period));
            fresh(p);
            CHECK(synth_tuning(&synth, &t, 57.0f, 1.0f));
            for (size_t d = 0; d < sizeof degrees / sizeof degrees[0]; d++) {
                const add_voice_t *v = &synth.voice[d].of.add;
                int sounding = 0;

                synth_note_on(&synth, (uint32_t)d, 57.0f + (float)(degrees[d] * step / 100.0), 100.0f);
                for (int k = 0; k < p->partials; k++) {
                    double cents, off;

                    if (!v->inc[k])
                        continue;
                    cents = 1200.0 * log2((double)v->inc[k] * RATE / 4294967296.0 / 220.0);
                    off = cents - stepped(cents, step);
                    CHECK(fabs(off) < 0.02);
                    sounding++;
                }
                if (degrees[d] <= 4)
                    CHECK_EQ(sounding, p->partials);
                else
                    CHECK(sounding >= 1);       /* all but the ones too high to play */
            }
            run(0.25);
            for (int j = 0; j < at; j++)
                if (!(fabs(wave[j]) < 1.0)) {
                    CHECK(fabs(wave[j]) < 1.0);
                    break;
                }
            CHECK(!all_zero(wave + at - 480, 480));
        }
        synth_all_off(&synth);          /* and it is over in the time a voice is given */
        at = 0;
        run(8.5);
        CHECK_EQ(synth_active(&synth), 0);
    }
}

int main(void)
{
    RUN(a_patch_of_sines_is_played);
    RUN(pressure_reaches_it);
    RUN(one_kind_follows_the_other);
    RUN(taken_away);
    RUN(a_patch_that_is_none);
    RUN(partials_go_to_the_tuning);
    RUN(how_far_they_go);
    RUN(each_note_by_its_place);
    RUN(the_note_that_is_played);
    RUN(notes_that_sound_stay_as_they_are);
    RUN(what_is_no_tuning);
    RUN(the_quietest_is_taken);
    RUN(the_patches_are_in_tune);
    return T_DONE();
}
