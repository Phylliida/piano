/* The voice made of sines in synth/add.c, by the numbers: where each
 * partial is, how loud, how fast it dies, and what the strike, the
 * pressure and a tuning do to it. Nothing here can say whether it sounds
 * good. */
#include <math.h>
#include <stdint.h>
#include <string.h>

#include "add.h"
#include "tuning.h"
#include "t.h"

#define PI      3.14159265358979323846
#define RATE    48000.0f
#define ONE     0.18            /* a voice at its loudest, in the output (VOICE_GAIN in common.h) */
#define QUIET_DB 84.2884        /* what a partial has fallen by when it is left out (QUIET) */
#define WAVE    (10 * 48000)

static float wave[WAVE];
static int at;                  /* how much of wave[] is played */
static add_program_t prog;
static add_voice_t voice;
static uint32_t seed;

static unsigned rnd(unsigned n)     /* 0..n-1 */
{
    seed = seed * 1664525u + 1013904223u;
    return (unsigned)((seed >> 8) % n);
}

static float frand(float lo, float hi)
{
    return lo + (hi - lo) * ((float)rnd(10001) / 10000.0f);
}

static bool about(double a, double b, double tol)
{
    return fabs(a - b) <= tol;
}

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

static double db(double a)
{
    return 20.0 * log10(a > 1e-12 ? a : 1e-12);
}

static double peak(const float *x, int n)
{
    double m = 0.0;

    for (int i = 0; i < n; i++)
        if (fabs(x[i]) > m)
            m = fabs(x[i]);
    return m;
}

/* The largest step from one sample to the next: a click is a large one. */
static double step(const float *x, int n)
{
    double m = 0.0;

    for (int i = 1; i < n; i++)
        if (fabs(x[i] - x[i - 1]) > m)
            m = fabs(x[i] - x[i - 1]);
    return m;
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

static double cents(double ratio)
{
    return 1200.0 * log2(ratio);
}

/* -------------------------------------------------------------- playing --- */

/* One partial, at the note itself: up at once, staying while the key is
 * down, and gone as fast as a patch can go. */
static add_patch_t blank(void)
{
    add_patch_t p;

    memset(&p, 0, sizeof p);
    strcpy(p.name, "TEST");
    p.partials = 1;
    p.ratio[0] = 1.0f;
    p.release = 10000.0f;
    return p;
}

/* The first n whole multiples of the note, as loud as each other. */
static add_patch_t harmonics(int n)
{
    add_patch_t p = blank();

    p.partials = (uint8_t)n;
    for (int k = 0; k < n; k++)
        p.ratio[k] = (float)(k + 1);
    return p;
}

/* A key goes down, and nothing of it is played yet. */
static void strike(const add_patch_t *p, float rate, float note, float velocity, const float *moved)
{
    CHECK(add_program(&prog, p, rate));
    add_voice_on(&voice, &prog, note, velocity, moved);
    at = 0;
}

/* So many seconds more of it, into wave[]. */
static void run(double seconds)
{
    int blocks = (int)(seconds * (double)prog.rate / ADD_BLOCK + 0.5);

    CHECK(at + blocks * ADD_BLOCK <= WAVE);
    while (blocks-- > 0 && at + ADD_BLOCK <= WAVE) {
        memset(wave + at, 0, ADD_BLOCK * sizeof wave[0]);
        add_voice_render(&voice, &prog, wave + at, 1.0f, 1.0f);
        at += ADD_BLOCK;
    }
}

/* How loud the tone of `f` Hz is in the `dur` seconds from `t0`. */
static double loud(double f, double t0, double dur)
{
    double rate = (double)prog.rate;

    return tone(wave + (int)(t0 * rate + 0.5), (int)(dur * rate + 0.5), f, rate, NULL);
}

static double part[ADD_PARTIALS];   /* how loud each partial was found to be */
static double whole;                /* and the power of them together: 1 is one sine at its loudest */

static void measure(const double *f, int n, double t0, double dur)
{
    whole = 0.0;
    for (int k = 0; k < n; k++) {
        part[k] = loud(f[k], t0, dur);
        whole += part[k] * part[k] / (ONE * ONE);
    }
}

/* The first n whole multiples of f0. */
static void measure_harmonics(double f0, int n, double t0, double dur)
{
    double f[ADD_PARTIALS];

    for (int k = 0; k < n; k++)
        f[k] = f0 * (k + 1);
    measure(f, n, t0, dur);
}

/* By how many dB an octave the partials that were measured fall, from the
 * first to partial k (counted from 0), if they are whole multiples. */
static double slope(int k)
{
    return -(db(part[k]) - db(part[0])) / log2((double)(k + 1));
}

/* How far partial k is from where it should be in its cycle, in cycles:
 * it began at the program's phase for it and has turned ever since, heard
 * or not. Measured in the n samples of wave[] from i0. */
static double out_of_step(int k, int i0, int n)
{
    double rate = (double)prog.rate, got, want, d;

    tone(wave + i0, n, (double)voice.inc[k] * rate / 4294967296.0, rate, &got);
    want = fmod((double)prog.phase[k] + (double)voice.inc[k] * (double)i0, 4294967296.0) / 4294967296.0;
    d = got / (2.0 * PI) + 0.25 - want;         /* a sine is a quarter of a cycle behind a cosine */
    return fabs(d - floor(d + 0.5));
}

/* ----------------------------------------------------------- the patch --- */

static bool bytes_all(const void *p, size_t n, unsigned char b)
{
    for (size_t i = 0; i < n; i++)
        if (((const unsigned char *)p)[i] != b)
            return false;
    return true;
}

#define BAD(change)  do { q = p; change; CHECK(!add_patch_ok(&q)); } while (0)
#define GOOD(change) do { q = p; change; CHECK(add_patch_ok(&q)); } while (0)
#define RANGE(field, lo, hi, eps) do { \
        BAD(q.field = (lo) - (eps)); GOOD(q.field = (lo)); \
        GOOD(q.field = (hi)); BAD(q.field = (hi) + (eps)); \
        BAD(q.field = NAN); BAD(q.field = INFINITY); BAD(q.field = -INFINITY); \
    } while (0)

static void patches_checked(void)
{
    add_patch_t p = harmonics(3), q;
    static const float rates[] = { 7999.0f, 768001.0f, 0.0f, -48000.0f, NAN, INFINITY };

    CHECK(add_patch_ok(&p));
    BAD(q.partials = 0);
    BAD(q.partials = ADD_PARTIALS + 1);
    BAD(q.partials = 255);
    q = harmonics(ADD_PARTIALS);        /* one more than there is room for, each as good as the rest */
    q.partials = ADD_PARTIALS + 1;
    CHECK(!add_patch_ok(&q));
    q = harmonics(ADD_PARTIALS);
    CHECK(add_patch_ok(&q));
    q = harmonics(1);
    CHECK(add_patch_ok(&q));

    for (int k = 0; k < 3; k++) {       /* every partial there is, the last too */
        RANGE(ratio[k], 0.0625f, 64.0f, 0.001f);
        BAD(q.ratio[k] = 0.0f);
        BAD(q.ratio[k] = -1.0f);
        RANGE(level[k], -96.0f, 0.0f, 0.01f);
    }
    q = harmonics(ADD_PARTIALS);
    q.ratio[ADD_PARTIALS - 1] = 0.0f;
    CHECK(!add_patch_ok(&q));
    /* and none that there is not */
    GOOD(q.ratio[3] = NAN);
    GOOD(q.level[3] = 99.0f);
    GOOD(q.ratio[ADD_PARTIALS - 1] = -1.0f);

    RANGE(tilt, 0.0f, 48.0f, 0.01f);
    RANGE(vel_tilt, 0.0f, 48.0f, 0.01f);
    RANGE(press_tilt, 0.0f, 48.0f, 0.01f);
    RANGE(vel_level, 0.0f, 96.0f, 0.01f);
    RANGE(press_level, 0.0f, 6.0f, 0.01f);
    RANGE(attack, 0.0f, 10.0f, 0.001f);
    RANGE(decay, 0.0f, 1000.0f, 0.01f);
    RANGE(sustain, -200.0f, 0.0f, 0.01f);
    RANGE(release, 10.0f, 10000.0f, 0.01f);
    RANGE(damp, 0.0f, 2.0f, 0.001f);
    RANGE(key_decay, 0.0f, 2.0f, 0.001f);

    /* a program is made of a patch that is one, at a rate that is one */
    memset(&prog, 0x5a, sizeof prog);
    q = p;
    q.tilt = -1.0f;
    CHECK(!add_program(&prog, &q, RATE));
    CHECK(bytes_all(&prog, sizeof prog, 0x5a));
    for (size_t i = 0; i < sizeof rates / sizeof rates[0]; i++) {
        CHECK(!add_program(&prog, &p, rates[i]));
        CHECK(bytes_all(&prog, sizeof prog, 0x5a));
    }
    CHECK(add_program(&prog, &p, 8000.0f));
    CHECK(prog.rate == 8000.0f);
    CHECK(add_program(&prog, &p, 768000.0f));
    CHECK(prog.rate == 768000.0f);
    CHECK(memcmp(&prog.patch, &p, sizeof p) == 0);

    /* where its partials are, for whoever moves them to a tuning */
    q = blank();
    q.partials = 5;
    q.ratio[0] = 1.0f;
    q.ratio[1] = 3.0f;
    q.ratio[2] = 0.5f;
    q.ratio[3] = 2.0f;
    q.ratio[4] = 5.33f;
    CHECK(add_program(&prog, &q, RATE));
    CHECK(prog.cents[0] == 0.0f);
    CHECK(about(prog.cents[1], 1901.955, 1e-3));
    CHECK(prog.cents[2] == -1200.0f);
    CHECK(prog.cents[3] == 1200.0f);
    CHECK(about(prog.cents[4], cents(5.33), 1e-3));
}

