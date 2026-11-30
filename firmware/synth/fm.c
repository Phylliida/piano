/* fm.c: the tables, the envelope, the oscillators and the algorithms.
 *
 * The numbers that make this behave like a DX7 (how an output level becomes
 * a loudness, how fast a rate is, the velocity curve, what an algorithm
 * connects) are the ones the public descriptions of the instrument give.
 * The most thorough of them is Google's music-synthesizer-for-android
 * (https://github.com/google/music-synthesizer-for-android, Copyright 2012
 * Google Inc., Apache License 2.0; the licence is LICENSE-Apache-2.0.txt
 * beside this file). From it are five tables of the DX7's numbers below,
 * as it has them: `low` in scaled_level(), `curve` in vel_level(), the
 * pitch envelope's pitch_levels and pitch_rates, and `sens` in
 * fm_program(). The envelope's arithmetic follows it too, written anew: it
 * works in fixed point, this in floats.
 *
 * Keyboard level scaling, the pitch envelope and the LFO are worked out as
 * the DX7's own program does them, which ajxs's annotated disassembly of
 * that program makes readable
 * (https://github.com/ajxs/yamaha_dx7_rom_disassembly). What is taken from
 * there is how the instrument calculates; none of its text or its tables
 * is here. */
#include <math.h>
#include <stddef.h>

#include "fm.h"

#define SINE_N      2048
#define FM_MOD      33554432.0f     /* 2^25. A phase is added to in 2^-24 cycles, and a modulator
                                     * at full level moves it two cycles either way: an index of 4 pi */
#define EG_FULL     15.0f           /* the level, in doublings, that is a factor of 1 */
#define EG_JUMP     6.703125f       /* a rising envelope starts no lower than this */
#define EG_MIN      0.0625f         /* and none goes lower than this, which is silence */
#define EG_RATE     44100.0f        /* the sample rate the rates' arithmetic is written for */
#define QUIET       (-14.0f)        /* under 2^-14 of full, -84 dB, an operator is left out */
#define VOICE_GAIN  0.18f           /* one voice at its loudest, where 1 is the most the output holds */
#define PRESS_TIME  0.008f          /* seconds: how fast a pressure is followed */
#define LOG2_440    8.78135971f
#define TOO_HIGH    (0.45f * 4294967296.0f)     /* an operator whose inc would be this is left out */
/* The DX7's program moves what changes slowly on a timer: its LFO on
 * every tick, its pitch envelope on every second one. The timer is set to
 * 3140 counts of the processor's clock and set again some 37 counts after
 * it fires; with that clock at 1.1783 MHz (a quarter of 4.713 MHz) that is
 * 371 ticks a second. music-synthesizer-for-android's constants come to
 * 384. */
#define TICK        371.0f

static float sine[SINE_N + 1];
static float pow2_frac[257];        /* 2^(i / 256) */
static float pow2_int[24];          /* 2^(i - 16) */
static bool tables;

void fm_init(void)
{
    if (tables)
        return;
    for (int i = 0; i <= SINE_N; i++)
        sine[i] = (float)sin(6.283185307179586 * (double)i / SINE_N);
    sine[SINE_N / 2] = 0.0f;
    sine[SINE_N] = 0.0f;
    for (int i = 0; i <= 256; i++)
        pow2_frac[i] = (float)pow(2.0, (double)i / 256.0);
    for (int i = 0; i < 24; i++)
        pow2_int[i] = ldexpf(1.0f, i - 16);
    tables = true;
}

/* sin(2 pi p / 2^24). Bits above the 24 are ignored, so a phase and what
 * modulates it can simply be added. */
static inline float sin24(uint32_t p)
{
    uint32_t i = (p >> 13) & (SINE_N - 1);
    float f = (float)(p & 8191u) * (1.0f / 8192.0f);
    float a = sine[i];

    return a + f * (sine[i + 1] - a);
}

float fm_sin24(uint32_t p)
{
    return sin24(p);
}

/* 2^x for x from -16 to under 8, from the tables: never a millionth out. */
static inline float pow2(float x)
{
    float t = (x + 16.0f) * 256.0f;
    int i = (int)t;
    float f = t - (float)i;
    float a = pow2_frac[i & 255];

    return (a + f * (pow2_frac[(i & 255) + 1] - a)) * pow2_int[i >> 8];
}

