/* The instrument in synth/, by the numbers: what comes out is measured
 * (how high, how loud, which partials) and held against what the patch
 * asks for. Nothing here can say whether it sounds good. */
#include <math.h>
#include <string.h>

#include "synth.h"
#include "t.h"

#define PI      3.14159265358979323846
#define RATE    48000.0f
#define ONE     0.18            /* a voice at its loudest, in the output (VOICE_GAIN in fm.c) */

static float wave[4 * 48000];
static synth_t synth;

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

/* The Bessel function J_n(x), which says how loud each partial of a
 * modulated sine is. */
static double bessel(int n, double x)
{
    double sum = 0.0;
    const int steps = 4000;

    for (int i = 0; i < steps; i++) {
        double t = PI * (i + 0.5) / steps;

        sum += cos(n * t - x * sin(t));
    }
    return sum / steps;
}

/* -------------------------------------------------------------- patches --- */

/* A patch in which nothing sounds until an operator is given an output
 * level: every envelope is up at once and stays, and is gone at once. */
static fm_patch_t blank(int algorithm)
{
    fm_patch_t p;

    memset(&p, 0, sizeof p);
    strcpy(p.name, "TEST");
    p.algorithm = (uint8_t)algorithm;
    p.key_sync = 1;
    p.transpose = 24;
    memset(p.pitch_level, 50, sizeof p.pitch_level);
    for (int k = 0; k < FM_OPS; k++) {
        for (int i = 0; i < 4; i++) {
            p.op[k].rate[i] = 99;
            p.op[k].level[i] = i < 3 ? 99 : 0;
        }
        p.op[k].coarse = 1;
    }
    return p;
}

/* One sine: operator 1 of algorithm 32, which has six carriers, so at its
 * loudest it is ONE / 6. */
static fm_patch_t sine(void)
{
    fm_patch_t p = blank(32);

    p.op[0].out = 99;
    return p;
}

/* Play `note` with `p` for `skip` seconds, then keep the next `n` samples
 * in wave[]. */
static void play(const fm_patch_t *p, float rate, float note, float velocity, double skip, int n)
{
    int left = (int)(skip * rate);

    CHECK(synth_init(&synth, rate));
    CHECK(synth_patch(&synth, p));
    synth_note_on(&synth, 1, note, velocity);
    while (left > 0) {
        int c = left > 4096 ? 4096 : left;

        synth_render(&synth, wave, NULL, c);
        left -= c;
    }
    synth_render(&synth, wave, NULL, n);
}

/* An LFO that does nothing, for a voice that is played by itself. */
static const fm_lfo_t *still(void)
{
    static fm_lfo_t lfo;

    fm_lfo_reset(&lfo);
    return &lfo;
}

/* --------------------------------------------------------------- tables --- */

static void sine_table(void)
{
    double worst = 0.0;

    fm_init();
    for (uint32_t p = 0; p < (1u << 24); p += 1237) {
        double e = fabs(fm_sin24(p) - sin(2.0 * PI * p / 16777216.0));

        if (e > worst)
            worst = e;
    }
    CHECK(worst < 2e-6);
    CHECK(fm_sin24(0) == 0.0f);
    CHECK(fm_sin24(1u << 23) == 0.0f);
    CHECK(fm_sin24(1u << 22) == 1.0f);
    CHECK(fm_sin24(3u << 22) == -1.0f);
    /* only 24 bits count: what is above them is whole cycles */
    CHECK(fm_sin24((1u << 24) + 12345) == fm_sin24(12345));
    CHECK(fm_sin24((uint32_t)-4194304) == -1.0f);
}

static void gain_table(void)
{
    double worst = 0.0;

    fm_init();
    for (double x = -13.99; x <= 1.0; x += 0.00731) {
        double e = fabs(fm_gain((float)x) / pow(2.0, (double)(float)x) - 1.0);

        if (e > worst)
            worst = e;
    }
    CHECK(worst < 1e-5);
    CHECK(fm_gain(0.0f) == 1.0f);
    CHECK(fm_gain(-1.0f) == 0.5f);
    CHECK(fm_gain(1.0f) == 2.0f);
    CHECK(fm_gain(5.0f) == 2.0f);           /* no more than 2 */
    CHECK(fm_gain(-14.0f) == 0.0f);         /* and under 2^-14 nothing */
    CHECK(fm_gain(-100.0f) == 0.0f);
    CHECK(fm_gain(-13.9f) > 0.0f);
}

/* ----------------------------------------------------------- algorithms --- */

static int bits(unsigned m)
{
    int n = 0;

    for (; m; m >>= 1)
        n += m & 1;
    return n;
}

/* The table of algorithms against what is known of the DX7's 32 without
 * naming a connection: how many carriers each has and how many
 * connections, and what holds for all of them. */
static void algorithm_table(void)
{
    static const uint8_t carriers[32] = {
        2, 2, 2, 2, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 1,
        1, 1, 3, 3, 4, 4, 4, 5, 5, 3, 3, 3, 4, 4, 5, 6
    };
    static const uint8_t wires[32] = {
        4, 4, 4, 4, 3, 3, 4, 4, 4, 4, 4, 4, 4, 4, 4, 5,
        5, 5, 4, 4, 4, 4, 3, 3, 2, 3, 3, 3, 2, 2, 1, 0
    };
    static const uint8_t fb[32] = {
        6, 2, 6, 6, 6, 6, 6, 4, 2, 3, 6, 2, 6, 6, 2, 6,
        2, 3, 6, 3, 3, 6, 6, 6, 6, 6, 3, 5, 6, 5, 6, 6
    };
    /* and every connection, as it is drawn on the DX7's panel: "21" is
     * operator 2 modulating operator 1 */
    static const char *const drawn[32] = {
        "21 43 54 65",    "21 43 54 65",    "21 32 54 65",    "21 32 54 65",
        "21 43 65",       "21 43 65",       "21 43 53 65",    "21 43 53 65",
        "21 43 53 65",    "21 32 54 64",    "21 32 54 64",    "21 43 53 63",
        "21 43 53 63",    "21 43 54 64",    "21 43 54 64",    "21 31 51 43 65",
        "21 31 51 43 65", "21 31 41 54 65", "21 32 64 65",    "31 32 54 64",
        "31 32 64 65",    "21 63 64 65",    "32 64 65",       "63 64 65",
        "64 65",          "32 54 64",       "32 54 64",       "21 43 54",
        "43 65",          "43 54",          "65",             "",
    };

    for (int n = 0; n < FM_ALGORITHMS; n++) {
        const fm_algorithm_t *a = &fm_algorithms[n];
        unsigned used = 0;
        int w = 0;

        for (int k = 0; k < FM_OPS; k++) {
            /* a modulator has a higher number than what it modulates */
            CHECK_EQ(a->mods[k] & ((2u << k) - 1), 0);
            CHECK_EQ(a->mods[k] >> FM_OPS, 0);
            used |= a->mods[k];
            w += bits(a->mods[k]);
        }
        CHECK_EQ(bits(a->carriers), carriers[n]);
        CHECK_EQ(w, wires[n]);
        {
            uint8_t mods[FM_OPS] = {0};

            for (const char *c = drawn[n]; *c; c += c[2] ? 3 : 2)
                mods[c[1] - '1'] |= (uint8_t)(1u << (c[0] - '1'));
            CHECK(!memcmp(mods, a->mods, sizeof mods));
        }
        /* every operator is heard or modulates another, and none does both */
        CHECK_EQ(a->carriers | used, 0x3f);
        CHECK_EQ(a->carriers & used, 0);
        CHECK(a->carriers & 1);                 /* operator 1 is always heard */
        /* the feedback goes to an operator that nothing else modulates;
         * it comes from the same one, but in 4 (from 4) and 6 (from 5),
         * where it comes from further down that operator's own chain */
        CHECK_EQ(a->fb_to, fb[n]);
        CHECK_EQ(a->mods[a->fb_to - 1], 0);
        CHECK_EQ(a->fb_from, n == 3 ? 4 : n == 5 ? 5 : a->fb_to);
        for (int k = a->fb_from - 1; k < a->fb_to - 1; k++)
            CHECK_EQ(a->mods[k], 1u << (k + 1));
    }
}

/* What an operator comes to when its envelope is up, as a factor: what
 * fm.c makes of the output level, said again from the DX7's rule. */
static double factor(int out)
{
    static const int low[20] = {
        0, 5, 9, 13, 17, 20, 23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 42, 43, 45, 46
    };
    int steps = out >= 20 ? out + 28 : low[out];        /* of 0.75 dB; 127 is all of it */

    return pow(2.0, (steps - 127) / 8.0);
}

/* The same notes worked out the slow, plain way: every operator's sine by
 * sin(), sample by sample, from the table of algorithms alone. */
static void plainly(const fm_program_t *pr, const fm_voice_t *v, const double *gain,
                    double *out, int n)
{
    const fm_algorithm_t *a = &pr->alg;
    uint32_t phase[FM_OPS];
    double y[FM_OPS] = {0};
    double y1 = v->fb[0], y2 = v->fb[1];
    double fb = pr->patch.feedback ? pow(2.0, pr->patch.feedback - 7) : 0.0;    /* cycles */

    for (int k = 0; k < FM_OPS; k++)
        phase[k] = v->op[k].phase;
    for (int i = 0; i < n; i++) {
        double sum = 0.0;

        for (int k = FM_OPS - 1; k >= 0; k--) {
            double cycles = phase[k] / 4294967296.0;

            for (int j = k + 1; j < FM_OPS; j++)
                if (a->mods[k] >> j & 1)
                    cycles += 2.0 * y[j];
            if (k == a->fb_to - 1)
                cycles += fb * (y1 + y2) / 2.0;
            y[k] = gain[k] * sin(2.0 * PI * cycles);
            phase[k] += v->op[k].inc;
            if (a->carriers >> k & 1)
                sum += y[k];
        }
        y2 = y1;
        y1 = y[a->fb_from - 1];
        out[i] = sum * ONE / bits(a->carriers);
    }
}

/* Every algorithm against plainly(): all six operators sounding, each at
 * its own ratio, with feedback. This is what says the wiring in fm.c is
 * the table's: who modulates whom, who is heard, where the feedback goes. */
static void algorithms_sound_as_wired(void)
{
    enum { SETTLE = 40, BLOCKS = 12 };
    static const uint8_t ratio[FM_OPS] = {1, 2, 3, 1, 5, 4};
    static float got[BLOCKS * FM_BLOCK];
    static double want[BLOCKS * FM_BLOCK];

    for (int n = 1; n <= FM_ALGORITHMS; n++) {
        fm_patch_t p = blank(n);
        fm_program_t pr;
        fm_voice_t v, start;
        double gain[FM_OPS], worst = 0.0;
        float skip[FM_BLOCK];

        p.feedback = 4;
        for (int k = 0; k < FM_OPS; k++) {
            bool carrier = fm_algorithms[n - 1].carriers >> k & 1;

            p.op[k].out = carrier ? (uint8_t)(99 - 3 * k) : (uint8_t)(86 - 2 * k);
            p.op[k].coarse = ratio[k];
            p.op[k].detune = (int8_t)(k - 3);
            gain[k] = factor(p.op[k].out);
        }
        CHECK(fm_program(&pr, &p, RATE));
        memset(&v, 0, sizeof v);
        fm_voice_on(&v, &pr, 57.0f, 100.0f, NULL);
        for (int b = 0; b < SETTLE; b++) {
            memset(skip, 0, sizeof skip);
            fm_voice_render(&v, &pr, still(), skip, 1.0f, 1.0f);
        }
        start = v;
        memset(got, 0, sizeof got);
        for (int b = 0; b < BLOCKS; b++)
            fm_voice_render(&v, &pr, still(), got + b * FM_BLOCK, 1.0f, 1.0f);
        plainly(&pr, &start, gain, want, BLOCKS * FM_BLOCK);
        for (int i = 0; i < BLOCKS * FM_BLOCK; i++)
            if (fabs(got[i] - want[i]) > worst)
                worst = fabs(got[i] - want[i]);
        if (worst >= 2e-4)
            printf("    algorithm %d: off by %g\n", n, worst);
        CHECK(worst < 2e-4);
        CHECK(peak(got, BLOCKS * FM_BLOCK) > 0.02);
    }
}

/* Which operators are heard: one at a time, each alone. A carrier alone
 * is a sine of its share of the voice; a modulator alone is silence. */
