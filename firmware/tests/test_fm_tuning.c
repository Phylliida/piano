/* The FM voice under a tuning: which operators move together and with
 * what, that a shift is so many cents, and that the instrument moves them
 * as the tuning says. test_synth.c says what the voice is without one. */
#include <math.h>
#include <string.h>

#include "synth.h"
#include "t.h"

#define PI      3.14159265358979323846
#define RATE    48000.0f
#define ONE     0.18            /* a voice at its loudest, in the output (VOICE_GAIN in common.h) */
#define WAVE    (4 * 48000)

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

/* A patch whose operators are all on the note, up at once, and silent. */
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

/* Six sines side by side, as loud as each other, on these multiples of the
 * note. */
static fm_patch_t sines(const int *coarse)
{
    fm_patch_t p = blank(32);

    for (int k = 0; k < FM_OPS; k++) {
        p.op[k].out = 99;
        p.op[k].coarse = (uint8_t)coarse[k];
    }
    return p;
}

/* A new instrument that has this patch. */
static void fresh(const fm_patch_t *p)
{
    CHECK(synth_init(&synth, RATE));
    CHECK(synth_patch(&synth, p));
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

/* What each operator of one note turns by in a sample, when the voice is
 * told where they go. */
static void told(const fm_program_t *pr, float note, const float *shift, float *inc0)
{
    static fm_voice_t v;

    fm_voice_on(&v, pr, note, 100.0f, shift);
    for (int k = 0; k < FM_OPS; k++)
        inc0[k] = v.op[k].inc0;
}

/* n samples of one voice by itself, added to out[]. */
static void sound(fm_voice_t *v, const fm_program_t *pr, float *out, int n)
{
    fm_lfo_t lfo;

    fm_lfo_reset(&lfo);
    memset(out, 0, (size_t)n * sizeof out[0]);
    for (int i = 0; i + FM_BLOCK <= n; i += FM_BLOCK) {
        fm_lfo_step(&lfo, pr);
        fm_voice_render(v, pr, &lfo, out + i, 1.0f, 1.0f);
    }
}

static double cents_of(double ratio)
{
    return 1200.0 * log2(ratio);
}

/* ------------------------------------------------- what moves with what --- */

/* The 32 algorithms, drawn as the DX7's panel has them and read off here by
 * hand: operators 1 to 6, and those with one digit are wired together. */
static const char wired[FM_ALGORITHMS][FM_OPS + 1] = {
    "112222", "112222", "111222", "111222", "112233", "112233", "112222", "112222",
    "112222", "111222", "111222", "112222", "112222", "112222", "112222", "111111",
    "111111", "111111", "111222", "111222", "111222", "112222", "122333", "123333",
    "123444", "122333", "122333", "112223", "123344", "123334", "123455", "123456",
};

static void what_is_wired_together(void)
{
    static fm_program_t pr;

    for (int a = 0; a < FM_ALGORITHMS; a++) {
        const fm_algorithm_t *alg = &fm_algorithms[a];

        /* the feedback is inside one group, and every group has a carrier */
        CHECK(wired[a][alg->fb_from - 1] == wired[a][alg->fb_to - 1]);
        for (int up = 0; up < 2; up++) {        /* the ratios rise with the number, then fall */
            fm_patch_t p = blank(a + 1);

            for (int k = 0; k < FM_OPS; k++) {
                p.op[k].out = 99;
                p.op[k].coarse = (uint8_t)(up ? k + 1 : FM_OPS - k);
            }
            CHECK(fm_program(&pr, &p, RATE));
            CHECK_EQ(pr.moves, 0x3f);
            for (int k = 0; k < FM_OPS; k++) {
                int least = 0;

                for (int l = 0; l < FM_OPS; l++)
                    if (wired[a][l] == wired[a][k] && ((alg->carriers >> l) & 1) &&
                        (!least || p.op[l].coarse < least))
                        least = p.op[l].coarse;
                CHECK(least != 0);
                if (!about(pr.lead[k], cents_of(least), 0.001)) {
                    CHECK_EQ(a + 1, -1);        /* says which */
                    CHECK(about(pr.lead[k], cents_of(least), 0.001));
                }
            }
        }
    }
}

/* The carrier a group moves with is its lowest one that follows the key
 * and is heard. */
static void the_carrier_it_moves_with(void)
{
    static fm_program_t pr;
    fm_patch_t p = blank(22);           /* 2 on 1; 6 on 3, 4 and 5 */

    for (int k = 0; k < FM_OPS; k++)
        p.op[k].out = 99;
    p.op[0].coarse = 2;
    p.op[1].coarse = 1;                 /* a modulator is lower than its carrier: it is no carrier */
    p.op[2].coarse = 5;
    p.op[3].coarse = 3;
    p.op[4].coarse = 4;
    p.op[5].coarse = 1;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x3f);
    CHECK(about(pr.lead[0], 1200.0, 0.001) && about(pr.lead[1], 1200.0, 0.001));
    for (int k = 2; k < FM_OPS; k++)
        CHECK(about(pr.lead[k], cents_of(3.0), 0.001));

    p.op[3].out = 0;                    /* the lowest is not heard: the next */
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x3f);
    for (int k = 2; k < FM_OPS; k++)
        CHECK(about(pr.lead[k], cents_of(4.0), 0.001));
    p.op[3].out = 1;                    /* however little */
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(about(pr.lead[5], cents_of(3.0), 0.001));
    p.op[3].out = 99;

    p.op[3].fixed = 1;                  /* it is at a frequency of its own: the next, and it stays */
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x3f & ~0x08);
    for (int k = 2; k < FM_OPS; k++)
        if (k != 3)
            CHECK(about(pr.lead[k], cents_of(4.0), 0.001));
    p.op[5].fixed = 1;                  /* a modulator that is: it stays, and the rest move */
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x3f & ~0x28);
    CHECK(about(pr.lead[2], cents_of(4.0), 0.001));
    p.op[5].fixed = 0;

    p.op[2].fixed = p.op[4].fixed = 1;  /* no carrier of the group follows the key: none of it moves */
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x03);
    CHECK(pr.lead[5] == 0.0f && pr.lead[2] == 0.0f);
    p.op[2].fixed = p.op[3].fixed = p.op[4].fixed = 0;
    p.op[2].out = p.op[3].out = p.op[4].out = 0;        /* nor if none of them is heard */
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x03);
    p.op[2].out = p.op[3].out = p.op[4].out = 99;

    /* a ratio is the coarse one and the fine one, and coarse 0 is a half */
    p.op[3].coarse = 1;
    p.op[3].fine = 50;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(about(pr.lead[5], cents_of(1.5), 0.001));
    p.op[4].coarse = 0;
    p.op[4].fine = 99;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(about(pr.lead[5], cents_of(0.995), 0.001));
    p.op[4].fine = 0;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(about(pr.lead[5], -1200.0, 0.001));

    /* and a patch that plays every note higher has its carriers higher by as much */
    p.transpose = 31;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(pr.up == 7.0f);
    CHECK(about(pr.lead[0], 1900.0, 0.001) && about(pr.lead[5], -500.0, 0.001));
    p.transpose = 0;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK(pr.up == -24.0f);
    CHECK(about(pr.lead[0], -1200.0, 0.001) && about(pr.lead[5], -3600.0, 0.001));
}