/* 2^x, a level in doublings as a factor. Nothing under QUIET, and no more
 * than 2. */
static inline float gain_of(float x)
{
    if (!(x > QUIET))
        return 0.0f;
    return pow2(x > 1.0f ? 1.0f : x);
}

float fm_gain(float x)
{
    return gain_of(x);
}

/* -------------------------------------------------------- algorithms --- */

#define O1 0x01
#define O2 0x02
#define O3 0x04
#define O4 0x08
#define O5 0x10
#define O6 0x20

const fm_algorithm_t fm_algorithms[FM_ALGORITHMS] = {
    /*       what modulates operator 1, 2, 3, 4, 5, 6      carriers             feedback */
    /*  1 */ {{O2,       0,  O4,       O5,    O6, 0}, O1|O3,                6, 6},
    /*  2 */ {{O2,       0,  O4,       O5,    O6, 0}, O1|O3,                2, 2},
    /*  3 */ {{O2,       O3, 0,        O5,    O6, 0}, O1|O4,                6, 6},
    /*  4 */ {{O2,       O3, 0,        O5,    O6, 0}, O1|O4,                4, 6},
    /*  5 */ {{O2,       0,  O4,       0,     O6, 0}, O1|O3|O5,             6, 6},
    /*  6 */ {{O2,       0,  O4,       0,     O6, 0}, O1|O3|O5,             5, 6},
    /*  7 */ {{O2,       0,  O4|O5,    0,     O6, 0}, O1|O3,                6, 6},
    /*  8 */ {{O2,       0,  O4|O5,    0,     O6, 0}, O1|O3,                4, 4},
    /*  9 */ {{O2,       0,  O4|O5,    0,     O6, 0}, O1|O3,                2, 2},
    /* 10 */ {{O2,       O3, 0,        O5|O6, 0,  0}, O1|O4,                3, 3},
    /* 11 */ {{O2,       O3, 0,        O5|O6, 0,  0}, O1|O4,                6, 6},
    /* 12 */ {{O2,       0,  O4|O5|O6, 0,     0,  0}, O1|O3,                2, 2},
    /* 13 */ {{O2,       0,  O4|O5|O6, 0,     0,  0}, O1|O3,                6, 6},
    /* 14 */ {{O2,       0,  O4,       O5|O6, 0,  0}, O1|O3,                6, 6},
    /* 15 */ {{O2,       0,  O4,       O5|O6, 0,  0}, O1|O3,                2, 2},
    /* 16 */ {{O2|O3|O5, 0,  O4,       0,     O6, 0}, O1,                   6, 6},
    /* 17 */ {{O2|O3|O5, 0,  O4,       0,     O6, 0}, O1,                   2, 2},
    /* 18 */ {{O2|O3|O4, 0,  0,        O5,    O6, 0}, O1,                   3, 3},
    /* 19 */ {{O2,       O3, 0,        O6,    O6, 0}, O1|O4|O5,             6, 6},
    /* 20 */ {{O3,       O3, 0,        O5|O6, 0,  0}, O1|O2|O4,             3, 3},
    /* 21 */ {{O3,       O3, 0,        O6,    O6, 0}, O1|O2|O4|O5,          3, 3},
    /* 22 */ {{O2,       0,  O6,       O6,    O6, 0}, O1|O3|O4|O5,          6, 6},
    /* 23 */ {{0,        O3, 0,        O6,    O6, 0}, O1|O2|O4|O5,          6, 6},
    /* 24 */ {{0,        0,  O6,       O6,    O6, 0}, O1|O2|O3|O4|O5,       6, 6},
    /* 25 */ {{0,        0,  0,        O6,    O6, 0}, O1|O2|O3|O4|O5,       6, 6},
    /* 26 */ {{0,        O3, 0,        O5|O6, 0,  0}, O1|O2|O4,             6, 6},
    /* 27 */ {{0,        O3, 0,        O5|O6, 0,  0}, O1|O2|O4,             3, 3},
    /* 28 */ {{O2,       0,  O4,       O5,    0,  0}, O1|O3|O6,             5, 5},
    /* 29 */ {{0,        0,  O4,       0,     O6, 0}, O1|O2|O3|O5,          6, 6},
    /* 30 */ {{0,        0,  O4,       O5,    0,  0}, O1|O2|O3|O6,          5, 5},
    /* 31 */ {{0,        0,  0,        0,     O6, 0}, O1|O2|O3|O4|O5,       6, 6},
    /* 32 */ {{0,        0,  0,        0,     0,  0}, O1|O2|O3|O4|O5|O6,    6, 6},
};