static void carriers_are_heard(void)
{
    for (int n = 1; n <= FM_ALGORITHMS; n++) {
        const fm_algorithm_t *a = &fm_algorithms[n - 1];

        for (int k = 0; k < FM_OPS; k++) {
            fm_patch_t p = blank(n);

            p.op[k].out = 99;
            play(&p, RATE, 69.0f, 100.0f, 0.02, 4800);
            if (a->carriers >> k & 1)
                CHECK_NEAR((long long)(1e6 * tone(wave, 4800, 440.0, RATE, NULL)),
                           (long long)(1e6 * ONE / bits(a->carriers)), 200);
            else
                CHECK(all_zero(wave, 4800));
        }
    }
}

/* ---------------------------------------------------------------- pitch --- */

/* What `p` plays for `note`, in Hz, measured over two fifths of a second. */
static double pitch_of(const fm_patch_t *p, float rate, float note, double near)
{
    int n = (int)(rate * 0.4f);

    play(p, rate, note, 100.0f, 0.05, n);
    return pitch(wave, n, near, rate);
}

/* to a hundredth of a cent and better */
#define CHECK_HZ(got, want) \
    CHECK_NEAR((long long)llround((got) * 1e5), (long long)llround((want) * 1e5), (long long)((want) * 0.5) + 1)

static void pitches(void)
{
    fm_patch_t p = sine();
    double detune = 0.0209 * exp(-0.396 * log2(440.0)) / 7.0 * log2(440.0);    /* octaves a step */

    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 440.0), 440.0);
    CHECK_HZ(pitch_of(&p, RATE, 60.0f, 261.6), 440.0 * pow(2.0, -9.0 / 12.0));
    CHECK_HZ(pitch_of(&p, RATE, 33.0f, 55.0), 55.0);
    CHECK_HZ(pitch_of(&p, RATE, 108.0f, 4186.0), 440.0 * pow(2.0, 39.0 / 12.0));
    /* between a piano's keys: a quarter tone, a step of 31 to the octave,
     * a step of 53 */
    CHECK_HZ(pitch_of(&p, RATE, 69.5f, 452.9), 440.0 * pow(2.0, 0.5 / 12.0));
    CHECK_HZ(pitch_of(&p, RATE, 69.0f + 12.0f / 31.0f, 450.0), 440.0 * pow(2.0, 1.0 / 31.0));
    CHECK_HZ(pitch_of(&p, RATE, 69.0f - 12.0f / 53.0f, 434.3), 440.0 * pow(2.0, -1.0 / 53.0));
    /* whatever the sample rate */
    CHECK_HZ(pitch_of(&p, 44100.0f, 69.0f, 440.0), 440.0);
    CHECK_HZ(pitch_of(&p, 96000.0f, 69.0f, 440.0), 440.0);
    CHECK_HZ(pitch_of(&p, 8000.0f, 69.0f, 440.0), 440.0);

    /* an operator's ratio to the note */
    p.op[0].coarse = 3;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 1320.0), 1320.0);
    p.op[0].fine = 50;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 1980.0), 1980.0);
    p.op[0].coarse = 0;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 330.0), 330.0);
    p.op[0].fine = 0;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 220.0), 220.0);

    /* a frequency of its own, whatever the note */
    p.op[0].fixed = 1;
    p.op[0].coarse = 2;
    p.op[0].fine = 30;
    CHECK_HZ(pitch_of(&p, RATE, 40.0f, 199.5), pow(10.0, 2.3));
    CHECK_HZ(pitch_of(&p, RATE, 90.0f, 199.5), pow(10.0, 2.3));
    p.op[0].coarse = 3;
    p.op[0].fine = 0;
    CHECK_HZ(pitch_of(&p, RATE, 90.0f, 1000.0), 1000.0);

    /* detune: about a cent a step at this height */
    p = sine();
    p.op[0].detune = 7;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 441.8), 440.0 * pow(2.0, 7.0 * detune));
    p.op[0].detune = -3;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 439.2), 440.0 * pow(2.0, -3.0 * detune));
    CHECK(1200.0 * detune > 0.9 && 1200.0 * detune < 1.1);

    /* the patch's transposition, in semitones from 24 */
    p = sine();
    p.transpose = 36;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 880.0), 880.0);
    p.transpose = 17;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 293.7), 440.0 * pow(2.0, -7.0 / 12.0));
}

/* An operator that would be above what the sample rate can carry is left
 * out rather than heard as something else. */
static void too_high_is_silent(void)
{
    fm_patch_t p = sine();

    p.op[0].coarse = 31;
    play(&p, RATE, 69.0f, 100.0f, 0.02, 4800);          /* 13640 Hz */
    CHECK(tone(wave, 4800, 13640.0, RATE, NULL) > 0.02);
    play(&p, RATE, 81.0f, 100.0f, 0.02, 4800);          /* 27280 Hz: no */
    CHECK(all_zero(wave, 4800));
    play(&p, 96000.0f, 81.0f, 100.0f, 0.02, 4800);
    CHECK(tone(wave, 4800, 27280.0, 96000.0, NULL) > 0.02);
}

/* ------------------------------------------------------- pitch envelope --- */

/* A patch whose pitch envelope is at `level`, a number of the patch's,
 * from the first sample on. */
static fm_patch_t raised(int level)
{
    fm_patch_t p = sine();

    memset(p.pitch_level, level, sizeof p.pitch_level);
    return p;
}

/* A pitch envelope's level is so many 32nds of an octave from the note's
 * own pitch: one a step in the middle, more towards the ends. The numbers
 * are the DX7's table's, picked out by hand. */
static void pitch_envelope_levels(void)
{
    static const struct { int level, units; } t[] = {
        {50, 0}, {51, 1}, {49, -1}, {60, 10}, {82, 32}, {18, -32}, {85, 35}, {86, 38},
        {17, -33}, {90, 49}, {95, 82}, {99, 127},
    };
    static const struct { int level, units; } low[] = {{9, -52}, {3, -95}, {0, -128}};
    fm_patch_t p;

    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        double want = 440.0 * pow(2.0, t[i].units / 32.0);

        p = raised(t[i].level);
        CHECK_HZ(pitch_of(&p, RATE, 69.0f, want), want);
    }
    for (unsigned i = 0; i < sizeof low / sizeof low[0]; i++) {
        double want = 3520.0 * pow(2.0, low[i].units / 32.0);

        p = raised(low[i].level);
        CHECK_HZ(pitch_of(&p, RATE, 105.0f, want), want);
    }

    /* an operator's ratio is a ratio of that, and so is its detune */
    p = raised(82);
    p.op[0].coarse = 3;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 2640.0), 2640.0);
    /* the patch's transposition comes on top */
    p = raised(18);
    p.transpose = 36;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 440.0), 440.0);

    /* An operator at a frequency of its own does not move. */
    p = raised(82);
    p.op[1] = p.op[0];
    p.op[1].fixed = 1;
    p.op[1].coarse = 3;
    CHECK_HZ(pitch_of(&p, RATE, 69.0f, 880.0), 880.0);
    CHECK_HZ(pitch(wave, (int)(RATE * 0.4f), 1000.0, RATE), 1000.0);
    CHECK(tone(wave, 9600, 440.0, RATE, NULL) < 1e-4);
    CHECK(tone(wave, 9600, 2000.0, RATE, NULL) < 1e-4);
}

/* How far operator 1 is from the pitch its note began with, in octaves,
 * after one more block. */
static double bend_of(fm_voice_t *v, const fm_program_t *pr)
{
    float out[FM_BLOCK];

    memset(out, 0, sizeof out);
    fm_voice_render(v, pr, still(), out, 1.0f, 1.0f);
    return log2((double)v->op[0].inc / (double)v->op[0].inc0);
}

/* A pitch envelope's rate in octaves a block: the DX7 moves the pitch on
 * every second tick of its timer, 371 of them a second, by so many 4096ths
 * of an octave. */
static double pitch_speed(int units)
{
    return units * 371.0 / 8192.0 * FM_BLOCK / RATE;
}

#define CHECK_OCTAVES(got, want) \
    CHECK_NEAR((long long)llround((got) * 1e6), (long long)llround((want) * 1e6), 200)

/* Follow the envelope from `from` to `to` octaves at `speed` a block,
 * block by block, until the block that reaches `to`. */
static void follow(fm_voice_t *v, const fm_program_t *pr, double from, double to, double speed)
{
    int n = (int)ceil(fabs(to - from) / speed);

    for (int j = 1; j <= n; j++) {
        double want = j == n ? to : from + (to > from ? j : -j) * speed;

        CHECK_OCTAVES(bend_of(v, pr), want);
    }
}

/* The pitch goes in straight lines, in octaves, from the last level to the
 * first, the second and the third while the key is down; it waits there;
 * and it goes to the last level when the key is up. The table's numbers
 * for the rates used here, by hand: 30 is 18, 40 is 27, 50 is 41, 75 is
 * 94, 99 is 255. */
static void pitch_envelope_moves(void)
{
    fm_patch_t p = sine();
    fm_program_t pr;
    fm_voice_t v;

    p.pitch_level[0] = 82;      /* an octave up */
    p.pitch_level[1] = 18;      /* an octave down */
    p.pitch_level[2] = 60;      /* 10/32 up */
    p.pitch_level[3] = 40;      /* 10/32 down */
    p.pitch_rate[0] = 99;
    p.pitch_rate[1] = 75;
    p.pitch_rate[2] = 50;
    p.pitch_rate[3] = 40;
    CHECK(fm_program(&pr, &p, RATE));
    memset(&v, 0, sizeof v);
    fm_voice_on(&v, &pr, 69.0f, 100.0f, NULL);
    follow(&v, &pr, -0.3125, 1.0, pitch_speed(255));
    follow(&v, &pr, 1.0, -1.0, pitch_speed(94));
    follow(&v, &pr, -1.0, 0.3125, pitch_speed(41));
    for (int j = 0; j < 400; j++)
        CHECK_OCTAVES(bend_of(&v, &pr), 0.3125);
    fm_voice_off(&v, &pr);
    follow(&v, &pr, 0.3125, -0.3125, pitch_speed(27));
    for (int j = 0; j < 400; j++)
        CHECK_OCTAVES(bend_of(&v, &pr), -0.3125);

    /* the next note begins at the last level again */
    fm_voice_on(&v, &pr, 60.0f, 100.0f, NULL);
    follow(&v, &pr, -0.3125, 1.0, pitch_speed(255));

    /* a key that goes up on the way: from where the pitch is */
    for (int j = 1; j <= 300; j++)
        CHECK_OCTAVES(bend_of(&v, &pr), 1.0 - j * pitch_speed(94));
    fm_voice_off(&v, &pr);
    follow(&v, &pr, 1.0 - 300 * pitch_speed(94), -0.3125, pitch_speed(27));

    /* the slowest rate: an octave in 22 seconds */
    p = sine();
    p.pitch_level[0] = 51;
    p.pitch_rate[0] = 0;
    CHECK(fm_program(&pr, &p, RATE));
    fm_voice_on(&v, &pr, 69.0f, 100.0f, NULL);
    follow(&v, &pr, 0.0, 1.0 / 32.0, pitch_speed(1));
    CHECK_NEAR((long long)ceil(1.0 / 32.0 / pitch_speed(1)), 1035, 1);     /* 0.69 s */

    /* none: the pitch is the note's, to the last bit */
    p = sine();
    CHECK(fm_program(&pr, &p, RATE));
    fm_voice_on(&v, &pr, 69.0f, 100.0f, NULL);
    for (int j = 0; j < 50; j++) {
        CHECK(bend_of(&v, &pr) == 0.0);
        CHECK_EQ(v.op[0].inc, (uint32_t)v.op[0].inc0);
    }
}

/* How many cycles are in x[]: the times it goes up through zero, and the
 * parts of a cycle before the first of them and after the last. */
static double cycles(const float *x, int n)
{
    double first = 0.0, second = 0.0, last = 0.0, before = 0.0;
    int count = 0;

    for (int i = 1; i < n; i++) {
        if (!(x[i - 1] < 0.0f && x[i] >= 0.0f))
            continue;
        before = last;
        last = i - 1 + (double)x[i - 1] / ((double)x[i - 1] - (double)x[i]);
        if (count == 0)
            first = last;
        if (count == 1)
            second = last;
        count++;
    }
    if (count < 3)
        return 0.0;
    return count - 1 + first / (second - first) + (n - last) / (last - before);
}