/* ---------------------------------------------------------------- shifts --- */

static void a_shift_is_cents(void)
{
    static fm_program_t pr;
    static fm_voice_t v;
    fm_patch_t p = blank(1);            /* 2 on 1; 6 on 5 on 4 on 3 */
    float shift[FM_OPS] = { 0.0f, 0.0f, 18.045f, 18.045f, 18.045f, 18.045f };
    float as[FM_OPS], moved[FM_OPS];

    for (int k = 0; k < FM_OPS; k++)
        p.op[k].out = 99;
    p.op[2].coarse = 3;
    p.op[3].coarse = 6;
    p.op[3].detune = 5;                 /* a detune is on top of it */
    p.op[4].coarse = 9;
    p.op[5].fixed = 1;                  /* at 100 Hz, wherever the rest go */
    p.op[5].coarse = 2;
    CHECK(fm_program(&pr, &p, RATE));
    told(&pr, 57.0f, NULL, as);
    CHECK(about(as[2], 660.0 * 4294967296.0 / RATE, 10.0));
    CHECK(as[3] > as[2] * 2.0005f);
    CHECK(about(as[5], 100.0 * 4294967296.0 / RATE, 2.0));

    told(&pr, 57.0f, shift, moved);
    CHECK(moved[0] == as[0] && moved[1] == as[1]);
    for (int k = 2; k < 5; k++)
        CHECK(about(moved[k] / as[k], pow(2.0, 18.045 / 1200.0), 1e-6));
    CHECK(moved[5] == as[5]);

    for (int k = 0; k < FM_OPS; k++)
        shift[k] = -1200.0f;
    told(&pr, 57.0f, shift, moved);
    for (int k = 0; k < 5; k++)
        CHECK(about(moved[k] / as[k], 0.5, 1e-6));
    CHECK(moved[5] == as[5]);

    /* what is wired to no carrier that is heard stays, whatever is said */
    p.op[0].out = 0;
    CHECK(fm_program(&pr, &p, RATE));
    CHECK_EQ(pr.moves, 0x1c);
    told(&pr, 57.0f, NULL, as);
    for (int k = 0; k < FM_OPS; k++)
        shift[k] = 100.0f;
    told(&pr, 57.0f, shift, moved);
    CHECK(moved[0] == as[0] && moved[1] == as[1] && moved[5] == as[5]);
    CHECK(about(moved[2] / as[2], pow(2.0, 1.0 / 12.0), 1e-6));
    CHECK(about(moved[4] / as[4], pow(2.0, 1.0 / 12.0), 1e-6));
    p.op[0].out = 99;
    CHECK(fm_program(&pr, &p, RATE));

    /* none at all is what NULL is, to the last bit of what is played */
    memset(shift, 0, sizeof shift);
    fm_voice_on(&v, &pr, 57.0f, 100.0f, shift);
    sound(&v, &pr, wave, 4800);
    fm_voice_on(&v, &pr, 57.0f, 100.0f, NULL);
    sound(&v, &pr, ref, 4800);
    CHECK(same(wave, ref, 4800));
    CHECK(fabs(wave[1000]) + fabs(wave[1001]) > 0.0);

    /* and it is what is heard: one sine, half a hundred cents up */
    p = blank(32);
    p.op[0].out = 99;
    CHECK(fm_program(&pr, &p, RATE));
    shift[0] = 50.0f;
    fm_voice_on(&v, &pr, 69.0f, 127.0f, shift);
    at = 24000;
    sound(&v, &pr, wave, at);
    CHECK(about(found(above(440.0, 50.0), 0.4), above(440.0, 50.0), 0.01));
    CHECK(loud(above(440.0, 50.0), 0.4) > 0.02);

    /* one that is moved too high for the sample rate is left out, as any is */
    shift[0] = 6000.0f;
    fm_voice_on(&v, &pr, 100.0f, 127.0f, shift);
    CHECK(v.op[0].mute && v.op[0].inc == 0);
    shift[0] = 3000.0f;
    fm_voice_on(&v, &pr, 100.0f, 127.0f, shift);
    CHECK(!v.op[0].mute && v.op[0].inc != 0);
}