/* ------------------------------------------------------------ patches --- */

/* An output level or an envelope's level, 0..99, in steps of 0.75 dB:
 * 0..127. Below 20 the steps are larger; the table is
 * music-synthesizer-for-android's (the top of this file). */
static int scaled_level(int level)
{
    static const uint8_t low[20] = {
        0, 5, 9, 13, 17, 20, 23, 25, 27, 29, 31, 33, 35, 37, 39, 41, 42, 43, 45, 46
    };

    return level >= 20 ? level + 28 : low[level];
}

/* The pitch envelope's numbers, 0..99, as what they stand for: a level in
 * 32nds of an octave from the note's own pitch, and a rate in 4096ths of
 * an octave every second tick. The DX7's tables, as
 * music-synthesizer-for-android has them (the top of this file). */
static const int8_t pitch_levels[100] = {
    -128, -116, -104, -95, -85, -76, -68, -61, -56, -52, -49, -46, -43, -41, -39, -37, -35,
    -33, -32, -31, -30, -29, -28, -27, -26, -25, -24, -23, -22, -21, -20, -19, -18, -17, -16,
    -15, -14, -13, -12, -11, -10, -9, -8, -7, -6, -5, -4, -3, -2, -1, 0, 1, 2, 3, 4, 5, 6, 7,
    8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
    31, 32, 33, 34, 35, 38, 40, 43, 46, 49, 53, 58, 65, 73, 82, 92, 103, 115, 127
};
static const uint8_t pitch_rates[100] = {
    1, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13, 14, 14,
    15, 16, 16, 17, 18, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 30, 31, 33, 34, 36, 37,
    38, 39, 41, 42, 44, 46, 47, 49, 51, 53, 54, 56, 58, 60, 62, 64, 66, 68, 70, 72, 74, 76,
    79, 82, 85, 88, 91, 94, 98, 102, 106, 110, 115, 120, 125, 130, 135, 141, 147, 153, 159,
    165, 171, 178, 185, 193, 202, 211, 232, 243, 254, 255
};

bool fm_patch_ok(const fm_patch_t *p)
{
    if (p->algorithm < 1 || p->algorithm > FM_ALGORITHMS || p->feedback > 7 ||
        p->key_sync > 1 || p->transpose > 48 || p->lfo_speed > 99 || p->lfo_delay > 99 ||
        p->lfo_pitch > 99 || p->lfo_amp > 99 || p->lfo_sync > 1 || p->lfo_wave > 5 ||
        p->pitch_sens > 7)
        return false;
    for (int i = 0; i < 4; i++)
        if (p->pitch_rate[i] > 99 || p->pitch_level[i] > 99)
            return false;
    for (int k = 0; k < FM_OPS; k++) {
        const fm_op_patch_t *o = &p->op[k];

        for (int i = 0; i < 4; i++)
            if (o->rate[i] > 99 || o->level[i] > 99)
                return false;
        if (o->out > 99 || o->vel > 7 || o->rate_scale > 7 || o->fixed > 1 ||
            o->coarse > 31 || o->fine > 99 || o->detune < -7 || o->detune > 7 ||
            o->press < -99 || o->press > 99 || o->brk > 99 ||
            o->depth[0] > 99 || o->depth[1] > 99 || o->curve[0] > 3 || o->curve[1] > 3 ||
            o->amp_sens > 3)
            return false;
    }
    return true;
}