/* ------------------------------------------------------------ one sine --- */

static void one_sine(void)
{
    add_patch_t p = blank();
    static const float rates[] = { 48000.0f, 44100.0f, 96000.0f, 8000.0f };

    for (size_t r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        double rate = (double)rates[r], worst = 0.0;

        strike(&p, rates[r], 69.0f, 127.0f, NULL);
        CHECK(add_voice_level(&voice, &prog) == 0.0f);      /* not a sample of it is played yet */
        run(1.0);
        CHECK(about(loud(440.0, 0.25, 0.5), ONE, ONE * 1e-4));
        CHECK(about(pitch(wave + (int)(0.25 * rate), (int)(0.5 * rate), 440.0, rate), 440.0, 0.002));
        CHECK(about(add_voice_level(&voice, &prog), 1.0, 1e-6));
        /* it begins at 0 and goes upward, and comes up in a straight line
         * in its first block */
        for (int i = 0; i < 2000; i++) {
            double want = ONE * sin(2.0 * PI * 440.0 * i / rate);

            if (i < ADD_BLOCK)
                want *= (double)i / ADD_BLOCK;
            if (fabs(wave[i] - want) > worst)
                worst = fabs(wave[i] - want);
        }
        CHECK(worst < ONE * 1e-4);
        CHECK(peak(wave, at) < ONE * 1.0001);
        /* and it has turned by what a sample turns it, once for each sample */
        CHECK(voice.inc[0] != 0 && voice.phase[0] == voice.inc[0] * (uint32_t)at);
    }

    /* a note between two */
    strike(&p, RATE, 60.5f, 127.0f, NULL);
    run(1.0);
    CHECK(about(pitch(wave + 12000, 24000, hz(60.5), RATE), hz(60.5), 0.002));
    /* and one that is no note at all is the lowest or the highest there is */
    strike(&p, RATE, -5.0f, 127.0f, NULL);
    run(1.0);
    CHECK(about(pitch(wave + 12000, 24000, hz(0.0), RATE), hz(0.0), 0.002));
    strike(&p, RATE, NAN, 127.0f, NULL);
    run(1.0);
    CHECK(about(pitch(wave + 12000, 24000, hz(0.0), RATE), hz(0.0), 0.002));
    strike(&p, 96000.0f, 500.0f, 127.0f, NULL);
    run(1.0);
    CHECK(about(pitch(wave + 24000, 48000, hz(140.0), 96000.0), hz(140.0), 0.05));
    CHECK(about(loud(hz(140.0), 0.25, 0.5), ONE, ONE * 1e-3));
}

/* -------------------------------------------- partials where they are put --- */

static void partials_where_asked(void)
{
    add_patch_t p = blank();
    static const float ratio[] = { 1.0f, 2.0f, 3.01f, 0.5f, 5.33f };
    static const float level[] = { 0.0f, -6.0f, -12.0f, -3.0f, -20.0f };
    double f[5];

    p.partials = 5;
    for (int k = 0; k < 5; k++) {
        p.ratio[k] = ratio[k];
        p.level[k] = level[k];
        f[k] = 220.0 * (double)ratio[k];
    }
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(1.5);
    measure(f, 5, 0.25, 1.0);
    for (int k = 0; k < 5; k++) {
        CHECK(about(pitch(wave + 12000, 48000, f[k], RATE), f[k], 0.002));
        CHECK(about(db(part[k]) - db(part[0]), (double)level[k], 0.01));
    }
    /* however their levels are set, together they have one sine's power */
    CHECK(about(whole, 1.0, 1e-3));
    CHECK(about(add_voice_level(&voice, &prog), part[0] / ONE, 1e-4));

    /* a partial alone is as loud as can be, whatever level it is given */
    p = blank();
    p.level[0] = -90.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.5);
    CHECK(about(loud(440.0, 0.1, 0.3), ONE, ONE * 1e-4));
    /* and so are two that are both given the least there is */
    p = harmonics(2);
    p.level[0] = p.level[1] = -96.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.5);
    CHECK(about(loud(440.0, 0.1, 0.3), ONE / sqrt(2.0), ONE * 1e-4));
    CHECK(about(loud(880.0, 0.1, 0.3), ONE / sqrt(2.0), ONE * 1e-4));

    /* the first need not be the loudest */
    p = harmonics(3);
    p.level[0] = -40.0f;
    p.level[2] = -20.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(1.0);
    measure_harmonics(220.0, 3, 0.25, 0.5);
    CHECK(about(db(part[0]) - db(part[1]), -40.0, 0.01));
    CHECK(about(db(part[2]) - db(part[1]), -20.0, 0.01));
    CHECK(about(whole, 1.0, 1e-3));

    /* a patch has as many partials as it says, whatever is written after them */
    p = harmonics(ADD_PARTIALS);
    p.partials = 3;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(1.0);
    measure_harmonics(220.0, 3, 0.25, 0.5);
    CHECK(about(whole, 1.0, 1e-3));
    for (int k = 3; k < ADD_PARTIALS; k++) {
        CHECK(voice.inc[k] == 0);
        CHECK(loud(220.0 * (k + 1), 0.25, 0.5) < ONE * 1e-6);
    }
}

/* ---------------------------------------------------------------- tilt --- */