/* How many cycles a note of `f` Hz has in its first `n` samples if it
 * glides up an octave by `units` 4096ths every second tick and stays. */
static double glide(double f, int units, double rate, int n)
{
    double sum = 0.0;

    for (int j = 1; j <= n / FM_BLOCK; j++) {
        double up = j * units * 371.0 / 8192.0 * FM_BLOCK / rate;

        sum += f * pow(2.0, up < 1.0 ? up : 1.0) * FM_BLOCK / rate;
    }
    return sum;
}

#define CHECK_CYCLES(got, want) \
    CHECK_NEAR((long long)llround((got) * 100.0), (long long)llround((want) * 100.0), 50)

/* The same in what is heard: a note that glides up an octave has as many
 * cycles as its pitch, block after block, comes to. */
static void pitch_envelope_is_heard(void)
{
    fm_patch_t p = sine();
    double want = glide(3520.0, 41, RATE, 48000);
    int k = 16;

    p.pitch_level[0] = p.pitch_level[1] = p.pitch_level[2] = 82;
    p.pitch_rate[0] = 50;
    /* and the glide takes as long whatever the sample rate */
    play(&p, 44100.0f, 105.0f, 100.0f, 0.0, 44096);
    CHECK_CYCLES(cycles(wave, 44096), glide(3520.0, 41, 44100.0, 44096));
    play(&p, 96000.0f, 105.0f, 100.0f, 0.0, 96000);
    CHECK_CYCLES(cycles(wave, 96000), glide(3520.0, 41, 96000.0, 96000));
    CHECK(fabs(glide(3520.0, 41, 96000.0, 96000) - want) < 2.0);
    play(&p, RATE, 105.0f, 100.0f, 0.0, 48000);
    CHECK(want > 5900.0 && want < 6100.0);
    CHECK_CYCLES(cycles(wave, 48000), want);

    /* and it is one line, not steps that could be heard: from one cycle
     * to the next the pitch never moves by more than a cent */
    for (int i = 17; i < 24000; i++) {
        if (!(wave[i - 1] < 0.0f && wave[i] >= 0.0f))
            continue;
        if (i - k > 40)
            CHECK(false);
        k = i;
    }
    CHECK(k > 23900);

    /* each note has its own: a second key, a second later, is where the
     * first one was a second before */
    p.pitch_rate[0] = 30;                           /* an octave in 1.23 s */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 57.0f, 100.0f);
    synth_render(&synth, wave, NULL, 48000);
    synth_note_on(&synth, 2, 64.0f, 100.0f);
    synth_render(&synth, wave, NULL, 24000);
    synth_render(&synth, wave, NULL, 9600);         /* 1.5 s and 0.5 s after their keys */
    CHECK(tone(wave, 9600, 440.0, RATE, NULL) > 0.02);
    CHECK(tone(wave, 9600, 2.0 * 329.6276, RATE, NULL) < 1e-3);
    synth_render(&synth, wave, NULL, 48000);
    synth_render(&synth, wave, NULL, 9600);
    CHECK(tone(wave, 9600, 440.0, RATE, NULL) > 0.02);
    CHECK(tone(wave, 9600, 2.0 * 329.6276, RATE, NULL) > 0.02);
}

/* An envelope that takes an operator above what the sample rate carries:
 * it is left out for as long as it is up there, and comes back. */
static void pitch_envelope_too_high(void)
{
    fm_patch_t p = raised(99);

    play(&p, RATE, 93.0f, 100.0f, 0.02, 4800);          /* 1760 Hz, nearly four octaves up */
    CHECK(all_zero(wave, 4800));
    play(&p, 96000.0f, 93.0f, 100.0f, 0.02, 9600);
    CHECK(tone(wave, 9600, 1760.0 * pow(2.0, 127.0 / 32.0), 96000.0, NULL) > 0.02);

    /* up at 11.5 octaves a second, past 21600 Hz after 0.313 s, at the top
     * after 0.344 s, and down again, under it from 0.374 s on */
    p = sine();
    p.pitch_level[0] = 99;
    memset(p.pitch_rate, 99, sizeof p.pitch_rate);
    play(&p, RATE, 93.0f, 100.0f, 0.0, 48000);
    CHECK(peak(wave, 48000) < ONE / 6.0 * 1.001);
    CHECK(peak(wave + 12000, 2400) > 0.02);             /* 0.25 s: on the way up */
    CHECK(all_zero(wave + 15400, 2400));                /* 0.32 to 0.37 s */
    CHECK(peak(wave + 18400, 800) > 0.02);              /* 0.383 s: there again */
    CHECK_HZ(pitch(wave + 38400, 9600, 1760.0, RATE), 1760.0);
}

/* --------------------------------------------------------------- levels --- */

/* How loud `p` plays, in dB under one sine at its loudest. */
static double level_of(const fm_patch_t *p, float velocity)
{
    play(p, RATE, 69.0f, velocity, 0.05, 9600);
    return db(tone(wave, 9600, 440.0, RATE, NULL) / (ONE / 6.0));
}

#define CHECK_DB(got, want, tol) \
    CHECK_NEAR((long long)llround((got) * 1000.0), (long long)llround((want) * 1000.0), (long long)((tol) * 1000.0))

#define DB_STEP (20.0 * 0.30102999566 / 8.0)    /* an eighth of a doubling: the "0.75 dB" */

static void levels(void)
{
    fm_patch_t p = sine();

    CHECK_DB(level_of(&p, 100.0f), 0.0, 0.02);
    /* the output level: a step is DB_STEP from 20 up, more below */
    p.op[0].out = 91;
    CHECK_DB(level_of(&p, 100.0f), -8 * DB_STEP, 0.02);
    p.op[0].out = 60;
    CHECK_DB(level_of(&p, 100.0f), -39 * DB_STEP, 0.02);
    p.op[0].out = 20;
    CHECK_DB(level_of(&p, 100.0f), -79 * DB_STEP, 0.02);
    p.op[0].out = 19;
    CHECK_DB(level_of(&p, 100.0f), -81 * DB_STEP, 0.02);
    p.op[0].out = 10;
    CHECK_DB(level_of(&p, 100.0f), -96 * DB_STEP, 0.02);
    p.op[0].out = 5;
    CHECK_DB(level_of(&p, 100.0f), -107 * DB_STEP, 0.05);
    p.op[0].out = 1;                                    /* 92 dB down: left out */
    play(&p, RATE, 69.0f, 100.0f, 0.05, 4800);
    CHECK(all_zero(wave, 4800));

    /* the envelope's levels: a step is twice as much */
    p = sine();
    p.op[0].level[0] = p.op[0].level[1] = p.op[0].level[2] = 80;
    CHECK_DB(level_of(&p, 100.0f), -9 * 2 * DB_STEP, 0.02);
    p.op[0].level[0] = p.op[0].level[1] = p.op[0].level[2] = 50;
    CHECK_DB(level_of(&p, 100.0f), -24 * 2 * DB_STEP, 0.02);
    p.op[0].out = 80;                                   /* and the two add up */
    CHECK_DB(level_of(&p, 100.0f), -(24 * 2 + 19) * DB_STEP, 0.02);
}

static void velocity(void)
{
    fm_patch_t p = sine();
    double last = -200.0;

    /* a patch that does not listen to it */
    CHECK_DB(level_of(&p, 1.0f), 0.0, 0.02);
    CHECK_DB(level_of(&p, 127.0f), 0.0, 0.02);

    /* the DX7's curve: 100 is about where the patch's own level is */
    p.op[0].vel = 7;
    CHECK_DB(level_of(&p, 100.0f), 7 * 1 / 16.0 * DB_STEP, 0.02);
    CHECK_DB(level_of(&p, 127.0f), 7 * 15 / 16.0 * DB_STEP, 0.02);
    CHECK_DB(level_of(&p, 64.0f), 7 * -33 / 16.0 * DB_STEP, 0.02);
    CHECK_DB(level_of(&p, 63.0f), 7 * -33.5 / 16.0 * DB_STEP, 0.02);    /* between two of the table */
    CHECK_DB(level_of(&p, 200.0f), 7 * 15 / 16.0 * DB_STEP, 0.02);      /* no more than 127 */
    p.op[0].vel = 2;
    CHECK_DB(level_of(&p, 64.0f), 2 * -33 / 16.0 * DB_STEP, 0.02);

    /* harder is louder, all the way */
    p.op[0].vel = 5;
    for (int v = 1; v <= 127; v += 3) {
        double l = level_of(&p, (float)v);

        CHECK(l > last);
        last = l;
    }
}

/* How loud `p` plays `note`, in steps of the output level under one sine
 * at its loudest. Its first operator is to be at 1000 Hz whatever the
 * note, so that the note changes nothing but the scaling. */
static double steps_at(const fm_patch_t *p, float note)
{
    play(p, RATE, note, 100.0f, 0.05, 9600);
    return db(tone(wave, 9600, 1000.0, RATE, NULL) / (ONE / 6.0)) / DB_STEP;
}

#define CHECK_STEPS(got, want) \
    CHECK_NEAR((long long)llround((got) * 1000.0), (long long)(want) * 1000, 30)

/* Keyboard level scaling, against the DX7's arithmetic done by hand: the
 * keys count in threes, a depth of 99 is 255/256 of the curve and 50 half
 * of it, the straight curve is 8 a three and the steepening one 1 a three
 * at first, 11 at ten threes, 19 at thirteen, 39 at seventeen, 224 at 27. */