bool fm_program(fm_program_t *pr, const fm_patch_t *p, float rate)
{
    if (!fm_patch_ok(p) || !(rate >= 8000.0f && rate <= 768000.0f))
        return false;
    fm_init();

    int carriers = 0;

    pr->patch = *p;
    pr->alg = fm_algorithms[p->algorithm - 1];
    pr->rate = rate;
    /* The last two samples, each up to the operator's factor, are added;
     * at feedback 7 and a factor of 1 they move the phase a cycle. */
    pr->fb_gain = p->feedback ? (float)(1u << (p->feedback + 16)) : 0.0f;
    for (int k = 0; k < FM_OPS; k++) {
        carriers += (pr->alg.carriers >> k) & 1;
        for (int i = 0; i < 4; i++) {
            /* an envelope's level counts in steps of 1.5 dB, a quarter of a doubling */
            pr->eg_level[k][i] = (float)(scaled_level(p->op[k].level[i]) >> 1) * 0.25f;
            pr->eg_qrate[k][i] = (uint8_t)((p->op[k].rate[i] * 41) >> 6);
        }
    }
    /* as many carriers as there are, a voice is as loud: the DX7 does the same */
    pr->out_gain = VOICE_GAIN / (float)carriers;
    pr->eg_k = EG_RATE / 16777216.0f * (float)FM_BLOCK / rate;
    pr->press_k = 1.0f - expf(-(float)FM_BLOCK / (rate * PRESS_TIME));
    for (int i = 0; i < 4; i++) {
        pr->pitch_level[i] = (float)pitch_levels[p->pitch_level[i]] * (1.0f / 32.0f);
        pr->pitch_step[i] = (float)pitch_rates[p->pitch_rate[i]] * (TICK / 8192.0f)
                          * (float)FM_BLOCK / rate;
    }

    /* The LFO, in the DX7's arithmetic. Its speed is what is added on every
     * tick to a count of which 65536 is a cycle. Its delay is what is
     * added to another such count, and when that one is full the LFO comes
     * in by the top byte of the same number in 256ths, or by one. Depths
     * are in 256ths; `sens` is how much of the pitch's depth each
     * sensitivity lets through. */
    static const uint8_t sens[8] = {0, 10, 20, 33, 55, 92, 153, 255};
    const float ticks = TICK * (float)FM_BLOCK / rate;      /* in a block */
    int a = (p->lfo_speed * 165) >> 6;
    int speed = p->lfo_speed == 0 ? 11 : a < 160 ? a * 11 : a * (((a - 160) >> 2) + 11);
    int d = 99 - p->lfo_delay;
    int wait = (((d & 15) | 16) << 9) >> (7 - (d >> 4));

    pr->lfo_inc = (uint32_t)((float)speed * 65536.0f * ticks);
    pr->lfo_delay_step = (float)wait * (1.0f / 65536.0f) * ticks;
    pr->lfo_fade_step = (float)(wait >> 8 ? wait >> 8 : 1) * (1.0f / 256.0f) * ticks;
    pr->lfo_pitch = (float)(sens[p->pitch_sens] * ((p->lfo_pitch * 165) >> 6)) * (1.0f / 65536.0f);
    pr->lfo_amp = (float)((p->lfo_amp * 165) >> 6) * (1.0f / 256.0f);
    return true;
}

/* ----------------------------------------------------------- envelope --- */

/* The envelope is a level in doublings that goes to a target: down in a
 * straight line (so many dB a second), up faster the further below the top
 * it is. A rate's number is a quarter of a doubling of speed. */
static void eg_stage(fm_op_t *o, const fm_program_t *pr, int k, int stage)
{
    o->stage = (uint8_t)stage;
    if (stage > 3)
        return;

    float t = pr->eg_level[k][stage] + o->base;
    int q = pr->eg_qrate[k][stage] + o->rate_add;

    if (q > 63)
        q = 63;
    o->target = t < EG_MIN ? EG_MIN : t;
    o->rising = o->target > o->level;
    o->step = (float)((4 + (q & 3)) << (2 + (q >> 2))) * pr->eg_k;
}

static void eg_step(fm_op_t *o, const fm_program_t *pr, int k, bool down)
{
    if (o->stage > 3 || (o->stage == 3 && down))
        return;                         /* arrived, or holding while the key is down */
    if (o->rising) {
        if (o->level < EG_JUMP)
            o->level = EG_JUMP;
        o->level += (float)(int)(17.0f - o->level) * o->step;
        if (o->level >= o->target) {
            o->level = o->target;
            eg_stage(o, pr, k, o->stage + 1);
        }
    } else {
        o->level -= o->step;
        if (o->level <= o->target) {
            o->level = o->target;
            eg_stage(o, pr, k, o->stage + 1);
        }
    }
}

/* The pitch envelope is a straight line in octaves from one level to the
 * next: from the last level to the first three while the key is down, and
 * back to the last when it is up. */