static void tilt(void)
{
    static const float tilts[] = { 0.0f, 3.0f, 6.0f, 12.0f };
    add_patch_t p;

    for (size_t i = 0; i < sizeof tilts / sizeof tilts[0]; i++) {
        p = harmonics(8);
        p.tilt = tilts[i];
        strike(&p, RATE, 57.0f, 127.0f, NULL);
        run(1.0);
        measure_harmonics(220.0, 8, 0.25, 0.5);
        for (int k = 1; k < 8; k++)
            CHECK(about(slope(k), (double)tilts[i], 0.01));
        /* brighter or duller, it is as loud */
        CHECK(about(whole, 1.0, 1e-3));
    }

    /* the tilt comes on top of the levels a patch gives its partials */
    p = harmonics(3);
    p.tilt = 6.0f;
    p.level[1] = -10.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(1.0);
    measure_harmonics(220.0, 3, 0.25, 0.5);
    CHECK(about(db(part[1]) - db(part[0]), -16.0, 0.01));
    CHECK(about(db(part[2]) - db(part[0]), -6.0 * log2(3.0), 0.01));

    /* a partial under the note counts as one at the note */
    p = blank();
    p.partials = 3;
    p.ratio[0] = 0.5f;
    p.ratio[1] = 1.0f;
    p.ratio[2] = 2.0f;
    p.tilt = 6.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(1.0);
    CHECK(about(db(loud(220.0, 0.25, 0.5)) - db(loud(440.0, 0.25, 0.5)), 0.0, 0.01));
    CHECK(about(db(loud(880.0, 0.25, 0.5)) - db(loud(440.0, 0.25, 0.5)), -6.0, 0.01));

    /* partials that the steepest tilt puts under everything are left out,
     * and what is left is still one sine's power */
    p = harmonics(8);
    p.tilt = 48.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(1.0);
    measure_harmonics(220.0, 8, 0.25, 0.5);
    CHECK(about(whole, 1.0, 1e-3));
    CHECK(about(db(part[1]) - db(part[0]), -48.0, 0.01));
    CHECK(voice.gain[3] == 0.0f);       /* two octaves up: 96 dB under */
    CHECK(part[3] < ONE * 1e-6);
}

/* ---------------------------------------------------------- the strike --- */

static void velocity(void)
{
    add_patch_t p = harmonics(4);
    static const float vel[] = { 127.0f, 63.5f, 0.0f };
    static float first[4800];

    p.tilt = 3.0f;
    p.vel_tilt = 6.0f;
    p.vel_level = 20.0f;
    for (int i = 0; i < 3; i++) {
        double soft = 1.0 - (double)vel[i] / 127.0;

        strike(&p, RATE, 57.0f, vel[i], NULL);
        run(1.0);
        measure_harmonics(220.0, 4, 0.25, 0.5);
        for (int k = 1; k < 4; k++)
            CHECK(about(slope(k), 3.0 + 6.0 * soft, 0.01));
        CHECK(about(10.0 * log10(whole), -20.0 * soft, 0.01));
    }

    /* a strike harder than the hardest is the hardest, and one that is
     * none is the softest */
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(0.1);
    memcpy(first, wave, sizeof first);
    strike(&p, RATE, 57.0f, 500.0f, NULL);
    run(0.1);
    CHECK(memcmp(first, wave, sizeof first) == 0);
    strike(&p, RATE, 57.0f, 0.0f, NULL);
    run(0.1);
    memcpy(first, wave, sizeof first);
    CHECK(peak(first, 4800) > 0.01);
    strike(&p, RATE, 57.0f, -3.0f, NULL);
    run(0.1);
    CHECK(memcmp(first, wave, sizeof first) == 0);
    strike(&p, RATE, 57.0f, NAN, NULL);
    run(0.1);
    CHECK(memcmp(first, wave, sizeof first) == 0);

    /* a strike so soft that the patch has it under everything is silence */
    p.vel_level = 96.0f;
    strike(&p, RATE, 57.0f, 0.0f, NULL);
    run(0.1);
    CHECK(all_zero(wave, at));
    CHECK(add_voice_level(&voice, &prog) == 0.0f);
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(0.1);
    CHECK(about(add_voice_level(&voice, &prog), 1.0, 0.5));
}

/* -------------------------------------------------------- the pressure --- */

static void pressure(void)
{
    add_patch_t p = harmonics(4);
    static const float press[] = { 0.0f, 0.5f, 1.0f };

    p.tilt = 6.0f;
    p.press_tilt = 6.0f;
    p.press_level = 6.0f;
    for (int i = 0; i < 3; i++) {
        strike(&p, RATE, 57.0f, 127.0f, NULL);
        run(0.1);
        voice.pressure_to = press[i];
        run(1.0);
        measure_harmonics(220.0, 4, 0.5, 0.5);
        for (int k = 1; k < 4; k++)
            CHECK(about(slope(k), 6.0 - 6.0 * (double)press[i], 0.01));
        CHECK(about(10.0 * log10(whole), 6.0 * (double)press[i], 0.01));
    }

    /* the tilt is never less than none: the tone does not grow brighter
     * than all its partials alike */
    p.press_tilt = 12.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    voice.pressure_to = 1.0f;
    run(1.0);
    measure_harmonics(220.0, 4, 0.5, 0.5);
    for (int k = 1; k < 4; k++)
        CHECK(about(slope(k), 0.0, 0.01));
    /* and the softest strike, pressed all the way, has what both give it */
    p.vel_tilt = 9.0f;
    strike(&p, RATE, 57.0f, 0.0f, NULL);
    voice.pressure_to = 1.0f;
    run(1.0);
    measure_harmonics(220.0, 4, 0.5, 0.5);
    for (int k = 1; k < 4; k++)
        CHECK(about(slope(k), 3.0, 0.01));

    /* A pressure is followed in 8 ms, at any rate, and not at once. */
    for (int r = 0; r < 2; r++) {
        strike(&p, r ? 96000.0f : RATE, 57.0f, 127.0f, NULL);
        run(0.1);
        CHECK(voice.pressure == 0.0f);
        voice.pressure_to = 1.0f;
        run(0.008);
        CHECK(about(voice.pressure, 1.0 - exp(-1.0), 1e-3));
        run(0.008);
        CHECK(about(voice.pressure, 1.0 - exp(-2.0), 1e-3));
        run(0.2);
        CHECK(about(voice.pressure, 1.0, 1e-4));
        /* a key that is up is not pressed, whatever it was last said to be */
        add_voice_off(&voice);
        run(0.008);
        CHECK(about(voice.pressure, exp(-1.0), 1e-3));
        CHECK(voice.pressure_to == 1.0f);
    }
    /* And the tone goes with it as it is followed, the level and the tilt. */
    p = harmonics(2);
    p.tilt = 12.0f;
    p.press_tilt = 12.0f;
    p.press_level = 6.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(0.1);
    voice.pressure_to = 1.0f;
    run(0.008);
    CHECK(about(db(voice.gain[1]) - db(voice.gain[0]), -12.0 * exp(-1.0), 0.02));
    CHECK(about(10.0 * log10((double)voice.gain[0] * voice.gain[0] + (double)voice.gain[1] * voice.gain[1]),
                6.0 * (1.0 - exp(-1.0)), 0.02));
}

/* ------------------------------------------------------- rise and fall --- */

static void attack(void)
{
    add_patch_t p = blank();
    static float first[4800];

    p.attack = 0.1f;
    for (int r = 0; r < 2; r++) {
        strike(&p, r ? 96000.0f : RATE, 69.0f, 127.0f, NULL);
        run(0.3);
        /* a straight line from nothing to all of it */
        CHECK(about(loud(440.0, 0.015, 0.02), 0.25 * ONE, 0.003 * ONE));
        CHECK(about(loud(440.0, 0.04, 0.02), 0.5 * ONE, 0.003 * ONE));
        CHECK(about(loud(440.0, 0.065, 0.02), 0.75 * ONE, 0.003 * ONE));
        CHECK(about(loud(440.0, 0.15, 0.1), ONE, 1e-4 * ONE));
        CHECK(peak(wave, at) < ONE * 1.0001);
    }
    /* the longest there is */
    p.attack = 10.0f;
    strike(&p, 8000.0f, 69.0f, 127.0f, NULL);
    run(10.5);
    CHECK(about(loud(440.0, 4.9, 0.2), 0.5 * ONE, 0.003 * ONE));
    CHECK(about(loud(440.0, 10.2, 0.2), ONE, 1e-4 * ONE));
    /* and one shorter than a block is a block */
    p.attack = 0.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.1);
    memcpy(first, wave, sizeof first);
    p.attack = 0.0005f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.1);
    CHECK(memcmp(first, wave, sizeof first) == 0);
    /* one of a block and a half is there after two */
    p.attack = 1.5f * ADD_BLOCK / RATE;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(1.0 * ADD_BLOCK / RATE);
    CHECK(about(voice.gain[0], 2.0 / 3.0, 1e-4));
    run(1.0 * ADD_BLOCK / RATE);
    CHECK(about(voice.gain[0], 1.0, 1e-6));
    /* a key let go while the tone still rises goes on rising to what is left of it */
    p.attack = 0.1f;
    p.release = 100.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.05);
    add_voice_off(&voice);
    run(0.2);
    CHECK(about(db(loud(440.0, 0.11, 0.02)) - db(ONE), -100.0 * (0.12 - 0.05), 0.05));
}

