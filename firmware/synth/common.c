/* The tables of common.h. */
#include "common.h"

#include <math.h>
#include <stdbool.h>

float synth_sine[SINE_N + 1];
float synth_pow2_frac[257];
float synth_pow2_int[24];
static bool tables;

void synth_tables(void)
{
    if (tables)
        return;
    for (int i = 0; i <= SINE_N; i++)
        synth_sine[i] = (float)sin(6.283185307179586 * (double)i / SINE_N);
    synth_sine[SINE_N / 2] = 0.0f;
    synth_sine[SINE_N] = 0.0f;
    for (int i = 0; i <= 256; i++)
        synth_pow2_frac[i] = (float)pow(2.0, (double)i / 256.0);
    for (int i = 0; i < 24; i++)
        synth_pow2_int[i] = ldexpf(1.0f, i - 16);
    tables = true;
}