static void pitch_stage(fm_voice_t *v, const fm_program_t *pr, int stage)
{
    v->pitch_stage = (uint8_t)stage;
    if (stage > 3)
        return;
    v->pitch_to = pr->pitch_level[stage];
    v->pitch_step = pr->pitch_step[stage];
}

static void pitch_run(fm_voice_t *v, const fm_program_t *pr)
{
    if (v->pitch_stage > 3 || (v->pitch_stage == 3 && v->down))
        return;
    if (v->pitch < v->pitch_to) {
        v->pitch += v->pitch_step;
        if (v->pitch < v->pitch_to)
            return;
    } else {
        v->pitch -= v->pitch_step;
        if (v->pitch > v->pitch_to)
            return;
    }
    v->pitch = v->pitch_to;
    pitch_stage(v, pr, v->pitch_stage + 1);
}

/* ---------------------------------------------------------------- LFO --- */

#define LFO_FULL    (255.0f / 256.0f)   /* the DX7 counts how much of it is there to 255 of 256 */

void fm_lfo_reset(fm_lfo_t *l)
{
    l->phase = 0;
    l->delay = 1.0f;
    l->fade = LFO_FULL;
    l->random = 0;
    l->wave = 0.0f;
    l->pitch = 0.0f;
    l->amp[0] = l->amp[1] = l->amp[2] = l->amp[3] = 1.0f;
}

void fm_lfo_on(fm_lfo_t *l, const fm_program_t *pr)
{
    if (pr->patch.lfo_delay) {
        l->delay = 0.0f;
        l->fade = 0.0f;
    }
    if (pr->patch.lfo_sync)
        l->phase = 0xFFFFFFFFu;         /* the next block begins a cycle */
}

/* A cycle begins where the DX7's count passes from 0x7FFF to 0x8000, which
 * is where a key that goes down puts it if the patch has lfo_sync: the
 * triangle and the falling saw are at their top there, the rising saw and
 * the square at their bottom, and the sine goes down from the middle. */
void fm_lfo_step(fm_lfo_t *l, const fm_program_t *pr)
{
    const uint32_t before = l->phase;
    float x, w, a;

    l->delay += pr->lfo_delay_step;
    if (l->delay >= 1.0f) {
        l->delay = 1.0f;
        l->fade += pr->lfo_fade_step;
        if (l->fade > LFO_FULL)
            l->fade = LFO_FULL;
    }
    l->phase += pr->lfo_inc;
    if (l->phase < before)
        l->random = (uint8_t)(l->random * 179 + 17);
    x = (float)l->phase * (1.0f / 4294967296.0f);
    switch (pr->patch.lfo_wave) {
    case 0:
        w = fabsf(4.0f * x - 2.0f) - 1.0f;
        break;
    case 1:
        w = 1.0f - 2.0f * x;
        break;
    case 2:
        w = 2.0f * x - 1.0f;
        break;
    case 3:
        w = x < 0.5f ? -1.0f : 1.0f;
        break;
    case 4:
        w = -sin24(l->phase >> 8);
        break;
    default:
        w = (float)((int)(l->random ^ 0x80) - 128) * (1.0f / 128.0f);
        break;
    }
    l->wave = w;
    l->pitch = w * l->fade * pr->lfo_pitch;
    /* At the wave's top the levels are what they are without it. Below, an
     * operator that takes all of it has (1 - m)^2 of its level left, where
     * m is how far down the wave is, times how much of the LFO is there,
     * times the depth: in dB that is the DX7's curve. What a lower
     * sensitivity does is the chip's, not its program's, and a guess here:
     * a half and a quarter of that in dB. */
    a = 1.0f - (1.0f - w) * 0.5f * l->fade * pr->lfo_amp;
    l->amp[1] = sqrtf(a);
    l->amp[2] = a;
    l->amp[3] = a * a;
}

/* -------------------------------------------------------------- notes --- */

/* What a velocity does to a level, for a sensitivity of 1, in doublings.
 * The curve is the DX7's, measured: music-synthesizer-for-android's table
 * (the top of this file). 0 is about a velocity of 99. */