/* How many dB a second the tone of `f` Hz falls, from two stretches of
 * wave[] that are `apart` seconds apart. */
static double falls(double f, double t0, double dur, double apart)
{
    return (db(loud(f, t0, dur)) - db(loud(f, t0 + apart, dur))) / apart;
}

static void decay(void)
{
    add_patch_t p = blank();
    static const float rates[] = { 48000.0f, 44100.0f, 8000.0f };

    /* so many dB a second, at any rate */
    p.decay = 20.0f;
    p.sustain = -200.0f;
    for (int r = 0; r < 3; r++) {
        strike(&p, rates[r], 69.0f, 127.0f, NULL);
        run(1.5);
        CHECK(about(falls(440.0, 0.2, 0.2, 0.5), 20.0, 0.02));
        CHECK(about(db(loud(440.0, 0.4, 0.2)) - db(ONE), -10.0, 0.05));
        CHECK(about(db(loud(440.0, 0.9, 0.2)) - db(ONE), -20.0, 0.05));
    }
    /* down to where the patch has it stop, and no further */
    p.sustain = -12.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(2.0);
    CHECK(about(falls(440.0, 0.1, 0.1, 0.3), 20.0, 0.02));
    CHECK(about(db(loud(440.0, 1.0, 0.2)) - db(ONE), -12.0, 0.01));
    CHECK(about(db(loud(440.0, 1.7, 0.2)) - db(ONE), -12.0, 0.01));
    /* which may be nothing: the note dies under the finger, and then
     * nothing of it is played */
    p.decay = 200.0f;
    p.sustain = -200.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.4);
    CHECK(add_voice_level(&voice, &prog) > 0.0f);
    run(0.04);
    CHECK(add_voice_level(&voice, &prog) == 0.0f);
    run(0.1);
    CHECK(all_zero(wave + at - 4800, 4800));
    CHECK(voice.env == -16.0f);         /* 96 dB down, which no level goes under */
    /* a patch that does not fall stays */
    p.decay = 0.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(3.0);
    CHECK(about(loud(440.0, 2.5, 0.4), ONE, 1e-4 * ONE));
}

static void higher_partials_die_sooner(void)
{
    static const float damps[] = { 0.0f, 0.5f, 1.0f, 2.0f };
    add_patch_t p;

    for (int i = 0; i < 4; i++) {
        p = harmonics(3);
        p.decay = 10.0f;
        p.sustain = -200.0f;
        p.damp = damps[i];
        strike(&p, RATE, 57.0f, 127.0f, NULL);
        run(1.0);
        for (int k = 0; k < 3; k++)
            CHECK(about(falls(220.0 * (k + 1), 0.1, 0.2, 0.5), 10.0 * pow(k + 1.0, (double)damps[i]), 0.02));
    }
    /* one under the note falls as the note does */
    p = blank();
    p.partials = 2;
    p.ratio[0] = 0.25f;
    p.ratio[1] = 4.0f;
    p.decay = 10.0f;
    p.sustain = -200.0f;
    p.damp = 1.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(1.0);
    CHECK(about(falls(110.0, 0.1, 0.2, 0.5), 10.0, 0.02));
    CHECK(about(falls(1760.0, 0.1, 0.2, 0.5), 40.0, 0.02));
    /* each stops as many times as far down as it falls fast */
    p = harmonics(3);
    p.decay = 100.0f;
    p.sustain = -6.0f;
    p.damp = 1.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(1.0);
    measure_harmonics(220.0, 3, 0.5, 0.4);
    for (int k = 0; k < 3; k++)
        CHECK(about(db(part[k]) - db(ONE / sqrt(3.0)), -6.0 * (k + 1), 0.01));
    /* and is over when it has fallen 84 dB, while the note goes on */
    p.decay = 20.0f;
    p.sustain = -200.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(QUIET_DB / 60.0 - 0.02);
    CHECK(voice.gain[2] > 0.0f);
    run(0.04);
    CHECK(voice.gain[2] == 0.0f);
    CHECK(voice.gain[1] > 0.0f);
    run(QUIET_DB / 40.0 - QUIET_DB / 60.0 - 0.04);
    CHECK(voice.gain[1] > 0.0f);
    run(0.04);
    CHECK(voice.gain[1] == 0.0f);
    CHECK(voice.gain[0] > 0.0f);
}

static void higher_notes_die_sooner(void)
{
    static const float keys[] = { 0.0f, 0.5f, 1.0f, 2.0f };
    static const float notes[] = { 48.0f, 60.0f, 66.0f, 72.0f, 84.0f };
    add_patch_t p = blank();

    p.decay = 10.0f;
    p.sustain = -200.0f;
    p.release = 100.0f;
    for (int i = 0; i < 4; i++) {
        p.key_decay = keys[i];
        for (int j = 0; j < 5; j++) {
            double f = hz((double)notes[j]);
            double times = pow(2.0, (double)keys[i] * ((double)notes[j] - 60.0) / 12.0);

            strike(&p, RATE, notes[j], 127.0f, NULL);
            run(0.5);
            CHECK(about(falls(f, 0.1, 0.1, 0.2), 10.0 * times, 0.01 * times + 0.01));
            /* once the key is up too */
            add_voice_off(&voice);
            run(0.2);
            if (100.0 * times < 250.0)
                CHECK(about(falls(f, 0.52, 0.04, 0.08), 100.0 * times, 0.1 * times));
        }
    }
}

static void release(void)
{
    add_patch_t p = harmonics(2);
    int last;

    p.release = 100.0f;
    p.damp = 1.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(0.2);
    CHECK(about(loud(220.0, 0.05, 0.1), ONE / sqrt(2.0), 1e-4));
    add_voice_off(&voice);
    run(0.3);
    CHECK(about(falls(220.0, 0.22, 0.05, 0.1), 100.0, 0.05));
    CHECK(about(falls(440.0, 0.22, 0.05, 0.1), 200.0, 0.1));
    /* 84 dB down it is over, and then not a sample of it is played */
    run(QUIET_DB / 100.0 - 0.3 - 0.01);
    CHECK(add_voice_level(&voice, &prog) > 0.0f);
    CHECK(voice.gain[1] == 0.0f);
    run(0.02);
    CHECK(add_voice_level(&voice, &prog) == 0.0f);
    run(0.5);
    CHECK(all_zero(wave + at - 24000, 24000));
    CHECK(voice.env == -16.0f);         /* and there it stays */

    /* so many dB a second, at any rate */
    p = blank();
    p.release = 100.0f;
    for (int r = 0; r < 3; r++) {
        strike(&p, r == 0 ? 44100.0f : r == 1 ? 96000.0f : 8000.0f, 69.0f, 127.0f, NULL);
        run(0.1);
        add_voice_off(&voice);
        run(0.3);
        CHECK(about(falls(440.0, 0.12, 0.05, 0.1), 100.0, 0.05));
    }

    /* The last of it goes to nothing in a block's straight line too: there
     * is little to step from so far down, and it is not stepped from. */
    p.ratio[0] = 24.0f;                 /* 10560 Hz: any four samples have most of a peak */
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.05);
    add_voice_off(&voice);
    run(1.0);
    last = at / ADD_BLOCK - 1;
    while (last > 0 && all_zero(wave + last * ADD_BLOCK, ADD_BLOCK))
        last--;
    CHECK(last > 2 && last < at / ADD_BLOCK - 2);
    CHECK(peak(wave + (last - 1) * ADD_BLOCK, ADD_BLOCK) > 0.0);
    CHECK(peak(wave + last * ADD_BLOCK + ADD_BLOCK - 4, 4) < 0.3 * peak(wave + (last - 1) * ADD_BLOCK, ADD_BLOCK));

    /* from wherever it had fallen to */
    p = blank();
    p.decay = 100.0f;
    p.sustain = -20.0f;
    p.release = 50.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.5);
    add_voice_off(&voice);
    run(0.5);
    CHECK(about(db(loud(440.0, 0.675, 0.05)) - db(ONE), -20.0 - 50.0 * 0.2, 0.05));

    /* No note is let go slower than 10 dB a second, however low it is and
     * however much slower the patch has low notes die: so every voice is
     * over 8.5 s after its key is up. */
    p = blank();
    p.ratio[0] = 16.0f;
    p.release = 10.0f;
    p.key_decay = 2.0f;
    strike(&p, 8000.0f, 0.0f, 127.0f, NULL);
    run(0.2);
    add_voice_off(&voice);
    run(QUIET_DB / 10.0 - 0.05);
    CHECK(about(falls(hz(0.0) * 16.0, 1.2, 1.0, 5.0), 10.0, 0.01));
    CHECK(add_voice_level(&voice, &prog) > 0.0f);
    run(0.1);
    CHECK(add_voice_level(&voice, &prog) == 0.0f);
    /* and a patch may not ask for slower: 9.99 is refused (patches_checked) */

    /* the fastest release is no click: a block's fall is spread over the block */
    p = blank();
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    run(0.1);
    add_voice_off(&voice);
    run(0.1);
    CHECK(step(wave, at) < ONE * (2.0 * PI * 440.0 / RATE + 1.0 / ADD_BLOCK) * 1.01);
    CHECK(all_zero(wave + at - 2400, 2400));
}

