/* What moving the partials to a tuning is for, measured on the sound.
 *
 * A chord is played through the instrument twice, as the patch is and with
 * its partials moved to the tuning. Each time 2.7 seconds of what comes out
 * are taken apart into the sines they are made of, and those are given to
 * the measure W. Sethares has for how rough a sound is ("Local consonance
 * and the relationship between timbre and scale", J. Acoust. Soc. Am. 94,
 * 1993): every two sines add to it by a curve fitted to what R. Plomp and
 * W. Levelt had listeners judge, which is nothing where the two meet, most
 * where they are about a quarter of a critical band apart, and little again
 * where they are far apart.
 *
 * It is a number for one thing a listener hears, the beating and grating
 * of partials that nearly meet, and not for whether a chord is liked. What
 * is asked of it here is small: that the same notes come out less rough
 * once the partials are on the tuning, in the tunings where a string's
 * partials are far from it. The numbers are printed, and synth/README.md
 * has them. */
#include <math.h>
#include <string.h>

#include "synth.h"
#include "t.h"

#define RATE    48000.0
#define N       (1 << 17)       /* the samples that are taken apart: 2.7 seconds */
#define SINES   400             /* at most this many are found in them */
#define PI      3.14159265358979323846

typedef struct { double hz, level; } sine_t;

static synth_t synth;
static double re[N], im[N], window[N];
static float heard[N];
static sine_t found[SINES];

/* What Sethares has two sines add: `low` and `high` are their frequencies,
 * `level` that of the quieter. */
static double pair(double low, double high, double level)
{
    const double x = 0.24 / (0.0207 * low + 18.96) * (high - low);

    return level * 5.0 * (exp(-3.51 * x) - exp(-5.75 * x));
}

/* How rough the sines are together, which are in order of frequency. It
 * is for a sound of one loudness, whatever the loudness of this one: the
 * levels are taken as shares of what the sines have together. */
static double rough(const sine_t *s, int n)
{
    double sum = 0.0, power = 0.0;

    for (int i = 0; i < n; i++) {
        power += s[i].level * s[i].level;
        for (int j = i + 1; j < n; j++)
            sum += pair(s[i].hz, s[j].hz, s[i].level < s[j].level ? s[i].level : s[j].level);
    }
    return power > 0.0 ? sum / sqrt(power) : 0.0;
}

/* re[] + i im[] into its transform, in place. */
static void transform(void)
{
    for (int i = 1, j = 0; i < N; i++) {
        int bit = N >> 1;

        for (; j & bit; bit >>= 1)
            j ^= bit;
        j ^= bit;
        if (i < j) {
            double t = re[i];

            re[i] = re[j];
            re[j] = t;
            t = im[i];
            im[i] = im[j];
            im[j] = t;
        }
    }
    for (int len = 2; len <= N; len <<= 1) {
        const double turn = -2.0 * PI / len;

        for (int k = 0; k < len / 2; k++) {
            const double c = cos(turn * k), s = sin(turn * k);

            for (int i = k; i < N; i += len) {
                const int j = i + len / 2;
                const double xr = re[j] * c - im[j] * s, xi = re[j] * s + im[j] * c;

                re[j] = re[i] - xr;
                im[j] = im[i] - xi;
                re[i] += xr;
                im[i] += xi;
            }
        }
    }
}

/* The sines that heard[] is made of, from the lowest up: those within 60 dB
 * of the loudest. How many there are comes back. The window is one whose
 * skirts are 92 dB down (four terms, F. Harris), so that a sine is one peak
 * and no more; two that are nearer than 1.5 Hz are one peak together, and
 * that near they add next to nothing to the measure. */