static float vel_level(float velocity)
{
    static const uint8_t curve[64] = {
        0, 70, 86, 97, 106, 114, 121, 126, 132, 138, 142, 148, 152, 156, 160, 163,
        166, 170, 173, 174, 178, 181, 184, 186, 189, 190, 194, 196, 198, 200, 202,
        205, 206, 209, 211, 214, 216, 218, 220, 222, 224, 225, 227, 229, 230, 232,
        233, 235, 237, 238, 240, 241, 242, 243, 244, 246, 246, 248, 249, 250, 251,
        252, 253, 254
    };

    if (!(velocity > 0.0f))
        velocity = 0.0f;
    if (velocity > 127.0f)
        velocity = 127.0f;

    float x = velocity * 0.5f;
    int i = (int)x;

    if (i > 62)
        i = 62;

    float f = x - (float)i;

    if (f > 1.0f)
        f = 1.0f;
    return ((float)curve[i] + f * (float)(curve[i + 1] - curve[i]) - 239.0f) * (1.0f / 128.0f);
}

/* Keyboard level scaling: what a key adds to an operator's output level,
 * in that level's steps of 0.75 dB. The keys count in threes. The three
 * where nothing changes lie a little under the break point (they end two
 * to four keys below it), and every three further from them is one more
 * on the curve. The arithmetic is the DX7's (the top of this file); its
 * two curves are formulas here. The straight one is what the DX7 has, but
 * for one place where that is 2 higher; the steepening one is never more
 * than 1 from it. Either way that is at most one step of the level. */
static int key_scaling(const fm_op_patch_t *op, int key)
{
    int three = key < 1 ? 0 : ((key > 127 ? 127 : key) - 1) / 3;
    int d = three + 1 - (op->brk + 19) / 3;
    int side = d > 0;                   /* above the break point */
    int c, s;

    if (!side)
        d = -d;
    if (op->curve[side] == 0 || op->curve[side] == 3)
        c = 8 * d;
    else
        c = d < 10 ? d : (int)(2.09f * exp2f((float)d * 0.25f));
    if (c > 255)
        c = 255;
    s = (c * ((op->depth[side] * 165) >> 6)) >> 8;
    return op->curve[side] >= 2 ? s : -s;
}

void fm_voice_on(fm_voice_t *v, const fm_program_t *pr, float note, float velocity)
{
    const fm_patch_t *p = &pr->patch;

    note += (float)p->transpose - 24.0f;
    if (!(note > 0.0f))
        note = 0.0f;
    if (note > 140.0f)
        note = 140.0f;

    float octave = (note - 69.0f) * (1.0f / 12.0f);
    float freq = 440.0f * exp2f(octave);
    float lf = octave + LOG2_440;
    /* a step of detune, in octaves: more of them at the bottom of the keyboard */
    float detune = 0.0209f * expf(-0.396f * lf) / 7.0f * lf;
    float vel = vel_level(velocity);
    int key = (int)lrintf(note);
    int x = key / 3 - 7;

    x = x < 0 ? 0 : x > 31 ? 31 : x;
    for (int k = 0; k < FM_OPS; k++) {
        const fm_op_patch_t *op = &p->op[k];
        fm_op_t *o = &v->op[k];
        float f;

        if (op->fixed) {
            f = exp2f(((float)(op->coarse & 3) + (float)op->fine * 0.01f) * 3.32192809f);
        } else {
            f = freq * (op->coarse ? (float)op->coarse : 0.5f) * (1.0f + (float)op->fine * 0.01f);
            if (op->detune)
                f *= exp2f(detune * (float)op->detune);
        }
        o->inc0 = f * (4294967296.0f / pr->rate);
        o->mute = !(o->inc0 < TOO_HIGH);
        o->inc = o->mute ? 0 : (uint32_t)o->inc0;
        if (p->key_sync)
            o->phase = 0;

        int out = scaled_level(op->out) + key_scaling(op, key);
        float base = (float)(out < 0 ? 0 : out > 127 ? 127 : out) * 0.125f + (float)op->vel * vel;

        o->base = (base < 0.0f ? 0.0f : base) - 16.625f;
        o->rate_add = (uint8_t)((op->rate_scale * x) >> 3);
        o->level = 0.0f;
        o->gain = 0.0f;
        eg_stage(o, pr, k, 0);
    }
    v->fb[0] = v->fb[1] = 0.0f;
    v->pressure = v->pressure_to = 0.0f;
    v->pitch = pr->pitch_level[3];
    v->bent[0] = v->bent[1] = 0.0f;
    pitch_stage(v, pr, 0);
    v->down = true;
}