/* ---------------------------------------------------------- to a tuning --- */

static void partials_to_a_tuning(void)
{
    static const int steps[] = { 5, 7, 13, 12 };
    static float first[48000];
    add_patch_t p = harmonics(12);
    float moved[ADD_PARTIALS];
    tuning_t t;

    p.tilt = 3.0f;
    for (int i = 0; i < 4; i++) {
        double one = 1200.0 / steps[i];

        CHECK(tuning_equal(&t, steps[i], 1200.0f));
        CHECK(add_program(&prog, &p, RATE));
        for (int k = 0; k < ADD_PARTIALS; k++)
            moved[k] = tuning_match(&t, 0.0f, prog.cents[k], 1.0f) - prog.cents[k];
        CHECK(moved[0] == 0.0f);
        strike(&p, RATE, 57.0f, 127.0f, moved);
        run(2.0);
        for (int k = 0; k < 12; k++) {
            double want = 220.0 * pow(2.0, ((double)prog.cents[k] + (double)moved[k]) / 1200.0);
            double got = cents(pitch(wave + 24000, 48000, want, RATE) / 220.0);

            /* each is on a step of the tuning: the one that was nearest */
            CHECK(about(got / one, floor(got / one + 0.5), 0.002));
            CHECK(fabs(got - cents(k + 1.0)) <= one / 2.0 + 0.01);
        }
    }

    /* part of the way, and from a note that is not the tuning's first */
    CHECK(tuning_equal(&t, 5, 1200.0f));
    for (int k = 0; k < ADD_PARTIALS; k++)
        moved[k] = tuning_match(&t, 720.0f, prog.cents[k], 0.5f) - prog.cents[k];
    strike(&p, RATE, 64.2f, 127.0f, moved);
    run(2.0);
    for (int k = 2; k < 5; k += 2) {
        double to = k == 2 ? 1920.0 : 2880.0;       /* 8 and 12 steps of 240 */
        double want = (cents(k + 1.0) + to) / 2.0;
        double f = hz(64.2) * pow(2.0, want / 1200.0);

        CHECK(about(cents(pitch(wave + 24000, 48000, f, RATE) / hz(64.2)), want, 0.01));
    }

    /* nothing moved is the same as none to move */
    memset(moved, 0, sizeof moved);
    strike(&p, RATE, 57.0f, 100.0f, moved);
    run(1.0);
    memcpy(first, wave, sizeof first);
    strike(&p, RATE, 57.0f, 100.0f, NULL);
    run(1.0);
    CHECK(memcmp(first, wave, sizeof first) == 0);
    /* and each partial is moved by what is said for it, up or down */
    for (int k = 0; k < ADD_PARTIALS; k++)
        moved[k] = k % 2 ? 50.0f * (float)k : -30.0f * (float)k;
    strike(&p, RATE, 57.0f, 127.0f, moved);
    run(2.0);
    for (int k = 0; k < 12; k++) {
        double want = 220.0 * (k + 1) * pow(2.0, (double)moved[k] / 1200.0);

        CHECK(about(cents(pitch(wave + 24000, 48000, want, RATE) / want), 0.0, 0.01));
    }

    /* a partial moved out of hearing, or to nowhere, is left out, and the
     * others have the power */
    p = harmonics(3);
    for (int i = 0; i < 3; i++) {
        memset(moved, 0, sizeof moved);
        moved[1] = i == 0 ? NAN : i == 1 ? INFINITY : -INFINITY;
        strike(&p, RATE, 57.0f, 127.0f, moved);
        run(1.0);
        CHECK(voice.inc[1] == 0);
        CHECK(voice.gain[1] == 0.0f);
        CHECK(loud(440.0, 0.25, 0.5) < ONE * 1e-6);
        CHECK(about(loud(220.0, 0.25, 0.5), ONE / sqrt(2.0), 1e-4));
        CHECK(about(loud(660.0, 0.25, 0.5), ONE / sqrt(2.0), 1e-4));
    }
}

/* --------------------------------------------------------- on one pitch --- */

/* By how much each partial of a patch is moved to be in a tuning all of
 * the way, for a note that is `from` cents above the tuning's first, and
 * where that puts it. The patch is made a program at RATE. */
static void all_the_way(const add_patch_t *p, const tuning_t *t, float from, float *moved, float *to)
{
    CHECK(add_program(&prog, p, RATE));
    for (int k = 0; k < ADD_PARTIALS; k++) {
        to[k] = tuning_match(t, from, prog.cents[k], 1.0f);
        moved[k] = to[k] - prog.cents[k];
    }
}

/* The power of all that the voice plays: 1 is one sine at its loudest. */
static double played(void)
{
    double sum = 0.0;

    for (int k = 0; k < ADD_PARTIALS; k++)
        sum += (double)voice.gain[k] * voice.gain[k];
    return sum;
}