static int sines_of(void)
{
    static const double term[4] = { 0.35875, -0.48829, 0.14128, -0.01168 };
    static bool made;
    double all = 0.0, most = 0.0;
    int n = 0;

    for (int i = 0; i < N && !made; i++)
        for (int k = 0; k < 4; k++)
            window[i] += term[k] * cos(2.0 * PI * k * i / N);
    made = true;
    for (int i = 0; i < N; i++) {
        all += window[i];
        re[i] = (double)heard[i] * window[i];
        im[i] = 0.0;
    }
    transform();
    for (int i = 0; i < N / 2; i++) {
        re[i] = sqrt(re[i] * re[i] + im[i] * im[i]) * 2.0 / all;        /* a sine's own level */
        if (re[i] > most)
            most = re[i];
    }
    for (int i = 2; i < N / 2 - 1; i++)
        if (re[i] > most * 1e-3 && re[i] > re[i - 1] && re[i] >= re[i + 1] && n < SINES) {
            /* the top of the curve through the three, in decibels */
            const double a = log(re[i - 1]), b = log(re[i]), c = log(re[i + 1]);
            const double off = 0.5 * (a - c) / (a - 2.0 * b + c);

            found[n].hz = ((double)i + off) * RATE / N;
            found[n].level = exp(b - 0.25 * (a - c) * off);
            n++;
        }
    return n;
}

static void fresh(void)
{
    CHECK(synth_init(&synth, (float)RATE));
    synth_volume(&synth, 0.1f);         /* far under where the output is rounded off */
}

/* The keys go down on these notes; half a second later heard[] begins.
 * How rough it is comes back, and *n is how many sines were found. */
static double played(const float *notes, int count, int *n)
{
    static float skip[24000];

    for (int i = 0; i < count; i++)
        synth_note_on(&synth, (uint32_t)i + 1, notes[i], 84.0f);
    synth_render(&synth, skip, NULL, 24000);
    synth_render(&synth, heard, NULL, N);
    *n = sines_of();
    return rough(found, *n);
}

/* The chord the pieces of tools/synth_demo.py hold, on the C below middle
 * C: the notes of the tuning nearest a pure fifth, octave, and third above
 * that. */
static int chord(const tuning_t *t, float *notes)
{
    static const float pure[4] = { 0.0f, 701.955f, 1200.0f, 1586.314f };

    for (int i = 0; i < 4; i++)
        notes[i] = 48.0f + tuning_nearest(t, pure[i]) * 0.01f;
    return 4;
}

/* The chord of a tuning as the patch is, and fitted: how rough each is. */
static void both(const char *what, const tuning_t *t, const add_patch_t *sines,
                 const fm_patch_t *fm, double *as, double *fitted)
{
    float notes[4];
    int n, m, count = chord(t, notes);

    for (int fit = 0; fit < 2; fit++) {
        fresh();
        CHECK(sines ? synth_patch_add(&synth, sines) : synth_patch(&synth, fm));
        CHECK(synth_tuning(&synth, t, 48.0f, (float)fit));
        *(fit ? fitted : as) = played(notes, count, fit ? &m : &n);
    }
    printf("  fit: %-16s %-8s rough %5.3f as it is (%2d sines), %5.3f fitted (%2d): %3.0f%%\n", what,
           sines ? sines->name : fm->name, *as, n, *fitted, m, 100.0 * *fitted / *as);
}

static const add_patch_t *sines_named(const char *name)
{
    for (int i = 0; i < synth_add_patch_count; i++)
        if (!strcmp(synth_add_patches[i].name, name))
            return &synth_add_patches[i];
    return NULL;
}

/* ------------------------------------------------------ the measure --- */

/* How far above `low` the sine is that is roughest with it, in Hz. */
static double roughest(double low)
{
    double most = 0.0, at = 0.0;

    for (double hz = 0.0; hz < low; hz += 0.05) {
        const double d = pair(low, low + hz, 1.0);

        CHECK(d >= 0.0);
        if (d > most) {
            most = d;
            at = hz;
        }
    }
    CHECK(fabs(most - 0.90) < 0.01);                    /* as rough everywhere, at its roughest */
    return at;
}