static void level_scaling(void)
{
    fm_patch_t p = sine(), q;

    p.op[0].fixed = 1;
    p.op[0].coarse = 3;
    p.op[0].out = 50;                                   /* 49 steps under the top */
    p.op[0].brk = 39;
    q = p;
    for (int c = 0; c < 4; c++) {                       /* no depth: no scaling */
        p.op[0].curve[0] = p.op[0].curve[1] = (uint8_t)c;
        CHECK_STEPS(steps_at(&p, 21.0f), -49);
        CHECK_STEPS(steps_at(&p, 60.0f), -49);
        CHECK_STEPS(steps_at(&p, 108.0f), -49);
    }

    /* above the break point, up in a straight line */
    p = q;
    p.op[0].curve[1] = 3;
    p.op[0].depth[1] = 99;
    CHECK_STEPS(steps_at(&p, 55.0f), -49);              /* the three keys where nothing changes */
    CHECK_STEPS(steps_at(&p, 56.0f), -49);
    CHECK_STEPS(steps_at(&p, 57.0f), -49);
    CHECK_STEPS(steps_at(&p, 58.0f), -42);              /* the next three: 8 * 255 / 256 */
    CHECK_STEPS(steps_at(&p, 59.0f), -42);
    CHECK_STEPS(steps_at(&p, 60.0f), -42);
    CHECK_STEPS(steps_at(&p, 61.0f), -34);
    CHECK_STEPS(steps_at(&p, 72.0f), -10);              /* five threes: 39 */
    CHECK_STEPS(steps_at(&p, 81.0f), 0);                /* eight: 63, and the top is the top */
    CHECK_STEPS(steps_at(&p, 127.0f), 0);
    CHECK_STEPS(steps_at(&p, 54.0f), -49);              /* the other side has no depth */
    CHECK_STEPS(steps_at(&p, 21.0f), -49);
    /* a key between two keys counts as the nearer */
    CHECK_STEPS(steps_at(&p, 57.4f), -49);
    CHECK_STEPS(steps_at(&p, 57.6f), -42);
    /* break points go in threes too: 38, 39 and 40 are one, 41 is the next */
    p.op[0].brk = 38;
    CHECK_STEPS(steps_at(&p, 57.0f), -49);
    CHECK_STEPS(steps_at(&p, 58.0f), -42);
    p.op[0].brk = 40;
    CHECK_STEPS(steps_at(&p, 57.0f), -49);
    CHECK_STEPS(steps_at(&p, 58.0f), -42);
    p.op[0].brk = 41;
    CHECK_STEPS(steps_at(&p, 60.0f), -49);
    CHECK_STEPS(steps_at(&p, 61.0f), -42);
    p.op[0].brk = 37;
    CHECK_STEPS(steps_at(&p, 54.0f), -49);
    CHECK_STEPS(steps_at(&p, 55.0f), -42);
    p.op[0].brk = 39;
    /* and it is the key after the patch's transposition */
    p.transpose = 36;
    CHECK_STEPS(steps_at(&p, 45.0f), -49);
    CHECK_STEPS(steps_at(&p, 46.0f), -42);

    /* down in a straight line, at half the depth: 4 a three */
    p = q;
    p.op[0].curve[1] = 0;
    p.op[0].depth[1] = 50;
    CHECK_STEPS(steps_at(&p, 57.0f), -49);
    CHECK_STEPS(steps_at(&p, 60.0f), -53);
    CHECK_STEPS(steps_at(&p, 72.0f), -69);
    CHECK_STEPS(steps_at(&p, 96.0f), -101);
    play(&p, RATE, 120.0f, 100.0f, 0.05, 4800);         /* 21 threes: under nothing */
    CHECK(all_zero(wave, 4800));

    /* below the break point */
    p = q;
    p.op[0].curve[0] = 3;
    p.op[0].depth[0] = 99;
    CHECK_STEPS(steps_at(&p, 55.0f), -49);
    CHECK_STEPS(steps_at(&p, 54.0f), -42);
    CHECK_STEPS(steps_at(&p, 52.0f), -42);
    CHECK_STEPS(steps_at(&p, 51.0f), -34);
    CHECK_STEPS(steps_at(&p, 21.0f), 0);
    CHECK_STEPS(steps_at(&p, 0.0f), 0);
    CHECK_STEPS(steps_at(&p, 58.0f), -49);
    p.op[0].curve[0] = 0;
    p.op[0].depth[0] = 50;
    CHECK_STEPS(steps_at(&p, 36.0f), -77);              /* seven threes */

    /* down, and steeper the further away */
    p = q;
    p.op[0].curve[1] = 1;
    p.op[0].depth[1] = 99;
    CHECK_STEPS(steps_at(&p, 60.0f), -49);              /* 1 * 255 / 256 is nothing yet */
    CHECK_STEPS(steps_at(&p, 63.0f), -50);
    CHECK_STEPS(steps_at(&p, 87.0f), -59);              /* ten threes */
    CHECK_STEPS(steps_at(&p, 96.0f), -67);              /* thirteen */
    CHECK_STEPS(steps_at(&p, 108.0f), -87);             /* seventeen */

    /* up, and steeper: from a break point at the bottom */
    p = q;
    p.op[0].out = 20;                                   /* 79 steps under the top */
    p.op[0].brk = 0;
    p.op[0].curve[1] = 2;
    p.op[0].depth[1] = 20;                              /* 51/256 of the curve */
    CHECK_STEPS(steps_at(&p, 18.0f), -79);
    CHECK_STEPS(steps_at(&p, 21.0f), -79);              /* one three: 1 * 51 / 256 */
    CHECK_STEPS(steps_at(&p, 99.0f), -35);              /* 27 threes: 224 * 51 / 256 */
    CHECK_STEPS(steps_at(&p, 102.0f), -29);             /* and from 28 on it is 255 */
    CHECK_STEPS(steps_at(&p, 127.0f), -29);

    /* each side has its own curve */
    p = q;
    p.op[0].curve[0] = 0;
    p.op[0].depth[0] = 50;
    p.op[0].curve[1] = 3;
    p.op[0].depth[1] = 99;
    CHECK_STEPS(steps_at(&p, 36.0f), -77);
    CHECK_STEPS(steps_at(&p, 72.0f), -10);
}

/* ------------------------------------------------------------- envelope --- */

/* How fast a rate is, in doublings a second: the DX7's rule, as measured
 * by others, said again. `add` is what rate scaling adds for the note. */
static double eg_speed(int rate, int add)
{
    int q = (rate * 41 >> 6) + add;

    if (q > 63)
        q = 63;
    return (double)((4 + (q & 3)) << (2 + (q >> 2))) * 44100.0 / 16777216.0;
}

/* Operator 1's level after `blocks` more, in doublings under its loudest. */
static double level_after(fm_voice_t *v, const fm_program_t *pr, int blocks)
{
    float out[FM_BLOCK];

    for (int b = 0; b < blocks; b++) {
        memset(out, 0, sizeof out);
        fm_voice_render(v, pr, still(), out, 1.0f, 1.0f);
    }
    return log2(v->op[0].gain > 0.0f ? v->op[0].gain : 1e-9);
}

/* How fast operator 1 falls after its first level, in doublings a second. */
static double fall_of(const fm_patch_t *p, float rate, float note, double expect)
{
    fm_program_t pr;
    fm_voice_t v;
    double a, b;
    int blocks = (int)(3.0 / expect * rate / FM_BLOCK);    /* long enough to fall 3 doublings */

    CHECK(fm_program(&pr, p, rate));
    memset(&v, 0, sizeof v);
    fm_voice_on(&v, &pr, note, 100.0f, NULL);
    a = level_after(&v, &pr, 3);
    b = level_after(&v, &pr, blocks);
    return (a - b) * rate / (blocks * (double)FM_BLOCK);
}

#define CHECK_SPEED(got, want) \
    CHECK_NEAR((long long)llround((got) * 1e4), (long long)llround((want) * 1e4), (long long)((want) * 200.0) + 20)

static void envelope_speeds(void)
{
    fm_patch_t p = sine();

    p.op[0].level[1] = p.op[0].level[2] = 0;
    for (int r = 15; r <= 75; r += 5) {
        p.op[0].rate[1] = (uint8_t)r;
        CHECK_SPEED(fall_of(&p, RATE, 69.0f, eg_speed(r, 0)), eg_speed(r, 0));
    }
    /* whatever the sample rate */
    p.op[0].rate[1] = 40;
    CHECK_SPEED(fall_of(&p, 44100.0f, 69.0f, eg_speed(40, 0)), eg_speed(40, 0));
    CHECK_SPEED(fall_of(&p, 96000.0f, 69.0f, eg_speed(40, 0)), eg_speed(40, 0));
    CHECK(eg_speed(40, 0) > 3.3 && eg_speed(40, 0) < 3.4);      /* 20 dB a second */

    /* rate scaling: faster up the keyboard */
    p.op[0].rate_scale = 7;
    CHECK_SPEED(fall_of(&p, RATE, 36.0f, eg_speed(40, 4)), eg_speed(40, 4));
    CHECK_SPEED(fall_of(&p, RATE, 96.0f, eg_speed(40, 21)), eg_speed(40, 21));
    p.op[0].rate_scale = 3;
    CHECK_SPEED(fall_of(&p, RATE, 96.0f, eg_speed(40, 9)), eg_speed(40, 9));
}

/* A level that rises: at once from nothing to a little, then fast, then
 * slower as it nears the top. */
static void envelope_rises(void)
{
    fm_patch_t p = sine();
    fm_program_t pr;
    fm_voice_t v;
    float out[FM_BLOCK], last = 0.0f;
    int reached = -1;

    p.op[0].rate[0] = 50;
    CHECK(fm_program(&pr, &p, RATE));
    memset(&v, 0, sizeof v);
    fm_voice_on(&v, &pr, 69.0f, 100.0f, NULL);
    for (int b = 0; b < 600; b++) {
        memset(out, 0, sizeof out);
        fm_voice_render(&v, &pr, still(), out, 1.0f, 1.0f);
        CHECK(v.op[0].gain >= last);
        last = v.op[0].gain;
        if (reached < 0 && last >= 0.99f)
            reached = b;
    }
    CHECK(last == 1.0f);
    /* about 0.15 s by the rule */
    CHECK(reached * FM_BLOCK / RATE > 0.10f && reached * FM_BLOCK / RATE < 0.22f);

    /* and at 99 it is there before a millisecond is over */
    p.op[0].rate[0] = 99;
    CHECK(fm_program(&pr, &p, RATE));
    memset(&v, 0, sizeof v);
    fm_voice_on(&v, &pr, 69.0f, 100.0f, NULL);
    memset(out, 0, sizeof out);
    fm_voice_render(&v, &pr, still(), out, 1.0f, 1.0f);
    CHECK(v.op[0].gain == 1.0f);
}

static float seam;      /* the last sample before those now in wave[] */

static void render_n(int n)
{
    static float last;

    seam = last;
    synth_render(&synth, wave, NULL, n);
    last = wave[n - 1];
}

static void render(double seconds)
{
    render_n((int)(seconds * RATE));
}

/* The largest step in the first n samples of wave[], and into the first
 * of them: what was changed before they were made is heard from there. */
static double click(int n)
{
    double m = step(wave, n), into = fabs(wave[0] - seam);

    return into > m ? into : m;
}

/* A key held and let go: the level stays where the patch has it for as
 * long as the key is down, falls when it goes up, and when nothing can be
 * heard the voice is free and the output is nothing at all. */
static void envelope_holds_and_lets_go(void)
{
    fm_patch_t p = sine();

    p.op[0].rate[1] = 60;
    p.op[0].rate[3] = 60;
    p.op[0].level[1] = p.op[0].level[2] = 80;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    render(1.0);
    CHECK_DB(db(tone(wave + 38400, 9600, 440.0, RATE, NULL) / (ONE / 6.0)), -18 * DB_STEP, 0.02);
    render(3.0);
    CHECK_DB(db(tone(wave + 134400, 9600, 440.0, RATE, NULL) / (ONE / 6.0)), -18 * DB_STEP, 0.02);
    CHECK_EQ(synth_active(&synth), 1);
    CHECK_EQ(synth_held(&synth), 1);

    /* from 2.25 doublings under the top to 14 under, at the speed of rate 60 */
    synth_note_off(&synth, 1);
    CHECK_EQ(synth_held(&synth), 0);
    render(11.75 / eg_speed(60, 0) - 0.02);
    CHECK_EQ(synth_active(&synth), 1);
    CHECK(step(wave, (int)((11.75 / eg_speed(60, 0) - 0.02) * RATE)) < 0.002);
    render(0.04);
    CHECK_EQ(synth_active(&synth), 0);
    CHECK(step(wave, 1920) < 1e-5);
    render(0.5);
    CHECK(all_zero(wave, 24000));
}

/* ------------------------------------------------------------------- FM --- */

/* One sine modulating another ten times as high. The partials are the
 * carrier and what lies a multiple of the modulator's frequency either
 * side of it, and how loud each is, is a Bessel function of how far the
 * phase is moved: at output level 99 two cycles (4 pi), half for every 8
 * less. Moved that far, some of what lies below the carrier lies below
 * nothing at all, and comes back up turned over: partial 10 + n has
 * company from what would be partial -(10 + n). */
static void modulation(void)
{
    static const struct { int out; double index; } at[] = {
        {75, PI / 2.0}, {83, PI}, {91, 2.0 * PI}, {99, 4.0 * PI}, {67, PI / 4.0},
    };

    for (unsigned k = 0; k < sizeof at / sizeof at[0]; k++) {
        fm_patch_t p = blank(1);

        p.op[0].out = 99;
        p.op[0].coarse = 10;
        p.op[1].out = (uint8_t)at[k].out;
        play(&p, RATE, 45.0f, 100.0f, 0.05, 48000);
        for (int n = -6; n <= 6; n++)
            CHECK_NEAR((long long)llround(1e6 * tone(wave, 48000, 110.0 * (10 + n), RATE, NULL)),
                       (long long)llround(1e6 * ONE / 2.0 * fabs(bessel(n, at[k].index) -
                                                                  bessel(-20 - n, at[k].index))), 100);
    }
}

/* An operator that modulates itself: a sine leaning over towards a
 * sawtooth. While it leans only a little the partials are known:
 * 2 / (n b) J_n(n b), where b is how far the phase is moved, a cycle at
 * feedback 7 and half for every one less. */
static void feedback(void)
{
    for (int fb = 2; fb <= 4; fb++) {
        fm_patch_t p = blank(32);
        double b = 2.0 * PI * pow(2.0, fb - 7);

        p.op[5].out = 99;
        p.feedback = (uint8_t)fb;
        play(&p, RATE, 45.0f, 100.0f, 0.05, 48000);
        for (int n = 1; n <= 3; n++) {
            double want = ONE / 6.0 * 2.0 / (n * b) * bessel(n, n * b);

            CHECK_NEAR((long long)llround(1e6 * tone(wave, 48000, 110.0 * n, RATE, NULL)),
                       (long long)llround(1e6 * want), (long long)(1e6 * want * 0.02) + 20);
        }
    }

    /* none: a sine and no more */
    {
        fm_patch_t p = blank(32);

        p.op[5].out = 99;
        play(&p, RATE, 45.0f, 100.0f, 0.05, 48000);
        CHECK(tone(wave, 48000, 220.0, RATE, NULL) < 1e-6);
    }
    /* all of it, on every algorithm: wild, but no louder than the operator is */
    for (int n = 1; n <= FM_ALGORITHMS; n++) {
        fm_patch_t p = blank(n);

        for (int k = 0; k < FM_OPS; k++)
            p.op[k].out = 99;
        p.feedback = 7;
        play(&p, RATE, 45.0f, 127.0f, 0.0, 24000);
        CHECK(peak(wave, 24000) > 0.01);
        CHECK(peak(wave, 24000) <= ONE * 1.0001);
        for (int i = 0; i < 24000; i++)
            CHECK(wave[i] == wave[i]);
    }
}