/* ------------------------------------------------------- the instrument --- */

/* Six sines side by side are six groups, and each goes to the tuning's
 * nearest pitch. */
static void carriers_go_to_the_tuning(void)
{
    static const int coarse[FM_OPS] = { 1, 2, 3, 4, 5, 7 };
    static const double five[FM_OPS] = { 0.0, 1200.0, 1920.0, 2400.0, 2880.0, 3360.0 };
    fm_patch_t p = sines(coarse);
    tuning_t t;

    CHECK(tuning_equal(&t, 5, 1200.0f));

    fresh(&p);                          /* no tuning: where the patch has them */
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(1.0);
    for (int k = 0; k < FM_OPS; k++) {
        CHECK(about(found(hz(60.0) * coarse[k], 0.5), hz(60.0) * coarse[k], 0.02));
        CHECK(loud(hz(60.0) * coarse[k], 0.5) > ONE / 8.0);
    }

    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(1.0);
    for (int k = 0; k < FM_OPS; k++) {
        double f = above(hz(60.0), five[k]);

        CHECK(about(found(f, 0.5), f, 0.02));
        CHECK(loud(f, 0.5) > ONE / 8.0);
    }
    CHECK(loud(hz(60.0) * 5.0, 0.5) < ONE / 100.0);     /* 94 cents under where it is now */

    /* a note that is elsewhere in the tuning, the same above it */
    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 60.0f + 7.2f, 127.0f);
    run(1.0);
    for (int k = 0; k < FM_OPS; k++) {
        double f = above(hz(60.0), 720.0 + five[k]);

        CHECK(about(found(f, 0.5), f, 0.03));
    }

    /* half of the way */
    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 0.5f));
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(1.0);
    for (int k = 0; k < FM_OPS; k++) {
        double f = above(hz(60.0), 0.5 * (five[k] + cents_of(coarse[k])));

        CHECK(about(found(f, 0.5), f, 0.02));
    }

    /* and a note that sounds stays where it began */
    fresh(&p);
    synth_note_on(&synth, 1, 60.0f, 127.0f);
    run(0.5);
    CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
    run(0.5);
    CHECK(about(found(hz(60.0) * 5.0, 0.4), hz(60.0) * 5.0, 0.02));
}

