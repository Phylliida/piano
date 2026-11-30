/* What every kind of voice is made of: a sine from a table, 2^x from
 * another, and the few numbers that must mean the same to all of them. It
 * is for fm.c and add.c, and for nobody who only uses them. */
#ifndef PIANO_SYNTH_COMMON_H
#define PIANO_SYNTH_COMMON_H

#include <stdint.h>

#define SINE_N      2048
#define QUIET       (-14.0f)        /* under 2^-14 of full, -84 dB, an oscillator is left out */
#define VOICE_GAIN  0.18f           /* one voice at its loudest, where 1 is the most the output holds */
#define PRESS_TIME  0.008f          /* seconds: how fast a pressure is followed */
#define TOO_HIGH    (0.45f * 4294967296.0f)     /* an oscillator whose inc would be this is left out */

extern float synth_sine[SINE_N + 1];
extern float synth_pow2_frac[257];      /* 2^(i / 256) */
extern float synth_pow2_int[24];        /* 2^(i - 16) */

/* Fill the tables. Once is enough, and more often does no harm. */
void synth_tables(void);

/* sin(2 pi p / 2^24). Bits above the 24 are ignored, so a phase and what
 * modulates it can simply be added. */
static inline float sin24(uint32_t p)
{
    uint32_t i = (p >> 13) & (SINE_N - 1);
    float f = (float)(p & 8191u) * (1.0f / 8192.0f);
    float a = synth_sine[i];

    return a + f * (synth_sine[i + 1] - a);
}

/* 2^x for x from -16 to under 8, from the tables: never a millionth out. */
static inline float pow2(float x)
{
    float t = (x + 16.0f) * 256.0f;
    int i = (int)t;
    float f = t - (float)i;
    float a = synth_pow2_frac[i & 255];

    return (a + f * (synth_pow2_frac[(i & 255) + 1] - a)) * synth_pow2_int[i >> 8];
}

/* 2^x, a level in doublings as a factor. Nothing under QUIET, and no more
 * than 2. */
static inline float gain_of(float x)
{
    if (!(x > QUIET))
        return 0.0f;
    return pow2(x > 1.0f ? 1.0f : x);
}

#endif