/* --------------------------------------------------------------- voices --- */

static double hz(double note)
{
    return 440.0 * pow(2.0, (note - 69.0) / 12.0);
}

static void nothing_is_silence(void)
{
    CHECK(!synth_init(&synth, 100.0f));
    CHECK(synth_init(&synth, RATE));
    synth_note_off(&synth, 5);
    synth_pressure(&synth, 5, 1.0f);
    synth_all_off(&synth);
    render(0.1);
    CHECK(all_zero(wave, 4800));
    CHECK_EQ(synth_active(&synth), 0);
    CHECK_EQ(synth_held(&synth), 0);
}

/* More keys than voices: the oldest note makes way, and is turned down
 * rather than cut off, which would be heard as a click. */
static void voices_run_out(void)
{
    fm_patch_t p = sine();

    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 36.0f, 100.0f);
    for (uint32_t k = 2; k <= SYNTH_VOICES; k++)
        synth_note_on(&synth, k, 12.0f, 100.0f);
    /* 143 blocks: key 1's sine is at the top of its wave, where cutting it
     * off would be a step of 0.03 */
    render_n(143 * FM_BLOCK);
    CHECK(tone(wave, 143 * FM_BLOCK, hz(36), RATE, NULL) > 0.029);
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);

    synth_note_on(&synth, 100, 12.0f, 100.0f);
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);
    render(0.02);
    CHECK(click(960) < 0.005);
    render(0.4);
    CHECK(tone(wave, 19200, hz(36), RATE, NULL) < 1e-4);    /* key 1's note is gone */
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES);
    synth_note_off(&synth, 1);                              /* and its key means nothing now */
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);
    for (uint32_t k = 2; k <= SYNTH_VOICES; k++)
        synth_note_off(&synth, k);
    CHECK_EQ(synth_held(&synth), 1);
    synth_note_off(&synth, 100);
    CHECK_EQ(synth_held(&synth), 0);
    render(0.1);
    CHECK_EQ(synth_active(&synth), 0);
}

/* How it is turned down: evenly, over 4 ms. Twice the same, but that the
 * second time a seventeenth key goes down, with a note too high to be
 * made; the two differ by what was taken from key 1's note. */
static void taken(bool steal, float *out)
{
    fm_patch_t p = sine();

    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 36.0f, 100.0f);
    for (uint32_t k = 2; k <= SYNTH_VOICES; k++)
        synth_note_on(&synth, k, 12.0f, 100.0f);
    synth_render(&synth, wave, NULL, 143 * FM_BLOCK);
    if (steal)
        synth_note_on(&synth, 100, 140.0f, 100.0f);
    synth_render(&synth, out, NULL, 960);
}

static void taken_away_evenly(void)
{
    static float with[960], without[960];
    const double w = 2.0 * PI * hz(36) / RATE;

    taken(false, without);
    taken(true, with);
    for (int i = 0; i < 960; i++) {
        double gone = i < 192 ? i / 192.0 : 1.0;
        double was = ONE / 6.0 * sin(w * (143 * FM_BLOCK + i));

        CHECK(fabs((without[i] - with[i]) - gone * was) < 5e-4);
    }
}

/* A note whose key is up goes before any whose key is down, and of those
 * the one that has died away furthest. */
static void released_go_first(void)
{
    fm_patch_t p = sine();

    p.op[0].rate[3] = 35;                   /* 12 dB a second */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    for (uint32_t k = 1; k <= SYNTH_VOICES; k++)
        synth_note_on(&synth, k, 60.0f + 2.0f * (float)k, 100.0f);
    render(0.1);
    synth_note_off(&synth, 5);
    render(0.5);
    synth_note_off(&synth, 9);
    render(0.1);
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES - 2);

    synth_note_on(&synth, 100, 100.0f, 100.0f);
    render(0.1);
    render(0.2);
    CHECK(tone(wave, 9600, hz(70), RATE, NULL) < 1e-4);     /* key 5's: gone */
    CHECK(tone(wave, 9600, hz(78), RATE, NULL) > 0.005);    /* key 9's: still dying away */
    CHECK(tone(wave, 9600, hz(100), RATE, NULL) > 0.029);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES - 1);

    synth_note_on(&synth, 101, 103.0f, 100.0f);
    render(0.1);
    render(0.2);
    CHECK(tone(wave, 9600, hz(78), RATE, NULL) < 1e-4);
    CHECK(tone(wave, 9600, hz(103), RATE, NULL) > 0.029);
    /* every key that is still down still has its note */
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);
    for (uint32_t k = 1; k <= SYNTH_VOICES; k++) {
        int before = synth_held(&synth);

        synth_note_off(&synth, k);
        CHECK_EQ(synth_held(&synth), before - (k != 5 && k != 9));
    }
}

/* With every key down, a note that has died away under its key goes
 * before the oldest that still sounds. */
static void silent_go_before_sounding(void)
{
    fm_patch_t p = sine();

    p.op[0].rate[1] = 80;
    p.op[0].level[1] = p.op[0].level[2] = 0;
    p.op[0].press = 99;                     /* a key pressed further is still heard */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    for (uint32_t k = 1; k <= SYNTH_VOICES; k++) {
        synth_note_on(&synth, k, 60.0f + 2.0f * (float)k, 100.0f);
        if (k != 7)
            synth_pressure(&synth, k, 1.0f);
    }
    render(0.5);
    CHECK(fm_voice_level(&synth.voice[6].of.fm, &synth.program.of.fm) == 0.0f);
    CHECK(fm_voice_level(&synth.voice[0].of.fm, &synth.program.of.fm) > 0.1f);
    CHECK(tone(wave + 14400, 9600, hz(74), RATE, NULL) < 1e-4);
    CHECK(tone(wave + 14400, 9600, hz(62), RATE, NULL) > 0.003);

    synth_note_on(&synth, 100, 100.0f, 100.0f);
    render(0.1);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);
    synth_note_off(&synth, 7);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);
    for (uint32_t k = 1; k <= SYNTH_VOICES; k++) {
        int before = synth_held(&synth);

        synth_note_off(&synth, k);
        CHECK_EQ(synth_held(&synth), before - (k != 7));
    }
    CHECK_EQ(synth_held(&synth), 1);
}

/* A key that is up again before anything of its note was made: the note
 * begins all the same. */
static void short_notes_are_heard(void)
{
    for (int n = 0; n < synth_patch_count; n++) {
        CHECK(synth_init(&synth, RATE));
        CHECK(synth_patch(&synth, &synth_patches[n]));
        synth_note_on(&synth, 1, 60.0f, 100.0f);
        synth_note_off(&synth, 1);
        CHECK_EQ(synth_held(&synth), 0);
        CHECK_EQ(synth_active(&synth), 1);
        render(0.1);
        CHECK(peak(wave, 4800) > 1e-4);
        if (synth_patches[n].op[0].rate[0] > 80)
            CHECK(peak(wave, 4800) > 0.004);
        render(3.9);
        render(4.0);
        render(4.0);
        CHECK_EQ(synth_active(&synth), 0);
    }

    /* and so does one that had to wait for a voice */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &synth_patches[3]));
    for (uint32_t k = 1; k <= SYNTH_VOICES; k++)
        synth_note_on(&synth, k, 30.0f + (float)k, 100.0f);
    render(0.1);
    synth_note_on(&synth, 100, 93.0f, 100.0f);
    synth_note_off(&synth, 100);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES - 1);
    render(0.05);
    CHECK(tone(wave, 2400, hz(93), RATE, NULL) > 0.003);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES - 1);
    render(1.0);
    render(0.2);
    CHECK(tone(wave, 9600, hz(93), RATE, NULL) < 1e-4);     /* and it was let go */
    CHECK_EQ(synth_active(&synth), SYNTH_VOICES - 1);

    /* nor does "every key up" leave out a note that waits */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &synth_patches[3]));
    for (uint32_t k = 1; k <= SYNTH_VOICES + 1; k++)
        synth_note_on(&synth, k, 30.0f + (float)k, 100.0f);
    CHECK_EQ(synth_held(&synth), SYNTH_VOICES);
    synth_all_off(&synth);
    CHECK_EQ(synth_held(&synth), 0);
    render(2.0);
    CHECK_EQ(synth_active(&synth), 0);
}

/* The same key down twice with no up between: the first note is let go
 * and dies away under the second. */
static void a_key_again(void)
{
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &synth_patches[3]));
    synth_note_on(&synth, 1, 60.0f, 100.0f);
    render(0.05);
    synth_note_on(&synth, 1, 64.0f, 100.0f);
    CHECK_EQ(synth_active(&synth), 2);
    CHECK_EQ(synth_held(&synth), 1);
    render(0.05);
    CHECK(tone(wave, 2400, hz(60), RATE, NULL) > 0.001);
    CHECK(tone(wave, 2400, hz(64), RATE, NULL) > 0.02);
    render(1.0);
    CHECK_EQ(synth_active(&synth), 1);
    synth_note_off(&synth, 1);
    CHECK_EQ(synth_held(&synth), 0);
    render(1.0);
    CHECK_EQ(synth_active(&synth), 0);
}

/* ------------------------------------------------------------------ LFO --- */

/* got within tol of want, in millionths */
#define CHECK_WITHIN(got, want, tol) \
    CHECK_NEAR((long long)llround((got) * 1e6), (long long)llround((want) * 1e6), \
               (long long)llround((tol) * 1e6))

/* The LFO's speed and its delay as the DX7's program works them out, by
 * hand. Speed: 0 is 11; else with a = speed * 165 / 64 it is a * 11 while
 * a is under 160 and a * ((a - 160) / 4 + 11) from there. So much is added
 * on each of the 371 ticks a second to a count that is a cycle at 65536.
 * Delay: with a = 99 - delay, ((a % 16 + 16) * 512) >> (7 - a / 16) is
 * added to another such count, and when that one is full the LFO comes by
 * the top byte of the same number in 256ths a tick, or by one; it is all
 * there at 255. */