/* What is wired together goes together, by what its carrier goes: the tone
 * a stack makes is the one it made, somewhere else. */
static void a_stack_stays_whole(void)
{
    static fm_program_t pr;
    fm_patch_t p = blank(5);            /* 2 on 1, 4 on 3, 6 on 5 */
    tuning_t t;
    float as[FM_OPS];
    const fm_op_t *op;
    static const double by[FM_OPS] = {          /* in 5 equal steps: 3 is 18 cents under one, 5 is 94 */
        0.0, 0.0, 1920.0 - 1901.955, 1920.0 - 1901.955, 2880.0 - 2786.314, 2880.0 - 2786.314
    };

    for (int k = 0; k < FM_OPS; k++)
        p.op[k].out = 99;
    p.op[1].coarse = 14;
    p.op[2].coarse = 3;
    p.op[3].coarse = 6;
    p.op[4].coarse = 5;
    p.op[5].coarse = 5;
    p.op[5].detune = -3;
    CHECK(tuning_equal(&t, 5, 1200.0f));
    CHECK(fm_program(&pr, &p, RATE));
    told(&pr, 62.4f, NULL, as);

    fresh(&p);
    CHECK(synth_tuning(&synth, &t, 60.0f, 1.0f));
    synth_note_on(&synth, 1, 62.4f, 100.0f);
    op = synth.voice[0].of.fm.op;
    CHECK(op[0].inc0 == as[0] && op[1].inc0 == as[1]);  /* on the note: where they were */
    for (int k = 2; k < FM_OPS; k++)
        CHECK(about(op[k].inc0 / as[k], pow(2.0, by[k] / 1200.0), 2e-6));
    CHECK(about(op[3].inc0 / op[2].inc0, 2.0, 1e-6));   /* and in the ratios they had */
    CHECK(about(op[5].inc0 / op[4].inc0, as[5] / as[4], 1e-6));
}

/* A patch whose carriers are all on the note is the same in every tuning,
 * to the last bit: most electric pianos are such. The note itself is never
 * moved. */