static void the_curve(void)
{
    CHECK(pair(440.0, 440.0, 1.0) == 0.0);              /* two that meet */
    CHECK(pair(440.0, 880.0, 1.0) < 0.02);              /* an octave apart, next to nothing */
    CHECK(pair(440.0, 465.0, 0.5) * 2.0 == pair(440.0, 465.0, 1.0));

    /* Roughest a semitone or so apart in the middle: more of an interval than that low down,
     * and less of one high up. The numbers are what the curve's own give. */
    CHECK(fabs(roughest(440.0) - 25.8) < 0.2);
    CHECK(fabs(roughest(110.0) - 19.5) < 0.2);
    CHECK(fabs(roughest(1760.0) - 50.9) < 0.2);
}

static void sines_are_found(void)
{
    static const sine_t in[] = {
        { 100.0, 0.05 }, { 220.5, 1.0 }, { 223.0, 0.5 }, { 441.3, 0.01 }, { 3000.1, 0.2 },
        { 3009.0, 0.002 }, { 12345.6, 0.3 },
    };
    const int count = (int)(sizeof in / sizeof in[0]);
    int n;

    for (int i = 0; i < N; i++) {
        double x = 0.0;

        for (int k = 0; k < count; k++)
            x += in[k].level * sin(2.0 * PI * in[k].hz * i / RATE + k);
        heard[i] = (float)(x * 0.4);
    }
    n = sines_of();
    CHECK_EQ(n, count);
    for (int k = 0; k < count && k < n; k++) {
        CHECK(fabs(found[k].hz - in[k].hz) < 0.02);
        CHECK(fabs(found[k].level / (in[k].level * 0.4) - 1.0) < 0.01);
    }
    CHECK(fabs(rough(found, n) / rough(in, count) - 1.0) < 0.01);       /* whatever the loudness */

    /* what is more than 60 dB under the loudest is not one of them */
    for (int i = 0; i < N; i++)
        heard[i] = (float)(0.5 * sin(2.0 * PI * 500.0 * i / RATE) +
                           0.0002 * sin(2.0 * PI * 700.0 * i / RATE));
    CHECK_EQ(sines_of(), 1);
    CHECK(rough(found, 1) == 0.0);
}

/* A note alone is the partials the patch has: here they are counted. */
static void one_note(void)
{
    const float note = 48.0f, off = 50.0f;
    const add_patch_t *pipes = sines_named("PIPES");
    tuning_t t;
    int n;

    CHECK(pipes != NULL);
    if (!pipes)
        return;
    fresh();
    CHECK(synth_patch_add(&synth, pipes));
    played(&note, 1, &n);
    CHECK(n >= 8 && n <= pipes->partials);              /* the highest are under the 60 dB */
    for (int k = 0; k < n; k++)
        CHECK(fabs(found[k].hz / (130.8128 * (k + 1)) - 1.0) < 1e-4);

    /* fitted to five equal steps, each is on a step: 240 cents */
    CHECK(tuning_equal(&t, 5, 1200.0f));
    fresh();
    CHECK(synth_patch_add(&synth, pipes));
    CHECK(synth_tuning(&synth, &t, 48.0f, 1.0f));
    played(&note, 1, &n);
    CHECK(n >= 6);
    for (int k = 0; k < n; k++) {
        const double steps = 1200.0 * log2(found[k].hz / 130.8128) / 240.0;

        CHECK(fabs(steps - floor(steps + 0.5)) < 0.002);
    }
    CHECK(fabs(found[0].hz / 130.8128 - 1.0) < 1e-4);   /* and the note is where it was */

    /* A note that the tuning does not have keeps its pitch as well: what is
     * fitted is how far above it the others are. */
    fresh();
    CHECK(synth_patch_add(&synth, pipes));
    CHECK(synth_tuning(&synth, &t, 48.0f, 1.0f));
    played(&off, 1, &n);
    CHECK(n >= 6);
    CHECK(fabs(found[0].hz / 146.8324 - 1.0) < 1e-4);
    for (int k = 0; k < n; k++) {
        const double steps = 1200.0 * log2(found[k].hz / 146.8324) / 240.0;

        CHECK(fabs(steps - floor(steps + 0.5)) < 0.002);
    }
}

/* ---------------------------------------------------------- chords --- */