void fm_voice_off(fm_voice_t *v, const fm_program_t *pr)
{
    if (!v->down)
        return;
    v->down = false;
    for (int k = 0; k < FM_OPS; k++)
        eg_stage(&v->op[k], pr, k, 3);
    pitch_stage(v, pr, 3);
}

float fm_voice_level(const fm_voice_t *v, const fm_program_t *pr)
{
    float most = 0.0f;

    for (int k = 0; k < FM_OPS; k++)
        if (((pr->alg.carriers >> k) & 1) && v->op[k].gain > most)
            most = v->op[k].gain;
    return most;
}

/* -------------------------------------------------------- oscillators --- */

/* FM_BLOCK samples of one operator: sin(phase + in[]) with a level that
 * goes from g0 to g1. `in` is what modulates it, in 2^-24 cycles, or NULL.
 * A carrier adds to out[], a modulator writes it. */
static void op_add(fm_op_t *o, const float *in, float *out, float g0, float g1)
{
    uint32_t phase = o->phase;
    const uint32_t inc = o->inc;
    const float dg = (g1 - g0) * (1.0f / FM_BLOCK);
    float g = g0;

    if (in) {
        for (int i = 0; i < FM_BLOCK; i++) {
            out[i] += sin24((phase >> 8) + (uint32_t)(int32_t)in[i]) * g;
            phase += inc;
            g += dg;
        }
    } else {
        for (int i = 0; i < FM_BLOCK; i++) {
            out[i] += sin24(phase >> 8) * g;
            phase += inc;
            g += dg;
        }
    }
    o->phase = phase;
}

static void op_set(fm_op_t *o, const float *in, float *out, float g0, float g1)
{
    uint32_t phase = o->phase;
    const uint32_t inc = o->inc;
    const float dg = (g1 - g0) * (1.0f / FM_BLOCK);
    float g = g0;

    if (in) {
        for (int i = 0; i < FM_BLOCK; i++) {
            out[i] = sin24((phase >> 8) + (uint32_t)(int32_t)in[i]) * g;
            phase += inc;
            g += dg;
        }
    } else {
        for (int i = 0; i < FM_BLOCK; i++) {
            out[i] = sin24(phase >> 8) * g;
            phase += inc;
            g += dg;
        }
    }
    o->phase = phase;
}

/* The operators of a feedback loop, `first` down to `last`, a sample at a
 * time: each modulates the next, and the mean of the last one's two latest
 * samples modulates the first. Mostly that is one operator on itself. The
 * last one's samples leave times a factor that goes from s0 to s1: added
 * to out[] if `add`, written if not. ga[] and gb[] are every operator's
 * level at the start and the end of the block. */
static void chain_run(fm_voice_t *v, int first, int last, const float *ga, const float *gb,
                      float fb_gain, float *out, float s0, float s1, bool add)
{
    uint32_t phase[3], inc[3];
    float g[3], dg[3];
    int n = first - last + 1;
    float y1 = v->fb[0], y2 = v->fb[1];
    float scale = s0;
    const float dscale = (s1 - s0) * (1.0f / FM_BLOCK);

    for (int j = 0; j < n; j++) {
        phase[j] = v->op[first - j].phase;
        inc[j] = v->op[first - j].inc;
        g[j] = ga[first - j];
        dg[j] = (gb[first - j] - ga[first - j]) * (1.0f / FM_BLOCK);
    }
    for (int i = 0; i < FM_BLOCK; i++) {
        float s = sin24((phase[0] >> 8) + (uint32_t)(int32_t)((y1 + y2) * fb_gain)) * g[0];

        phase[0] += inc[0];
        g[0] += dg[0];
        for (int j = 1; j < n; j++) {
            s = sin24((phase[j] >> 8) + (uint32_t)(int32_t)(s * FM_MOD)) * g[j];
            phase[j] += inc[j];
            g[j] += dg[j];
        }
        y2 = y1;
        y1 = s;
        out[i] = add ? out[i] + s * scale : s * scale;
        scale += dscale;
    }
    for (int j = 0; j < n; j++)
        v->op[first - j].phase = phase[j];
    v->fb[0] = y1;
    v->fb[1] = y2;
}