static void lfo_numbers(void)
{
    static const struct { int speed, added; } speeds[] = {
        {0, 11}, {1, 22}, {35, 990}, {62, 1749}, {63, 1782}, {64, 1980}, {80, 4532}, {99, 8670},
    };
    static const struct { int delay, added, comes; } delays[] = {
        {99, 64, 1}, {98, 68, 1}, {83, 128, 1}, {67, 256, 1}, {50, 544, 2}, {30, 1344, 5},
        {1, 4608, 18},
    };
    static const float rates[] = {48000.0f, 44100.0f, 96000.0f, 11872.0f};

    for (unsigned r = 0; r < sizeof rates / sizeof rates[0]; r++) {
        const double ticks = 371.0 * FM_BLOCK / rates[r];      /* in a block */

        for (unsigned i = 0; i < sizeof speeds / sizeof speeds[0]; i++) {
            const int blocks = (int)(2.0f * rates[r] / FM_BLOCK);
            fm_patch_t p = sine();
            fm_program_t pr;
            fm_lfo_t l;
            double cycles = 0.0;
            float last = -1.0f;

            p.lfo_speed = (uint8_t)speeds[i].speed;
            p.lfo_wave = 2;                     /* the saw that rises all through its cycle */
            CHECK(fm_program(&pr, &p, rates[r]));
            fm_lfo_reset(&l);
            for (int b = 0; b < blocks; b++) {
                fm_lfo_step(&l, &pr);
                if (l.wave < last)
                    cycles += 1.0;
                last = l.wave;
            }
            cycles += (l.wave + 1.0) / 2.0;
            CHECK_WITHIN(cycles, speeds[i].added * ticks * blocks / 65536.0, 1e-4);
        }

        for (unsigned i = 0; i < sizeof delays / sizeof delays[0]; i++) {
            /* the blocks until it begins to come, and from there until all of it is there */
            const double wait = ceil(65536.0 / (delays[i].added * ticks));
            const double come = ceil(255.0 / (delays[i].comes * ticks)) - 1.0;
            const bool exact = rates[r] == 11872.0f;        /* a block is a tick */
            fm_patch_t p = sine();
            fm_program_t pr;
            fm_lfo_t l;
            int waited = 0, came = 0;

            p.lfo_delay = (uint8_t)delays[i].delay;
            CHECK(fm_program(&pr, &p, rates[r]));
            fm_lfo_reset(&l);
            CHECK(l.fade == 255.0f / 256.0f);
            fm_lfo_on(&l, &pr);
            CHECK(l.fade == 0.0f);
            while (l.fade == 0.0f && waited < 100000) {
                fm_lfo_step(&l, &pr);
                waited++;
            }
            while (l.fade < 255.0f / 256.0f && came < 100000) {
                fm_lfo_step(&l, &pr);
                came++;
            }
            CHECK_NEAR(waited, wait, exact ? 0 : 1 + wait / 1000);
            CHECK_NEAR(came, come, exact ? 0 : 1 + come / 1000);
            fm_lfo_step(&l, &pr);
            CHECK(l.fade == 255.0f / 256.0f);
        }
    }

    /* delay 99 by hand: 1024 ticks, 2.76 s, and 255 more, 0.69 s. And with
     * no delay a key sends nothing away. */
    {
        fm_patch_t p = sine();
        fm_program_t pr;
        fm_lfo_t l;

        p.lfo_delay = 99;
        CHECK(fm_program(&pr, &p, 11872.0f));
        fm_lfo_reset(&l);
        fm_lfo_on(&l, &pr);
        for (int t = 1; t <= 1279; t++) {
            fm_lfo_step(&l, &pr);
            CHECK(l.fade == (float)(t < 1024 ? 0 : t - 1023 > 255 ? 255 : t - 1023) / 256.0f);
        }
        p.lfo_delay = 0;
        CHECK(fm_program(&pr, &p, RATE));
        fm_lfo_reset(&l);
        fm_lfo_on(&l, &pr);
        CHECK(l.fade == 255.0f / 256.0f);
        fm_lfo_step(&l, &pr);
        CHECK(l.fade == 255.0f / 256.0f);
    }
}

/* Where each wave is an eighth of a cycle after the cycle began, and
 * three, five and seven eighths. */
static void lfo_waves(void)
{
    static const double at[5][4] = {
        {0.5, -0.5, -0.5, 0.5},                     /* triangle: from the top down, and up again */
        {0.75, 0.25, -0.25, -0.75},                 /* saw down */
        {-0.75, -0.25, 0.25, 0.75},                 /* saw up */
        {-1.0, -1.0, 1.0, 1.0},                     /* square: the bottom first */
        {-0.70711, -0.70711, 0.70711, 0.70711},     /* sine: down first */
    };
    static const int held[] = {17, -12, -83, 8}, since[] = {1, 31, 62, 92};
    const double moved = 990.0 * 371.0 * FM_BLOCK / RATE / 65536.0;     /* speed 35, in a block */
    fm_patch_t p = sine();
    fm_program_t pr;
    fm_lfo_t l;
    float last = 2.0f;
    int n = 0;

    p.lfo_speed = 35;
    for (int w = 0; w < 5; w++) {
        p.lfo_wave = (uint8_t)w;
        CHECK(fm_program(&pr, &p, RATE));
        for (int k = 0; k < 4; k++) {
            fm_lfo_reset(&l);
            l.phase = (uint32_t)(2 * k + 1) * (1u << 29) - pr.lfo_inc;
            fm_lfo_step(&l, &pr);
            CHECK_WITHIN(l.wave, at[w][k], 1e-4);
        }
    }

    /* a key that goes down begins the cycle if the patch says so, and
     * only then */
    p.lfo_wave = 1;
    for (int sync = 0; sync < 2; sync++) {
        p.lfo_sync = (uint8_t)sync;
        CHECK(fm_program(&pr, &p, RATE));
        fm_lfo_reset(&l);
        l.phase = 3u << 29;
        fm_lfo_on(&l, &pr);
        fm_lfo_step(&l, &pr);
        CHECK_WITHIN(l.wave, (sync ? 1.0 : 0.25) - 2.0 * moved, 1e-4);
    }

    /* The sixth wave holds another number for every cycle, the DX7's kind
     * of chance: the last one times 179 and 17 more, of which the low byte
     * as -128..127. From nothing that is 17, -12, -83, 8. At speed 99 a
     * cycle is 30.56 blocks. */
    p.lfo_wave = 5;
    p.lfo_speed = 99;
    p.lfo_sync = 1;
    CHECK(fm_program(&pr, &p, RATE));
    fm_lfo_reset(&l);
    fm_lfo_step(&l, &pr);
    CHECK(l.wave == 0.0f);
    fm_lfo_on(&l, &pr);
    for (int b = 1; b <= 120; b++) {
        fm_lfo_step(&l, &pr);
        if (l.wave == last)
            continue;
        CHECK(n < 4);
        if (n < 4) {
            CHECK_EQ(b, since[n]);
            CHECK(l.wave == (float)held[n] / 128.0f);
        }
        last = l.wave;
        n++;
    }
    CHECK_EQ(n, 4);
}

/* The DX7's LFO in its own whole numbers, a tick at a time, as its
 * program runs it: a count of 16 bits for the cycle, another for the
 * delay, a byte for how much of the LFO is there, and a wave from -128 to
 * 127. A key that begins the cycle sets the count to 0x7FFF. */
typedef struct {
    uint16_t phase, delay;
    uint8_t fade, random;
    int     held;
} dx7_lfo_t;

static int byte_as_signed(unsigned x)
{
    x &= 0xFF;
    return x < 128 ? (int)x : (int)x - 256;
}

static void dx7_key(dx7_lfo_t *d, const fm_patch_t *p)
{
    if (p->lfo_delay) {
        d->delay = 0;
        d->fade = 0;
    }
    if (p->lfo_sync)
        d->phase = 0x7FFF;
}

static int dx7_tick(dx7_lfo_t *d, int speed, int wait, int wave)
{
    const unsigned sum = d->delay + (unsigned)wait, before = d->phase;
    unsigned now;

    if (sum > 0xFFFF) {
        const int f = d->fade + (wait >> 8 ? wait >> 8 : 1);

        d->delay = 0xFFFF;
        d->fade = (uint8_t)(f > 255 ? 255 : f);
    } else {
        d->delay = (uint16_t)sum;
    }
    now = (before + (unsigned)speed) & 0xFFFF;
    d->phase = (uint16_t)now;
    if (before < 0x8000 && now >= 0x8000) {
        d->random = (uint8_t)((d->random * 179 + 17) & 0xFF);
        d->held = byte_as_signed(d->random);
    }
    switch (wave) {
    case 0:
        return (int)((now & 0x8000 ? ~now & 0xFFFF : now) >> 7) - 128;
    case 1:
        return byte_as_signed(~(now >> 8));
    case 2:
        return byte_as_signed(now >> 8);
    case 3:
        return now & 0x8000 ? -128 : 127;
    case 4:
        return (int)lround(127.0 * sin(2.0 * PI * now / 65536.0));
    default:
        return d->held;
    }
}

/* At 11872 samples a second a block is a tick, and there fm_lfo_step() is
 * the DX7's LFO tick for tick: as much of it there, to the 256th, and the
 * wave where the DX7's is, which has it in 128 steps (and its sine from a
 * small table: a step and a half is allowed there). What comes of the wave
 * is in the DX7's terms too. The pitch moves by the wave, times how much
 * of the LFO is there, times the depth (depth * 165 / 64, of 256), times
 * what the sensitivity lets through (0, 10, 20, 33, 55, 92, 153, 255 of
 * 256), in octaves. A level goes down by how far the wave is under its
 * top, as 0..1, times how much of the LFO is there, times the depth: that
 * is m, and of an operator that takes all of it (1 - m)^2 is left. */
static void lfo_tick_for_tick(void)
{
    static const struct { int speed, added, delay, wait; } at[] = {
        {35, 990, 50, 544}, {99, 8670, 0, 4864}, {0, 11, 99, 64}, {64, 1980, 1, 4608},
    };
    static const int sens[8] = {0, 10, 20, 33, 55, 92, 153, 255};

    for (int wave = 0; wave < 6; wave++)
        for (int sync = 0; sync < 2; sync++)
            for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
                dx7_lfo_t d = {.phase = 0x8000, .delay = 0xFFFF, .fade = 255};
                fm_patch_t p = sine();
                fm_program_t pr;
                fm_lfo_t l;
                double pitch_depth, amp_depth;

                p.lfo_wave = (uint8_t)wave;
                p.lfo_sync = (uint8_t)sync;
                p.lfo_speed = (uint8_t)at[i].speed;
                p.lfo_delay = (uint8_t)at[i].delay;
                p.lfo_pitch = (uint8_t)(99 - 13 * wave - 5 * (int)i);
                p.lfo_amp = (uint8_t)(20 + 15 * wave + sync);
                p.pitch_sens = (uint8_t)(1 + (wave + (int)i) % 7);
                pitch_depth = ((p.lfo_pitch * 165) >> 6) / 256.0 * sens[p.pitch_sens] / 256.0;
                amp_depth = ((p.lfo_amp * 165) >> 6) / 256.0;
                CHECK(fm_program(&pr, &p, 11872.0f));
                fm_lfo_reset(&l);
                for (int t = 0; t < 3000; t++) {
                    double there, a;
                    int w;

                    if (t == 40 || t == 1500) {         /* a key goes down */
                        fm_lfo_on(&l, &pr);
                        dx7_key(&d, &p);
                    }
                    fm_lfo_step(&l, &pr);
                    w = dx7_tick(&d, at[i].added, at[i].wait, wave);
                    there = d.fade / 256.0;
                    CHECK(l.fade == (float)there);
                    CHECK_WITHIN(l.wave, w / 128.0, wave == 4 ? 0.0118 : 0.0079);
                    CHECK_WITHIN(l.pitch, l.wave * there * pitch_depth, 1e-6);
                    a = 1.0 - (1.0 - l.wave) / 2.0 * there * amp_depth;
                    CHECK(l.amp[0] == 1.0f);
                    CHECK_WITHIN(l.amp[1], sqrt(a), 1e-6);
                    CHECK_WITHIN(l.amp[2], a, 1e-6);
                    CHECK_WITHIN(l.amp[3], a * a, 1e-6);
                }
            }
}

/* What the LFO asks for reaches the operators. Its pitch goes to all of
 * them, also those at a fixed frequency, which the pitch envelope leaves
 * alone; its factor for a sensitivity goes to the operators that have that
 * sensitivity, whether they are heard or modulate. */
static void lfo_reaches_the_operators(void)
{
    static const float amp[4] = {1.0f, 0.8f, 0.5f, 0.25f}, pitches[] = {0.125f, -0.5f, 0.0f};
    fm_patch_t p = blank(5);
    fm_program_t pr;
    fm_voice_t v, plain;
    fm_lfo_t l = *still();
    float out[FM_BLOCK];

    for (int k = 0; k < FM_OPS; k++) {
        p.op[k].out = 90;
        p.op[k].amp_sens = (uint8_t)(k % 4);
        p.op[k].fixed = k >= 4;
        p.op[k].coarse = (uint8_t)(k >= 4 ? 2 : k + 1);
    }
    memset(p.pitch_level, 60, sizeof p.pitch_level);    /* 10/32 of an octave up, all the time */
    CHECK(fm_program(&pr, &p, RATE));
    memset(&v, 0, sizeof v);
    fm_voice_on(&v, &pr, 60.0f, 100.0f, NULL);
    plain = v;
    memcpy(l.amp, amp, sizeof amp);
    for (unsigned i = 0; i < sizeof pitches / sizeof pitches[0]; i++) {
        l.pitch = pitches[i];
        memset(out, 0, sizeof out);
        fm_voice_render(&v, &pr, &l, out, 1.0f, 1.0f);
        fm_voice_render(&plain, &pr, still(), out, 1.0f, 1.0f);
        for (int k = 0; k < FM_OPS; k++) {
            CHECK_OCTAVES(log2((double)v.op[k].inc / (double)v.op[k].inc0),
                          (k >= 4 ? 0.0 : 10.0 / 32.0) + pitches[i]);
            CHECK_WITHIN(v.op[k].gain / plain.op[k].gain, amp[k % 4], 1e-6);
        }
    }
    CHECK(v.op[4].inc == (uint32_t)v.op[4].inc0);

    /* the voice's next note is moved as its last one was */
    l.pitch = 0.125f;
    for (int note = 60; note <= 72; note += 12) {
        fm_voice_on(&v, &pr, (float)note, 100.0f, NULL);
        fm_voice_render(&v, &pr, &l, out, 1.0f, 1.0f);
        for (int k = 0; k < FM_OPS; k++)
            CHECK_OCTAVES(log2((double)v.op[k].inc / (double)v.op[k].inc0),
                          (k >= 4 ? 0.0 : 10.0 / 32.0) + 0.125);
    }

    /* It takes an operator above what the sample rate carries, 14080 Hz
     * to 23680: that one is left out for as long, and comes back. */
    p = sine();
    CHECK(fm_program(&pr, &p, RATE));
    memset(&v, 0, sizeof v);
    fm_voice_on(&v, &pr, 129.0f, 100.0f, NULL);
    l = *still();
    for (int b = 0; b < 12; b++) {
        l.pitch = b >= 4 && b < 8 ? 0.75f : 0.0f;
        memset(out, 0, sizeof out);
        fm_voice_render(&v, &pr, &l, out, 1.0f, 1.0f);
        if (b == 3 || b == 11)
            CHECK(peak(out, FM_BLOCK) > 0.02);
        if (b >= 5 && b < 8)
            CHECK(all_zero(out, FM_BLOCK));
    }
}