static void on_the_note_nothing_moves(void)
{
    static const float notes[] = { 60.0f, 62.4f, 61.0f, 43.37f, 97.9f };
    static const float scale[] = { 146.3f, 292.6f, 438.9f, 1901.955f };
    static const struct { int patch; bool stays; } in[] = {
        { 0, true }, { 4, true }, { 3, true },  /* TINE EP, REED, SINE */
        { 2, false },                           /* SINES: six carriers on six multiples */
    };
    tuning_t t[2];

    CHECK(tuning_equal(&t[0], 5, 1200.0f));
    CHECK(tuning_set(&t[1], scale, 4));
    for (size_t i = 0; i < sizeof in / sizeof in[0]; i++)
        for (int which = 0; which < 2; which++) {
            bool stays = true;

            for (size_t n = 0; n < sizeof notes / sizeof notes[0]; n++) {
                CHECK(synth_init(&synth, RATE) && synth_init(&twin, RATE));
                CHECK(synth_patch(&synth, &synth_patches[in[i].patch]));
                CHECK(synth_patch(&twin, &synth_patches[in[i].patch]));
                CHECK(synth_tuning(&synth, &t[which], 60.0f, 1.0f));
                synth_note_on(&synth, 1, notes[n], 100.0f);
                synth_note_on(&twin, 1, notes[n], 100.0f);
                synth_render(&synth, wave, NULL, 9600);
                synth_render(&twin, ref, NULL, 9600);
                CHECK(fabs(ref[5000]) + fabs(ref[5001]) > 0.0);
                if (!same(wave, ref, 9600))
                    stays = false;
            }
            CHECK(stays == in[i].stays);
        }
}

/* A note's place in the tuning is the place of the key that would be asked
 * for to get what the voice plays: the voice plays no note under 0 or
 * above 140, and a patch may play every note higher or lower than asked. */
static void the_note_that_is_played(void)
{
    static const float notes[] = { 200.0f, 700.0f, 1200.0f };
    static const int coarse[FM_OPS] = { 1, 2, 3, 5, 7, 0 };
    static const struct { int transpose; float note, as, not; } in[] = {
        { 24, 60.0f, 60.0f, 62.5f },        /* as it is */
        { 31, 60.0f, 60.0f, 67.0f },        /* played 7 higher, and counted where the key is */
        { 17, 62.5f, 62.5f, 55.5f },        /* 7 lower */
        { 31, -31.0f, -7.0f, 0.0f },        /* note 0 is played, which the key 7 under it would be */
        { 31, -30.0f, -7.0f, -30.0f },
        { 31, 135.0f, 133.0f, 135.0f },     /* note 140 is played */
        { 31, 135.0f, 133.0f, 140.0f },
        { 0, 10.0f, 24.0f, 10.0f },         /* 24 lower: note 0 is played */
        { 17, 3.0f, 7.0f, 3.0f },           /* 7 lower: note 0 */
        { 17, 3.0f, 7.0f, 0.0f },
        { 17, 150.0f, 147.0f, 150.0f },     /* note 140 */
        { 17, 150.0f, 147.0f, 140.0f },
    };
    static fm_program_t pr;
    tuning_t t;

    CHECK(tuning_set(&t, notes, 3));
    for (size_t i = 0; i < sizeof in / sizeof in[0]; i++) {
        fm_patch_t p = sines(coarse);
        float shift[FM_OPS], other[FM_OPS], right[FM_OPS], wrong[FM_OPS];
        const fm_op_t *op;

        p.transpose = (uint8_t)in[i].transpose;
        CHECK(fm_program(&pr, &p, RATE));
        for (int k = 0; k < FM_OPS; k++) {
            shift[k] = tuning_match(&t, (in[i].as - 61.0f) * 100.0f, pr.lead[k], 1.0f) - pr.lead[k];
            other[k] = tuning_match(&t, (in[i].not - 61.0f) * 100.0f, pr.lead[k], 1.0f) - pr.lead[k];
        }
        told(&pr, in[i].note, shift, right);
        told(&pr, in[i].note, other, wrong);
        CHECK(memcmp(right, wrong, sizeof right) != 0);         /* or it would say nothing */

        fresh(&p);
        CHECK(synth_tuning(&synth, &t, 61.0f, 1.0f));
        synth_note_on(&synth, 1, in[i].note, 100.0f);
        op = synth.voice[0].of.fm.op;
        for (int k = 0; k < FM_OPS; k++)
            if (op[k].inc0 != right[k]) {
                CHECK_EQ((long long)i, -1);         /* says which */
                CHECK(op[k].inc0 == right[k]);
            }
    }
}

int main(void)
{
    RUN(what_is_wired_together);
    RUN(the_carrier_it_moves_with);
    RUN(a_shift_is_cents);
    RUN(carriers_go_to_the_tuning);
    RUN(a_stack_stays_whole);
    RUN(on_the_note_nothing_moves);
    RUN(the_note_that_is_played);
    return T_DONE();
}