static void on_one_pitch(void)
{
    static const float scale[] = { 300.0f, 500.0f, 700.0f, 1000.0f, 1200.0f };
    add_patch_t p = blank();
    float moved[ADD_PARTIALS], to[ADD_PARTIALS];
    tuning_t t;
    double f = 110.0 * pow(2.0, 17.0 / 5.0), secs;
    int pairs = 0, threes = 0;

    /* Five steps to the octave have the tenth and the eleventh multiple
     * of a note on one step, the seventeenth. Two sines there would be
     * whatever their places in the cycle made of them, and as the voice
     * begins them, nothing. They are one sine with the power of both. */
    p.partials = 2;
    p.ratio[0] = 10.0f;
    p.ratio[1] = 11.0f;
    CHECK(tuning_equal(&t, 5, 1200.0f));
    all_the_way(&p, &t, 0.0f, moved, to);
    CHECK(to[0] == 17.0f * 240.0f && to[1] == 17.0f * 240.0f);
    strike(&p, RATE, 45.0f, 127.0f, moved);
    CHECK(voice.with[0] == 0 && voice.with[1] == 0);
    run(1.0);
    CHECK(about(loud(f, 0.25, 0.5), ONE, ONE * 1e-4));
    CHECK(about(pitch(wave + 12000, 24000, f, RATE), f, 0.01));
    CHECK(about(voice.gain[0], 1.0, 1e-5) && voice.gain[1] == 0.0f);
    CHECK(about(add_voice_level(&voice, &prog), 1.0, 1e-5));
    CHECK(peak(wave, at) < ONE * 1.0001);

    /* Beside one that is alone they have what is theirs, however loud each is. */
    p.partials = 3;
    p.ratio[0] = 1.0f;
    p.ratio[1] = 10.0f;
    p.ratio[2] = 11.0f;
    p.level[2] = -6.0206f;              /* a quarter of the power of each of the others */
    all_the_way(&p, &t, 0.0f, moved, to);
    strike(&p, RATE, 45.0f, 127.0f, moved);
    CHECK(voice.with[0] == 0 && voice.with[1] == 1 && voice.with[2] == 1);
    run(1.0);
    CHECK(about(loud(110.0, 0.25, 0.5), ONE * sqrt(1.0 / 2.25), ONE * 1e-4));
    CHECK(about(loud(f, 0.25, 0.5), ONE * sqrt(1.25 / 2.25), ONE * 1e-4));
    CHECK(about(played(), 1.0, 1e-5));

    /* Each dies as fast as it would alone: a tenth multiple at ten times
     * the note's 10 dB a second and an eleventh at eleven times. */
    p = blank();
    p.partials = 2;
    p.ratio[0] = 10.0f;
    p.ratio[1] = 11.0f;
    p.decay = 10.0f;
    p.sustain = -200.0f;
    p.damp = 1.0f;
    all_the_way(&p, &t, 0.0f, moved, to);
    strike(&p, RATE, 45.0f, 127.0f, moved);
    run(0.3);
    secs = at / (double)RATE;
    CHECK(about(db(voice.gain[0]), 10.0 * log10(0.5 * (pow(10.0, -10.0 * secs) + pow(10.0, -11.0 * secs))), 0.01));
    secs = 0.275;                       /* and so it is heard, in the 50 ms about then */
    CHECK(about(db(loud(f, 0.25, 0.05) / ONE),
                10.0 * log10(0.5 * (pow(10.0, -10.0 * secs) + pow(10.0, -11.0 * secs))), 0.1));

    /* A patch may put them on one pitch itself, and any number of them:
     * all are with the first that is there. */
    p = blank();
    p.partials = 5;
    for (int k = 0; k < 4; k++)
        p.ratio[k] = 2.0f;
    p.ratio[4] = 1.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    for (int k = 0; k < 4; k++)
        CHECK(voice.with[k] == 0);
    CHECK(voice.with[4] == 4);
    run(1.0);
    CHECK(about(loud(440.0, 0.25, 0.5), ONE * sqrt(4.0 / 5.0), ONE * 1e-4));
    CHECK(about(loud(220.0, 0.25, 0.5), ONE * sqrt(1.0 / 5.0), ONE * 1e-4));

    /* One pitch is 0.013 cents wide: two that are 0.01 apart are one,
     * above or below, and two that are 0.02 apart are two. */
    p = harmonics(2);
    p.ratio[1] = 1.0f;
    for (int i = 0; i < 4; i++) {
        moved[0] = 0.0f;
        moved[1] = (i < 2 ? 0.01f : 0.02f) * (i % 2 ? -1.0f : 1.0f);
        strike(&p, RATE, 93.0f, 127.0f, moved);
        CHECK(voice.with[0] == 0);
        CHECK(voice.with[1] == (i < 2 ? 0 : 1));
        CHECK(voice.inc[1] != voice.inc[0]);
    }
    /* and it is counted from the first that is there: a third that is
     * within it of the second, and not of the first, is by itself */
    p = harmonics(3);
    p.ratio[1] = p.ratio[2] = 1.0f;
    moved[0] = 0.0f;
    moved[1] = 0.0106f;
    moved[2] = 0.0211f;
    strike(&p, RATE, 93.0f, 127.0f, moved);
    CHECK(voice.with[1] == 0 && voice.with[2] == 2);
    run(0.1);
    CHECK(about(played(), 1.0, 1e-5));
    CHECK(voice.gain[0] > 0.0f && voice.gain[1] == 0.0f && voice.gain[2] > 0.0f);
    /* and one that is within it of two is with the first of them */
    moved[1] = 0.0211f;
    moved[2] = 0.0106f;
    strike(&p, RATE, 93.0f, 127.0f, moved);
    CHECK(voice.with[1] == 1 && voice.with[2] == 0);

    /* What is left out as too high is with nothing, and nothing is with it. */
    p = harmonics(4);
    p.ratio[0] = p.ratio[1] = 60.0f;
    p.ratio[2] = p.ratio[3] = 1.0f;
    strike(&p, RATE, 69.0f, 127.0f, NULL);
    CHECK(voice.inc[0] == 0 && voice.inc[1] == 0);
    CHECK(voice.with[0] == 0 && voice.with[1] == 1 && voice.with[2] == 2 && voice.with[3] == 2);
    run(0.5);
    CHECK(about(loud(440.0, 0.1, 0.3), ONE, ONE * 1e-4));

    /* Whatever the tuning and the note, the partials that it puts on one
     * pitch are found to be on one, the others are not, and what is
     * played has one sine's power. */
    for (int i = 0; i < 5; i++) {
        p = harmonics(ADD_PARTIALS);
        p.tilt = 2.0f;
        if (i < 4)
            CHECK(tuning_equal(&t, i == 0 ? 5 : i == 1 ? 7 : i == 2 ? 3 : 13, i == 3 ? 1901.955f : 1200.0f));
        else
            CHECK(tuning_set(&t, scale, 5));
        for (int d = -14; d <= 14; d++) {
            float from = tuning_cents(&t, d);

            all_the_way(&p, &t, from, moved, to);
            strike(&p, RATE, 45.0f + from / 100.0f, 127.0f, moved);
            for (int k = 0; k < ADD_PARTIALS; k++) {
                int first = k, same = 0;

                for (int l = k - 1; l >= 0; l--)
                    if (to[l] == to[k]) {
                        first = l;
                        same++;
                    }
                if (voice.inc[k])
                    CHECK_EQ(voice.with[k], first);
                pairs += same == 1;
                threes += same == 2;
            }
            run(4.0 * ADD_BLOCK / RATE);
            CHECK(about(played(), 1.0, 1e-4));
        }
    }
    CHECK(pairs > 100 && threes > 20);

    /* sixteen whole multiples in five steps to the octave: thirteen pitches */
    p = harmonics(ADD_PARTIALS);
    CHECK(tuning_equal(&t, 5, 1200.0f));
    all_the_way(&p, &t, 0.0f, moved, to);
    strike(&p, RATE, 45.0f, 127.0f, moved);
    run(1.0);
    CHECK(about(loud(110.0, 0.25, 0.5), ONE * sqrt(1.0 / 16.0), ONE * 1e-4));
    CHECK(about(loud(f, 0.25, 0.5), ONE * sqrt(2.0 / 16.0), ONE * 1e-4));
    CHECK(about(loud(110.0 * pow(2.0, 19.0 / 5.0), 0.25, 0.5), ONE * sqrt(2.0 / 16.0), ONE * 1e-4));
    CHECK(about(loud(110.0 * 16.0, 0.25, 0.5), ONE * sqrt(2.0 / 16.0), ONE * 1e-4));
}

/* ------------------------------------------------------------- too high --- */