/* Vibrato as it is heard. A square stays at its bottom for the first half
 * of its cycle, eight seconds at speed 0: for as long the note is lower by
 * the depth's 256ths (depth * 165 / 64) times the sensitivity's (0, 10,
 * 20, 33, 55, 92, 153, 255) times the 255 of 256 that the LFO is there, in
 * octaves. */
static void lfo_moves_the_pitch(void)
{
    static const struct { int sens, depth; double octaves; } at[] = {
        {7, 99, 255.0 * 255 * 255 / 16777216},  {6, 99, 153.0 * 255 * 255 / 16777216},
        {5, 99, 92.0 * 255 * 255 / 16777216},   {4, 99, 55.0 * 255 * 255 / 16777216},
        {3, 50, 33.0 * 128 * 255 / 16777216},   {2, 99, 20.0 * 255 * 255 / 16777216},
        {1, 99, 10.0 * 255 * 255 / 16777216},   {7, 1, 255.0 * 2 * 255 / 16777216},
        {0, 99, 0.0},                           {7, 0, 0.0},
    };

    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++) {
        fm_patch_t p = sine();
        double f = 440.0 * pow(2.0, -at[i].octaves);

        p.lfo_wave = 3;
        p.pitch_sens = (uint8_t)at[i].sens;
        p.lfo_pitch = (uint8_t)at[i].depth;
        CHECK_HZ(pitch_of(&p, RATE, 69.0f, f), f);
        /* an operator at a fixed frequency, 1000 Hz, goes with it */
        p.op[0].fixed = 1;
        p.op[0].coarse = 3;
        f = 1000.0 * pow(2.0, -at[i].octaves);
        CHECK_HZ(pitch_of(&p, RATE, 69.0f, f), f);
    }
}

/* Tremolo as it is heard, with the same square at its bottom: of an
 * operator that takes all of it (1 - m)^2 is left, where m is the depth's
 * 256ths times 255 of 256. One that takes half is down half as many dB,
 * one that takes a quarter a quarter as many. */
static void lfo_moves_the_levels(void)
{
    static const struct { int depth; double m; } at[] = {
        {99, 255.0 * 255 / 65536}, {50, 128.0 * 255 / 65536}, {20, 51.0 * 255 / 65536}, {0, 0.0},
    };
    static const double share[4] = {0.0, 0.25, 0.5, 1.0};
    fm_patch_t p = sine();
    const double plain = level_of(&p, 100.0f);

    p.lfo_wave = 3;
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; i++)
        for (int s = 0; s < 4; s++) {
            p.lfo_amp = (uint8_t)at[i].depth;
            p.op[0].amp_sens = (uint8_t)s;
            CHECK_DB(level_of(&p, 100.0f) - plain, share[s] * 40.0 * log10(1.0 - at[i].m), 0.01);
        }
    /* depth 99 is 84 dB */
    CHECK_DB(40.0 * log10(1.0 - at[0].m), -84.3, 0.05);
}

/* One sine, and an LFO that takes its level all the way down with a square
 * that is at its bottom for the first eight seconds: while the LFO is
 * there the note cannot be heard. */
static fm_patch_t gated(void)
{
    fm_patch_t p = sine();

    p.lfo_wave = 3;
    p.lfo_amp = 99;
    p.op[0].amp_sens = 3;
    return p;
}

#define FULL    (ONE / 6.0)     /* the sine at its loudest */

static bool loud(const float *x, int n, double f)
{
    return fabs(tone(x, n, f, RATE, NULL) / FULL - 1.0) < 0.02;
}

static bool gone(const float *x, int n, double f)
{
    return tone(x, n, f, RATE, NULL) < FULL * 1e-3;
}

/* After a key has gone down the LFO stays away for as long as the patch's
 * delay says, and then it comes: for every note, also for those that
 * sounded already, since there is one LFO. Delay 30 by hand: 1344 a tick,
 * so the count is full on the 49th tick, after 0.132 s, and with each tick
 * from then on 5 of 256 come: all of it in 51 ticks, 0.137 s. */
static void lfo_waits_for_a_key(void)
{
    fm_patch_t p = gated();

    p.lfo_delay = 30;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    render(0.12);
    CHECK(loud(wave + 480, 4800, 440.0));
    render(0.4);
    CHECK(gone(wave + 14400, 4800, 440.0));

    /* another key, 3520 Hz: the LFO is away from the first block of that
     * key's note on */
    synth_note_on(&synth, 2, 105.0f, 100.0f);
    render(0.12);
    CHECK(peak(wave, FM_BLOCK) > FULL * 0.5);
    CHECK(loud(wave + 480, 4800, 440.0));
    CHECK(loud(wave + 480, 4800, 3520.0));
    render(0.4);
    CHECK(gone(wave + 14400, 4800, 440.0));
    CHECK(gone(wave + 14400, 4800, 3520.0));

    /* a key that goes up does nothing to it */
    synth_note_off(&synth, 2);
    render(0.1);
    CHECK(gone(wave, 4800, 440.0));
    CHECK_EQ(synth_held(&synth), 1);

    /* and with no delay it is there from the first */
    p.lfo_delay = 0;
    play(&p, RATE, 69.0f, 100.0f, 0.0, 4800);
    CHECK(peak(wave, 4800) < FULL * 1e-3);
    synth_note_on(&synth, 2, 81.0f, 100.0f);
    render(0.1);
    CHECK(peak(wave, 4800) < FULL * 1e-3);
}

/* A patch with lfo_sync begins the LFO's cycle with every key; without it
 * the LFO goes on as it was. Speed 35 is 990 a tick, 5.604 cycles a
 * second, 178 ms each, and the square is at its bottom for the first half.
 * Three keys at once, since there is one LFO however many notes sound, and
 * it goes at its own speed. */
static void lfo_begins_with_a_key(void)
{
    for (int sync = 0; sync < 2; sync++) {
        fm_patch_t p = gated();

        p.lfo_speed = 35;
        p.lfo_sync = (uint8_t)sync;
        CHECK(synth_init(&synth, RATE));
        CHECK(synth_patch(&synth, &p));
        render(0.13);                           /* 0.73 of a cycle: the square is at its top */
        synth_note_on(&synth, 1, 69.0f, 100.0f);
        synth_note_on(&synth, 2, 57.0f, 100.0f);
        synth_note_on(&synth, 3, 81.0f, 100.0f);
        render(0.14);
        /* 5 to 40 ms after the keys, and 100 to 135 ms */
        if (sync) {
            CHECK(gone(wave + 240, 1680, 440.0));
            CHECK(loud(wave + 4800, 1680, 440.0));
        } else {
            CHECK(loud(wave + 240, 1680, 440.0));
            CHECK(gone(wave + 4800, 1680, 440.0));
        }
    }
}

/* A patch's LFO is as new when the patch comes, all there and at the
 * beginning of its cycle, whatever the last patch's was doing: here that
 * one was sent away by a key and is 0.73 of a cycle on. So the new patch's
 * first note cannot be heard. Once with nothing sounding when the patch
 * comes, and once with a note that has to be faded out first. */
static void lfo_of_a_new_patch(void)
{
    fm_patch_t a = sine(), b = gated();

    a.lfo_speed = 35;
    a.lfo_delay = 99;
    for (int sounding = 0; sounding < 2; sounding++) {
        CHECK(synth_init(&synth, RATE));
        CHECK(synth_patch(&synth, &a));
        synth_note_on(&synth, 1, 69.0f, 100.0f);
        render(0.08);
        if (!sounding)
            synth_note_off(&synth, 1);
        render(0.05);
        CHECK_EQ(synth_active(&synth), sounding);
        CHECK(synth_patch(&synth, &b));
        synth_note_on(&synth, 2, 69.0f, 100.0f);
        render(0.06);
        CHECK(peak(wave + 480, 2400) < FULL * 1e-3);
        CHECK_EQ(synth_active(&synth), 1);
    }

    /* A note that had to wait for its voice, the 4 ms in which the last
     * patch's note is faded out, sends the LFO away when it begins, and is
     * heard from its first block on. */
    b.lfo_delay = 30;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &a));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    render(0.13);
    CHECK(synth_patch(&synth, &b));
    synth_note_on(&synth, 2, 105.0f, 100.0f);
    render(0.06);
    CHECK(peak(wave + 192, FM_BLOCK) > FULL * 0.5);
    CHECK(loud(wave + 480, 2400, 3520.0));
}

/* A patch that has a depth and no sensitivity, or sensitivities and no
 * depth, is to the last bit what it is with no LFO. */
static void lfo_asked_for_nothing(void)
{
    static float plain[24000];
    fm_patch_t p = synth_patches[0];

    play(&synth_patches[0], RATE, 60.0f, 100.0f, 0.0, 24000);
    memcpy(plain, wave, sizeof plain);
    CHECK(peak(plain, 24000) > 0.02);

    p.lfo_speed = 80;
    p.lfo_wave = 4;
    p.lfo_pitch = 99;
    p.lfo_amp = 99;
    play(&p, RATE, 60.0f, 100.0f, 0.0, 24000);
    CHECK(!memcmp(plain, wave, sizeof plain));

    p.lfo_pitch = 0;
    p.lfo_amp = 0;
    p.pitch_sens = 7;
    for (int k = 0; k < FM_OPS; k++)
        p.op[k].amp_sens = 3;
    play(&p, RATE, 60.0f, 100.0f, 0.0, 24000);
    CHECK(!memcmp(plain, wave, sizeof plain));

    /* and with both it is not */
    p.lfo_pitch = 20;
    play(&p, RATE, 60.0f, 100.0f, 0.0, 24000);
    CHECK(memcmp(plain, wave, sizeof plain) != 0);
}

/* ------------------------------------------------------------- pressure --- */

static double held_level(float pressure)
{
    synth_pressure(&synth, 1, pressure);
    render(0.1);
    render(0.2);
    return db(tone(wave, 9600, 440.0, RATE, NULL) / (ONE / 6.0));
}

/* How much of a sound is high up: how fast it moves for how large it is. */
static double brightness(const float *x, int n)
{
    double d = 0.0, a = 0.0;

    for (int i = 1; i < n; i++) {
        d += (double)(x[i] - x[i - 1]) * (x[i] - x[i - 1]);
        a += (double)x[i] * x[i];
    }
    return sqrt(d / a);
}