static void far_from_a_string(void)
{
    static const struct { int steps; double least; } in[] = {
        { 5, 0.5 }, { 7, 0.6 }, { 13, 0.7 },
    };
    const add_patch_t *pipes = sines_named("PIPES"), *hollow = sines_named("HOLLOW");

    CHECK(pipes != NULL && hollow != NULL);
    if (!pipes || !hollow)
        return;
    for (size_t i = 0; i < sizeof in / sizeof in[0]; i++) {
        char what[32];
        double as, fitted;
        tuning_t t;

        CHECK(tuning_equal(&t, in[i].steps, 1200.0f));
        snprintf(what, sizeof what, "%d equal steps", in[i].steps);
        both(what, &t, pipes, NULL, &as, &fitted);
        CHECK(as > 0.0 && fitted < as * in[i].least);
        both(what, &t, hollow, NULL, &as, &fitted);
        CHECK(as > 0.0 && fitted < as);
    }
}

static void near_a_string(void)
{
    const add_patch_t *pipes = sines_named("PIPES");
    double as, fitted;
    tuning_t t;

    CHECK(pipes != NULL);
    if (!pipes)
        return;
    /* Twelve steps have the octave and all but the fifth, and gain even so: the third is 14
     * cents from where a string's fifth partial is, which is the slow beat a chord has on any
     * keyboard. Nineteen have the third and are 7 cents out at the fifth. */
    CHECK(tuning_equal(&t, 12, 1200.0f));
    both("12 equal steps", &t, pipes, NULL, &as, &fitted);
    CHECK(fitted < as * 0.85);
    CHECK(tuning_equal(&t, 19, 1200.0f));
    both("19 equal steps", &t, pipes, NULL, &as, &fitted);
    CHECK(fitted < as * 0.85);
}

static void steps_that_are_not_equal(void)
{
    /* five notes to an octave that is a little wide, as a gamelan might have them: made up */
    static const float notes[] = { 230.0f, 480.0f, 715.0f, 955.0f, 1205.0f };
    const add_patch_t *pipes = sines_named("PIPES");
    double as, fitted;
    tuning_t t;

    CHECK(pipes != NULL);
    if (!pipes)
        return;
    CHECK(tuning_set(&t, notes, 5));
    both("five unequal", &t, pipes, NULL, &as, &fitted);
    CHECK(fitted < as * 0.5);

    /* thirteen equal steps to a twelfth, which has no octave at all */
    CHECK(tuning_equal(&t, 13, 1901.955f));
    both("13 to a twelfth", &t, pipes, NULL, &as, &fitted);
    CHECK(fitted < as * 0.5);
}

/* An FM patch is moved a stack at a time (fm.h): one that is six carriers
 * side by side gains as a patch of sines does, and one whose carriers are
 * all at the note is what it was. */
static void fm_patches(void)
{
    const fm_patch_t *sines = NULL, *tine = NULL;
    double as, fitted;
    tuning_t t;

    for (int i = 0; i < synth_patch_count; i++) {
        if (!strcmp(synth_patches[i].name, "SINES"))
            sines = &synth_patches[i];
        if (!strcmp(synth_patches[i].name, "TINE EP"))
            tine = &synth_patches[i];
    }
    CHECK(sines != NULL && tine != NULL);
    if (!sines || !tine)
        return;
    CHECK(tuning_equal(&t, 5, 1200.0f));
    both("5 equal steps", &t, NULL, sines, &as, &fitted);
    CHECK(as > 0.0 && fitted < as * 0.75);
    CHECK(tuning_equal(&t, 13, 1200.0f));
    both("13 equal steps", &t, NULL, sines, &as, &fitted);
    CHECK(as > 0.0 && fitted < as * 0.8);
    both("13 equal steps", &t, NULL, tine, &as, &fitted);
    CHECK(as > 0.0 && fitted == as);
}

int main(void)
{
    RUN(the_curve);
    RUN(sines_are_found);
    RUN(one_note);
    RUN(far_from_a_string);
    RUN(near_a_string);
    RUN(steps_that_are_not_equal);
    RUN(fm_patches);
    return T_DONE();
}