static void too_high(void)
{
    add_patch_t p = harmonics(8);

    /* Note 120 is 8372 Hz. Its third partial would be over the half of
     * 48000 and come back down as a tone that is no partial of anything:
     * it is left out, with all above it, and what is under has the power. */
    strike(&p, RATE, 120.0f, 127.0f, NULL);
    run(1.0);
    CHECK(about(loud(hz(120.0), 0.25, 0.5), ONE / sqrt(2.0), 1e-4));
    CHECK(about(loud(hz(120.0) * 2.0, 0.25, 0.5), ONE / sqrt(2.0), 1e-4));
    for (int k = 2; k < 8; k++) {
        double f = hz(120.0) * (k + 1);

        f = fabs(f - 48000.0 * floor(f / 48000.0 + 0.5));       /* where it would come back */
        CHECK(voice.inc[k] == 0);
        CHECK(loud(f, 0.25, 0.5) < ONE * 1e-5);
    }
    /* the limit is 0.45 of the rate: at a higher rate there are more */
    strike(&p, 96000.0f, 120.0f, 127.0f, NULL);
    run(1.0);
    for (int k = 0; k < 8; k++)
        CHECK((voice.inc[k] != 0) == (hz(120.0) * (k + 1) < 0.45 * 96000.0));
    CHECK(voice.inc[4] != 0 && voice.inc[5] == 0);
    measure_harmonics(hz(120.0), 5, 0.25, 0.5);
    CHECK(about(whole, 1.0, 1e-3));
    strike(&p, RATE, 108.0f, 127.0f, NULL);      /* 4186 Hz: five fit under 21600 */
    CHECK(voice.inc[4] != 0 && voice.inc[5] == 0);
    /* and what is between it and the half is left out as well */
    p = blank();
    strike(&p, RATE, 136.3f, 127.0f, NULL);     /* 21465 Hz */
    CHECK(voice.inc[0] != 0);
    strike(&p, RATE, 137.2f, 127.0f, NULL);     /* 22610 Hz */
    CHECK(voice.inc[0] == 0);
    /* What is left out has no say in how loud the rest is, however loud
     * it would have been itself, and whichever of them it is. */
    for (int i = 0; i < 2; i++) {
        p = blank();
        p.partials = 2;
        p.ratio[i] = 1.0f;
        p.ratio[1 - i] = 64.0f;
        p.level[i] = -90.0f;
        strike(&p, RATE, 69.0f, 127.0f, NULL);
        run(0.5);
        CHECK(voice.inc[i] != 0 && voice.inc[1 - i] == 0);
        CHECK(about(loud(440.0, 0.1, 0.3), ONE, ONE * 1e-4));
    }
    /* a note with nothing under the limit is silence */
    p = harmonics(3);
    p.ratio[0] = 4.0f;
    p.ratio[1] = 3.0f;
    strike(&p, RATE, 120.0f, 127.0f, NULL);
    run(0.5);
    CHECK(all_zero(wave, at));
    CHECK(add_voice_level(&voice, &prog) == 0.0f);
}

/* ------------------------------------------------- one sine's power, always --- */

static void as_loud_as_one_sine(void)
{
    seed = 7;
    for (int round = 0; round < 40; round++) {
        int n = 1 + (int)rnd(ADD_PARTIALS);
        add_patch_t p = harmonics(n);
        float note = 36.0f + (float)rnd(30);

        for (int k = 0; k < n; k++)
            p.level[k] = rnd(3) ? -frand(0.0f, 40.0f) : 0.0f;
        p.tilt = rnd(4) ? frand(0.0f, 24.0f) : 0.0f;
        p.press_tilt = frand(0.0f, 24.0f);
        strike(&p, RATE, note, 127.0f, NULL);
        voice.pressure_to = (float)rnd(3) * 0.5f;
        run(0.7);
        measure_harmonics(hz((double)note), n, 0.2, 0.5);
        CHECK(about(whole, 1.0, 2e-3));
    }
}

/* ------------------------------------------------- where each begins --- */

/* M. Schroeder's rule, counted here again: each partial is behind the one
 * before it by the share of the power that is under it. */
static double begins(const add_patch_t *p, int k)
{
    double open = p->tilt > p->press_tilt ? (double)p->tilt - (double)p->press_tilt : 0.0;
    double share[ADD_PARTIALS], all = 0.0, turns = 0.0;

    for (int l = 0; l < p->partials; l++) {
        double oct = log2((double)p->ratio[l]);

        share[l] = pow(10.0, ((double)p->level[l] - open * (oct > 0.0 ? oct : 0.0)) / 10.0);
        all += share[l];
    }
    for (int l = 0; l < k; l++)
        turns -= (k - l) * share[l] / all;
    return turns - floor(turns);
}

static double apart(double a, double b)     /* two places in a cycle */
{
    double d = a - b;

    return fabs(d - floor(d + 0.5));
}

static void where_partials_begin(void)
{
    add_patch_t p = harmonics(ADD_PARTIALS);
    double flat, tilted;

    /* Sixteen sines as loud as each other, all begun at 0, would peak at
     * three times one sine of their power. Begun where they are, it is
     * under one and a half times. */
    strike(&p, RATE, 45.0f, 127.0f, NULL);
    run(1.0);
    measure_harmonics(110.0, ADD_PARTIALS, 0.25, 0.5);
    CHECK(about(whole, 1.0, 1e-3));
    flat = peak(wave + 4800, at - 4800);
    CHECK(flat < 1.45 * ONE);
    CHECK(flat > ONE);
    for (int k = 0; k < ADD_PARTIALS; k++) {
        CHECK(apart((double)prog.phase[k] / 4294967296.0, begins(&p, k)) < 1e-4);
        CHECK(out_of_step(k, 9600, 24000) < 1e-3);
    }
    CHECK(prog.phase[0] == 0);
    CHECK(prog.phase[1] != 0 && prog.phase[2] != prog.phase[1]);

    /* It is counted for the voice at its brightest, where the peak would
     * be highest: a key pressed all the way. */
    p.tilt = 6.0f;
    p.press_tilt = 4.0f;
    p.vel_tilt = 9.0f;
    for (int k = 0; k < ADD_PARTIALS; k++)
        p.level[k] = k % 3 ? -3.0f : 0.0f;
    strike(&p, RATE, 45.0f, 127.0f, NULL);
    run(0.5);
    tilted = peak(wave + 4800, at - 4800);
    CHECK(tilted < 1.8 * ONE);
    for (int k = 0; k < ADD_PARTIALS; k++)
        CHECK(apart((double)prog.phase[k] / 4294967296.0, begins(&p, k)) < 1e-4);
    voice.pressure_to = 1.0f;
    run(1.0);
    CHECK(peak(wave + at - 24000, 24000) < 1.6 * ONE);
    /* more of it than there is tilt opens it no further */
    p.press_tilt = 20.0f;
    CHECK(add_program(&prog, &p, RATE));
    for (int k = 0; k < ADD_PARTIALS; k++)
        CHECK(apart((double)prog.phase[k] / 4294967296.0, begins(&p, k)) < 1e-4);
    /* fewer of them: the share is of the power that there is */
    for (int n = 2; n <= 7; n++) {
        p = harmonics(n);
        p.level[1] = -4.0f;
        CHECK(add_program(&prog, &p, RATE));
        for (int k = 0; k < n; k++)
            CHECK(apart((double)prog.phase[k] / 4294967296.0, begins(&p, k)) < 1e-4);
        CHECK(prog.phase[1] != 0);
        /* and a partial that there is not begins at 0 like the first */
        for (int k = n; k < ADD_PARTIALS; k++)
            CHECK(prog.phase[k] == 0);
    }

    /* A partial that the tilt has under everything is not played, but it
     * turns all the same: when the pressure brings it out it is where it
     * would have been. */
    p = harmonics(4);
    p.tilt = 48.0f;
    p.press_tilt = 48.0f;
    strike(&p, RATE, 45.0f, 127.0f, NULL);
    run(0.5);
    CHECK(voice.gain[3] == 0.0f);
    CHECK(voice.gain[0] > 0.9f);
    voice.pressure_to = 1.0f;
    run(1.0);
    CHECK(about(voice.gain[3], 0.5, 1e-3));
    for (int k = 0; k < 4; k++)
        CHECK(out_of_step(k, at - 24000, 24000) < 1e-3);
}

/* ---------------------------------------------- into what is there, faded --- */