static void pressure(void)
{
    fm_patch_t p = sine();
    double soft, hard;

    /* on a carrier it is loudness: `press` steps of the output level at
     * full pressure, and in proportion below */
    p.op[0].out = 91;
    p.op[0].press = 8;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    CHECK_DB(held_level(0.0f), -8 * DB_STEP, 0.02);
    CHECK_DB(held_level(1.0f), 0.0, 0.02);
    CHECK_DB(held_level(0.5f), -4 * DB_STEP, 0.02);
    CHECK_DB(held_level(7.0f), 0.0, 0.02);              /* 0..1 and no further */
    CHECK_DB(held_level(-3.0f), -8 * DB_STEP, 0.02);
    CHECK_DB(held_level(nanf("")), -8 * DB_STEP, 0.02);
    synth_pressure(&synth, 2, 1.0f);                    /* another key's is not this one's */
    CHECK_DB(held_level(0.0f), -8 * DB_STEP, 0.02);

    /* it is followed in a few milliseconds, not at once: no click */
    synth_pressure(&synth, 1, 1.0f);
    render(0.1);
    CHECK(click(4800) < 0.0025);
    CHECK(tone(wave, 256, 440.0, RATE, NULL) < 0.02);
    CHECK(tone(wave + 2400, 2400, 440.0, RATE, NULL) > 0.0299);

    /* a note that still waits for a voice has its key's pressure when it begins */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    for (uint32_t k = 2; k <= SYNTH_VOICES + 1; k++)
        synth_note_on(&synth, k, 100.0f, 100.0f);
    render(0.05);
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    synth_pressure(&synth, 1, 1.0f);
    render(0.1);
    render(0.2);
    CHECK_DB(db(tone(wave, 9600, 440.0, RATE, NULL) / (ONE / 6.0)), 0.0, 0.02);

    /* a negative one takes away */
    p.op[0].out = 99;
    p.op[0].press = -16;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    CHECK_DB(held_level(1.0f), -16 * DB_STEP, 0.02);

    /* on a modulator it is brightness: SWELL opens up */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &synth_patches[1]));
    synth_note_on(&synth, 1, 57.0f, 100.0f);
    render(1.0);
    render(0.5);
    soft = brightness(wave, 24000);
    synth_pressure(&synth, 1, 1.0f);
    render(0.5);
    render(0.5);
    hard = brightness(wave, 24000);
    CHECK(hard > 1.5 * soft);
}

/* ------------------------------------------------------------- the way out --- */

static void never_beyond_one(void)
{
    double m;

    /* one note is what the voice makes, to the last bit */
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &synth_patches[3]));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    render(0.2);
    CHECK_NEAR((long long)llround(1e6 * peak(wave + 4800, 4800)), 30000, 30);

    /* turned up it grows as much, up to three quarters */
    synth_volume(&synth, 16.0f);
    render(0.2);
    CHECK_NEAR((long long)llround(1e6 * peak(wave + 4800, 4800)), 480000, 480);

    /* and beyond that it is bent, not cut: 0.96 comes out as 0.864 */
    synth_note_on(&synth, 2, 69.0f, 100.0f);
    render(0.2);
    CHECK_NEAR((long long)llround(1e6 * peak(wave + 4800, 4800)),
               (long long)llround(1e6 * (0.75 + 0.25 * (0.84 / 1.84))), 1500);

    /* everything at once, far too loud: near 1 and never there */
    CHECK(synth_init(&synth, RATE));
    synth_volume(&synth, 1000.0f);
    for (uint32_t k = 0; k < 40; k++)
        synth_note_on(&synth, k, 30.0f + 2.0f * (float)k, 127.0f);
    render(2.0);
    m = peak(wave, 96000);
    CHECK(m > 0.9 && m < 1.0);
    for (int i = 0; i < 96000; i++)
        CHECK(wave[i] == wave[i]);

    /* a volume that is no number is none */
    synth_volume(&synth, nanf(""));
    render(0.01);
    render(0.1);
    CHECK(all_zero(wave, 4800));
    synth_volume(&synth, -1.0f);
    render(0.1);
    CHECK(all_zero(wave, 4800));
}

/* What comes out does not depend on how many samples are asked for at a
 * time. */
static void perform(const int *chunks, int count, float *out)
{
    static const struct { int at; char what; uint32_t key; float a; } score[] = {
        {0, 'n', 1, 60.0f},     {1000, 'n', 2, 67.3f},  {3333, 'p', 1, 0.7f},
        {5000, 'f', 1, 0.0f},   {7777, 'n', 3, 52.0f},  {9000, 'c', 0, 0.0f},
        {9001, 'n', 4, 71.0f},  {9500, 'p', 4, 1.0f},   {15000, 'a', 0, 0.0f},
        {24000, 'e', 0, 0.0f},
    };
    fm_patch_t first = synth_patches[1];
    int at = 0, c = 0;

    /* with an LFO that does all it can */
    first.lfo_speed = 70;
    first.lfo_delay = 20;
    first.lfo_pitch = 30;
    first.lfo_amp = 40;
    first.lfo_sync = 1;
    first.lfo_wave = 5;
    first.pitch_sens = 4;
    first.op[0].amp_sens = 2;
    first.op[1].amp_sens = 3;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &first));
    for (unsigned e = 0; score[e].what != 'e' || at < score[e].at;) {
        int n;

        if (at == score[e].at) {
            switch (score[e].what) {
            case 'n': synth_note_on(&synth, score[e].key, score[e].a, 90.0f); break;
            case 'f': synth_note_off(&synth, score[e].key); break;
            case 'p': synth_pressure(&synth, score[e].key, score[e].a); break;
            case 'c': CHECK(synth_patch(&synth, &synth_patches[0])); break;
            default:  synth_all_off(&synth); break;
            }
            e++;
            continue;
        }
        n = chunks[c++ % count];
        if (n > score[e].at - at)
            n = score[e].at - at;
        synth_render(&synth, out + at, NULL, n);
        at += n;
    }
}

static void chunks_do_not_matter(void)
{
    static const int whole[] = {24000}, small[] = {1, 7, 33, 64, 500, 31, 32, 2};
    static float a[24000], b[24000];

    perform(whole, 1, a);
    perform(small, 8, b);
    CHECK(peak(a, 24000) > 0.02);
    CHECK(!memcmp(a, b, sizeof a));

    /* and the right channel is the left */
    CHECK(synth_init(&synth, RATE));
    synth_note_on(&synth, 1, 60.0f, 100.0f);
    synth_render(&synth, a, b, 24000);
    CHECK(!memcmp(a, b, sizeof a));
}

/* -------------------------------------------------------------- patches --- */

static void patch_changes(void)
{
    fm_patch_t p = sine(), bad = sine();

    p.op[0].coarse = 2;
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, &synth_patches[3]));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    render_n(151 * FM_BLOCK);                           /* near the top of its wave */

    /* one that is not a patch changes nothing */
    bad.algorithm = 33;
    CHECK(!synth_patch(&synth, &bad));
    render(0.1);
    CHECK(tone(wave, 4800, 440.0, RATE, NULL) > 0.0299);
    render_n(151 * FM_BLOCK - 4800);

    /* what sounds is turned down in 4 ms, as the patch it was begun with */
    CHECK(synth_patch(&synth, &synth_patches[0]));
    CHECK_EQ(synth_active(&synth), 1);
    render(0.02);
    CHECK(click(960) < 0.006);
    CHECK(wave[150] != 0.0f);
    CHECK(all_zero(wave + 192, 768));
    CHECK_EQ(synth_active(&synth), 0);
    CHECK(synth_patch(&synth, &synth_patches[3]));
    synth_note_on(&synth, 1, 69.0f, 100.0f);
    render_n(151 * FM_BLOCK);

    /* and a note that comes meanwhile is the new patch's */
    CHECK(synth_patch(&synth, &p));
    synth_note_on(&synth, 2, 69.0f, 100.0f);
    CHECK_EQ(synth_held(&synth), 1);
    render(0.02);
    CHECK(click(960) < 0.006);
    render(0.4);
    CHECK_EQ(synth_active(&synth), 1);
    CHECK(tone(wave, 19200, 440.0, RATE, NULL) < 1e-4);
    CHECK_HZ(pitch(wave, 19200, 880.0, RATE), 880.0);
    synth_note_off(&synth, 1);
    CHECK_EQ(synth_held(&synth), 1);
    synth_note_off(&synth, 2);
    CHECK_EQ(synth_held(&synth), 0);
}

static void patches_are_checked(void)
{
    fm_program_t pr;
    fm_patch_t p;

    for (int n = 0; n < synth_patch_count; n++) {
        CHECK(fm_patch_ok(&synth_patches[n]));
        CHECK(synth_patches[n].name[0]);
        CHECK(memchr(synth_patches[n].name, 0, sizeof synth_patches[n].name) != NULL);
    }
    CHECK(synth_patch_count >= 3);

#define BAD(field, value) \
    do { p = synth_patches[0]; p.field = value; CHECK(!fm_patch_ok(&p)); \
         CHECK(!fm_program(&pr, &p, RATE)); } while (0)
    BAD(algorithm, 0);
    BAD(algorithm, 33);
    BAD(feedback, 8);
    BAD(key_sync, 2);
    BAD(transpose, 49);
    BAD(lfo_speed, 100);
    BAD(lfo_delay, 100);
    BAD(lfo_pitch, 100);
    BAD(lfo_amp, 100);
    BAD(lfo_sync, 2);
    BAD(lfo_wave, 6);
    BAD(pitch_sens, 8);
    for (int i = 0; i < 4; i++) {
        BAD(pitch_rate[i], 100);
        BAD(pitch_level[i], 100);
    }
    for (int k = 0; k < FM_OPS; k++) {
        BAD(op[k].rate[k % 4], 100);
        BAD(op[k].level[k % 4], 100);
        BAD(op[k].out, 100);
        BAD(op[k].vel, 8);
        BAD(op[k].rate_scale, 8);
        BAD(op[k].fixed, 2);
        BAD(op[k].coarse, 32);
        BAD(op[k].fine, 100);
        BAD(op[k].detune, 8);
        BAD(op[k].detune, -8);
        BAD(op[k].press, 100);
        BAD(op[k].press, -100);
        BAD(op[k].brk, 100);
        BAD(op[k].depth[k % 2], 100);
        BAD(op[k].curve[k % 2], 4);
        BAD(op[k].amp_sens, 4);
    }
#undef BAD
    p = synth_patches[0];
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(!fm_program(&pr, &p, 7999.0f));
    CHECK(!fm_program(&pr, &p, nanf("")));
    CHECK(!fm_program(&pr, &p, 1e9f));
}

/* Each patch that comes with the instrument: a chord is heard, is not too
 * loud, and ends when the keys are up. */
static void patches_play(void)
{
    for (int n = 0; n < synth_patch_count; n++) {
        double m;
        int seconds = 0;

        CHECK(synth_init(&synth, RATE));
        CHECK(synth_patch(&synth, &synth_patches[n]));
        for (uint32_t k = 0; k < 4; k++)
            synth_note_on(&synth, k, 48.0f + 5.0f * (float)k, 110.0f);
        render(1.0);
        m = peak(wave, 48000);
        CHECK(m > 0.02 && m < 0.75);
        for (int i = 0; i < 48000; i++)
            CHECK(wave[i] == wave[i]);
        synth_all_off(&synth);
        while (synth_active(&synth) && seconds < 30) {
            render(1.0);
            seconds++;
        }
        CHECK_EQ(synth_active(&synth), 0);
        render(0.1);
        CHECK(all_zero(wave, 4800));
    }
}

int main(void)
{
    RUN(sine_table);
    RUN(gain_table);
    RUN(algorithm_table);
    RUN(algorithms_sound_as_wired);
    RUN(carriers_are_heard);
    RUN(pitches);
    RUN(too_high_is_silent);
    RUN(pitch_envelope_levels);
    RUN(pitch_envelope_moves);
    RUN(pitch_envelope_is_heard);
    RUN(pitch_envelope_too_high);
    RUN(levels);
    RUN(velocity);
    RUN(level_scaling);
    RUN(envelope_speeds);
    RUN(envelope_rises);
    RUN(envelope_holds_and_lets_go);
    RUN(modulation);
    RUN(feedback);
    RUN(nothing_is_silence);
    RUN(voices_run_out);
    RUN(taken_away_evenly);
    RUN(released_go_first);
    RUN(silent_go_before_sounding);
    RUN(short_notes_are_heard);
    RUN(a_key_again);
    RUN(lfo_numbers);
    RUN(lfo_waves);
    RUN(lfo_tick_for_tick);
    RUN(lfo_reaches_the_operators);
    RUN(lfo_moves_the_pitch);
    RUN(lfo_moves_the_levels);
    RUN(lfo_waits_for_a_key);
    RUN(lfo_begins_with_a_key);
    RUN(lfo_of_a_new_patch);
    RUN(lfo_asked_for_nothing);
    RUN(pressure);
    RUN(never_beyond_one);
    RUN(chunks_do_not_matter);
    RUN(patch_changes);
    RUN(patches_are_checked);
    RUN(patches_play);
    return T_DONE();
}