void fm_voice_render(fm_voice_t *v, const fm_program_t *pr, const fm_lfo_t *lfo, float *out,
                     float fade0, float fade1)
{
    const fm_algorithm_t *a = &pr->alg;
    float bus[FM_OPS][FM_BLOCK];        /* what each modulator made */
    float sum[FM_BLOCK];
    float g0[FM_OPS], g1[FM_OPS];
    float loudest = 0.0f;               /* of the carriers, in this block */
    unsigned heard = 0;                 /* the modulators whose bus is not silence */
    const float c0 = pr->out_gain * fade0, c1 = pr->out_gain * fade1;
    int fb_to = pr->fb_gain != 0.0f ? a->fb_to - 1 : -1;

    v->pressure += (v->pressure_to - v->pressure) * pr->press_k;
    pitch_run(v, pr);
    /* The LFO moves the pitch of every operator. The pitch envelope moves
     * those that follow the key, not those at a fixed frequency. */
    const float bend[2] = {v->pitch + lfo->pitch, lfo->pitch};

    for (int fixed = 0; fixed < 2; fixed++) {
        if (bend[fixed] == v->bent[fixed])
            continue;

        const float r = pow2(bend[fixed]);

        for (int k = 0; k < FM_OPS; k++) {
            fm_op_t *o = &v->op[k];

            if (pr->patch.op[k].fixed != fixed)
                continue;
            /* One that would come too near half the sample rate keeps its
             * pitch for the block it fades out in. */
            o->mute = !(o->inc0 * r < TOO_HIGH);
            if (!o->mute)
                o->inc = (uint32_t)(o->inc0 * r);
        }
        v->bent[fixed] = bend[fixed];
    }
    for (int k = 0; k < FM_OPS; k++) {
        fm_op_t *o = &v->op[k];

        eg_step(o, pr, k, v->down);
        g0[k] = o->gain;
        g1[k] = o->mute ? 0.0f
              : gain_of(o->level + (float)pr->patch.op[k].press * 0.125f * v->pressure - EG_FULL)
                * lfo->amp[pr->patch.op[k].amp_sens];
        o->gain = g1[k];
        if ((a->carriers >> k) & 1)
            loudest = fmaxf(loudest, fmaxf(g0[k], g1[k]));
    }
    if (loudest == 0.0f) {
        /* nothing of it would be heard: a note held until it has died away */
        for (int k = 0; k < FM_OPS; k++)
            v->op[k].phase += v->op[k].inc * FM_BLOCK;
        v->fb[0] = v->fb[1] = 0.0f;
        return;
    }

    for (int k = FM_OPS - 1; k >= 0; k--) {
        fm_op_t *o = &v->op[k];

        if (k == fb_to) {
            int last = a->fb_from - 1;
            bool carrier = (a->carriers >> last) & 1;

            if (g0[last] == 0.0f && g1[last] == 0.0f) {
                for (int j = last; j <= k; j++)
                    v->op[j].phase += v->op[j].inc * FM_BLOCK;
                v->fb[0] = v->fb[1] = 0.0f;
            } else if (carrier) {
                chain_run(v, k, last, g0, g1, pr->fb_gain, out, c0, c1, true);
            } else {
                chain_run(v, k, last, g0, g1, pr->fb_gain, bus[last], FM_MOD, FM_MOD, false);
                heard |= 1u << last;
            }
            k = last;
            continue;
        }
        if (g0[k] == 0.0f && g1[k] == 0.0f) {
            o->phase += o->inc * FM_BLOCK;
            continue;
        }

        const float *in = NULL;

        for (int j = k + 1; j < FM_OPS; j++) {
            if (!((a->mods[k] & heard) >> j & 1))
                continue;
            if (!in) {
                in = bus[j];
            } else if (in != sum) {
                for (int i = 0; i < FM_BLOCK; i++)
                    sum[i] = in[i] + bus[j][i];
                in = sum;
            } else {
                for (int i = 0; i < FM_BLOCK; i++)
                    sum[i] += bus[j][i];
            }
        }
        if ((a->carriers >> k) & 1) {
            op_add(o, in, out, g0[k] * c0, g1[k] * c1);
        } else {
            op_set(o, in, bus[k], g0[k] * FM_MOD, g1[k] * FM_MOD);
            heard |= 1u << k;
        }
    }
}