static void fades_and_adds(void)
{
    add_patch_t p = harmonics(5);
    static float plain[4 * ADD_BLOCK], faded[4 * ADD_BLOCK + 8];
    static const float f0[] = { 1.0f, 0.0f, 0.5f, 1.0f }, f1[] = { 0.0f, 1.0f, 0.5f, 1.0f };
    add_voice_t twin;

    p.tilt = 3.0f;
    p.decay = 50.0f;
    p.sustain = -200.0f;
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    run(0.1);
    twin = voice;
    at = 0;
    run(4.0 * ADD_BLOCK / RATE);
    memcpy(plain, wave, sizeof plain);

    /* the same four blocks again, each faded: out, in, half, and not */
    memset(faded, 0, sizeof faded);
    for (int b = 0; b < 4; b++)
        add_voice_render(&twin, &prog, faded + b * ADD_BLOCK, f0[b], f1[b]);
    for (int b = 0; b < 4; b++)
        for (int i = 0; i < ADD_BLOCK; i++) {
            double by = (double)f0[b] + ((double)f1[b] - (double)f0[b]) * i / ADD_BLOCK;

            /* a straight line from the one to the other, were the voice
             * as loud all through the block: and it all but is */
            CHECK(about(faded[b * ADD_BLOCK + i], by * (double)plain[b * ADD_BLOCK + i], 2e-4));
        }
    CHECK(fabs(faded[0] - plain[0]) < 1e-7);
    CHECK(fabs(faded[ADD_BLOCK - 1]) < 0.02 && fabs(faded[ADD_BLOCK]) < 1e-7);
    /* a fade is what is played of the voice, and nothing of what it is */
    CHECK(memcmp(faded + 3 * ADD_BLOCK, plain + 3 * ADD_BLOCK, ADD_BLOCK * sizeof plain[0]) == 0);
    CHECK(memcmp(&twin, &voice, sizeof voice) == 0);
    /* and a block is ADD_BLOCK samples, not one more */
    CHECK(all_zero(faded + 4 * ADD_BLOCK, 8));

    /* the voice is added to what is there */
    strike(&p, RATE, 57.0f, 127.0f, NULL);
    twin = voice;
    run(2.0 * ADD_BLOCK / RATE);
    for (int i = 0; i < 2 * ADD_BLOCK; i++)
        faded[i] = i % 2 ? 0.5f : -0.25f;
    add_voice_render(&twin, &prog, faded, 1.0f, 1.0f);
    add_voice_render(&twin, &prog, faded + ADD_BLOCK, 1.0f, 1.0f);
    for (int i = 0; i < 2 * ADD_BLOCK; i++)
        CHECK(about(faded[i], (i % 2 ? 0.5 : -0.25) + (double)wave[i], 1e-6));
    CHECK(peak(wave, 2 * ADD_BLOCK) > 0.05);
}

/* ----------------------------------------------------------- no clicks --- */

static void no_clicks(void)
{
    add_patch_t p = harmonics(6);
    double most = 0.0, slope_most = 0.0;

    /* Whatever is done to a key, the voice goes from one sample to the
     * next by no more than its partials turn and a block's ramp allows. */
    p.tilt = 3.0f;
    p.vel_tilt = 6.0f;
    p.press_tilt = 3.0f;
    p.press_level = 6.0f;
    p.decay = 30.0f;
    p.sustain = -20.0f;
    p.damp = 1.0f;
    CHECK(add_program(&prog, &p, RATE));
    for (int k = 0; k < 6; k++)
        slope_most += 2.0 * PI * 220.0 * (k + 1) / RATE;
    for (int round = 0; round < 6; round++) {
        strike(&p, RATE, 57.0f, round % 2 ? 127.0f : 40.0f, NULL);
        run(0.02 + 0.013 * round);
        voice.pressure_to = 1.0f;
        run(0.03);
        voice.pressure_to = round % 3 ? 0.0f : 0.3f;
        run(0.05);
        add_voice_off(&voice);
        run(0.05);
        if (step(wave, at) > most)
            most = step(wave, at);
        CHECK(isfinite(peak(wave, at)));
    }
    /* each partial is at most twice one sine (pressed), over the root of their number */
    CHECK(most < 2.0 * ONE * (slope_most + 6.0 / ADD_BLOCK) / sqrt(6.0) * 1.2);
    CHECK(most > 0.01);
}

/* ------------------------------------------------------ anything at all --- */

static float either(float lo, float hi)     /* an end of the range as often as not */
{
    unsigned r = rnd(4);

    return r == 0 ? lo : r == 1 ? hi : frand(lo, hi);
}

static void anything_at_all(void)
{
    static const float rates[] = { 8000.0f, 11025.0f, 22050.0f, 48000.0f, 96000.0f };
    static float block[ADD_BLOCK];
    float moved[ADD_PARTIALS];

    seed = 99;
    for (int round = 0; round < 80; round++) {
        add_patch_t p = blank();
        float rate = rates[rnd(5)];
        double most = 0.0;
        bool finite = true;
        int blocks;

        p.partials = (uint8_t)(1 + rnd(ADD_PARTIALS));
        for (int k = 0; k < p.partials; k++) {
            p.ratio[k] = rnd(3) ? (float)(k + 1) : either(0.0625f, 64.0f);
            p.level[k] = rnd(3) ? 0.0f : either(-96.0f, 0.0f);
        }
        p.tilt = either(0.0f, 48.0f);
        p.vel_tilt = either(0.0f, 48.0f);
        p.press_tilt = either(0.0f, 48.0f);
        p.vel_level = either(0.0f, 96.0f);
        p.press_level = either(0.0f, 6.0f);
        p.attack = rnd(2) ? 0.0f : either(0.0f, 0.3f);
        p.decay = either(0.0f, 1000.0f);
        p.sustain = either(-200.0f, 0.0f);
        p.release = either(10.0f, 10000.0f);
        p.damp = either(0.0f, 2.0f);
        p.key_decay = either(0.0f, 2.0f);
        CHECK(add_patch_ok(&p));
        for (int k = 0; k < ADD_PARTIALS; k++)
            moved[k] = frand(-1300.0f, 1300.0f);
        CHECK(add_program(&prog, &p, rate));
        add_voice_on(&voice, &prog, frand(-10.0f, 150.0f), frand(-10.0f, 140.0f), rnd(2) ? moved : NULL);

        /* the key is held and pressed this way and that, then let go */
        blocks = (int)(0.3f * rate / ADD_BLOCK);
        for (int b = 0; b < blocks; b++) {
            if (rnd(8) == 0)
                voice.pressure_to = either(0.0f, 1.0f);
            memset(block, 0, sizeof block);
            add_voice_render(&voice, &prog, block, 1.0f, 1.0f);
            for (int i = 0; i < ADD_BLOCK; i++)
                finite = finite && isfinite(block[i]);
            if (peak(block, ADD_BLOCK) > most)
                most = peak(block, ADD_BLOCK);
            CHECK(add_voice_level(&voice, &prog) >= 0.0f && add_voice_level(&voice, &prog) <= 2.0f);
        }
        CHECK(finite);
        /* n partials with one sine's power are at most the root of n
         * times one sine, and pressure makes it twice that at most */
        CHECK(most <= 2.0 * ONE * sqrt((double)p.partials) * 1.001);

        /* 8.5 s after it is let go there is nothing left of any voice */
        add_voice_off(&voice);
        blocks = (int)(8.5f * rate / ADD_BLOCK);
        for (int b = 0; b < blocks && add_voice_level(&voice, &prog) > 0.0f; b++) {
            memset(block, 0, sizeof block);
            add_voice_render(&voice, &prog, block, 1.0f, 1.0f);
        }
        CHECK(add_voice_level(&voice, &prog) == 0.0f);
        for (int b = 0; b < 4; b++) {
            memset(block, 0, sizeof block);
            add_voice_render(&voice, &prog, block, 1.0f, 1.0f);
            CHECK(all_zero(block, ADD_BLOCK));
        }
    }
}

int main(void)
{
    RUN(patches_checked);
    RUN(one_sine);
    RUN(partials_where_asked);
    RUN(tilt);
    RUN(velocity);
    RUN(pressure);
    RUN(attack);
    RUN(decay);
    RUN(higher_partials_die_sooner);
    RUN(higher_notes_die_sooner);
    RUN(release);
    RUN(partials_to_a_tuning);
    RUN(on_one_pitch);
    RUN(too_high);
    RUN(as_loud_as_one_sine);
    RUN(where_partials_begin);
    RUN(fades_and_adds);
    RUN(no_clicks);
    RUN(anything_at_all);
    return T_DONE();
}
