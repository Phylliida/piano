/* add.c: a voice made of sines. add.h says what it is. */
#include "add.h"

#include <math.h>

#include "common.h"

#define DB          (1.0f / 6.0206f)    /* a dB in doublings */
#define ENV_FLOOR   (-16.0f)            /* doublings: no envelope goes lower. It is under QUIET,
                                         * so nothing is heard there */
#define RELEASE_MIN 10.0f               /* dB a second: no note is let go slower */
#define MIDDLE_C    60.0f
#define ONE_PITCH   17                  /* two partials are on one pitch if their frequencies are
                                         * within 2^-17 of each other, which is 0.013 cents: what
                                         * is left of the arithmetic that put them there is a
                                         * twentieth of that, and two that are so near and are
                                         * meant to be two take half a minute to beat once */

static bool within(float x, float lo, float hi)
{
    return x >= lo && x <= hi;          /* false for what is not a number */
}

bool add_patch_ok(const add_patch_t *p)
{
    if (p->partials < 1 || p->partials > ADD_PARTIALS)
        return false;
    for (int k = 0; k < p->partials; k++)
        if (!within(p->ratio[k], 0.0625f, 64.0f) || !within(p->level[k], -96.0f, 0.0f))
            return false;
    return within(p->tilt, 0.0f, 48.0f) && within(p->vel_tilt, 0.0f, 48.0f) &&
           within(p->press_tilt, 0.0f, 48.0f) && within(p->vel_level, 0.0f, 96.0f) &&
           within(p->press_level, 0.0f, 6.0f) && within(p->attack, 0.0f, 10.0f) &&
           within(p->decay, 0.0f, 1000.0f) && within(p->sustain, -200.0f, 0.0f) &&
           within(p->release, RELEASE_MIN, 10000.0f) && within(p->damp, 0.0f, 2.0f) &&
           within(p->key_decay, 0.0f, 2.0f) && within(p->noise, 0.0f, 1.0f) &&
           within(p->bright_noise, 0.0f, 1.0f) && within(p->pitch_drop, 0.0f, 36.0f);
}

bool add_program(add_program_t *pr, const add_patch_t *p, float rate)
{
    if (!add_patch_ok(p) || !(rate >= 8000.0f && rate <= 768000.0f))
        return false;
    synth_tables();

    const float blocks = rate / (float)ADD_BLOCK;       /* in a second */
    const float open = p->tilt > p->press_tilt ? (p->tilt - p->press_tilt) * DB : 0.0f;
    double share[ADD_PARTIALS], all = 0.0;

    pr->patch = *p;
    pr->rate = rate;
    pr->tilt = p->tilt * DB;
    pr->vel_tilt = p->vel_tilt * DB;
    pr->press_tilt = p->press_tilt * DB;
    pr->vel_level = p->vel_level * DB;
    pr->press_level = p->press_level * DB;
    for (int k = 0; k < ADD_PARTIALS; k++) {
        double oct = k < p->partials ? log2((double)p->ratio[k]) : 0.0;

        pr->cents[k] = (float)(1200.0 * oct);
        pr->oct[k] = oct > 0.0 ? (float)oct : 0.0f;
        pr->weight[k] = oct > 0.0 ? (float)exp2((double)p->damp * oct) : 1.0f;
        pr->base[k] = k < p->partials ? p->level[k] * DB : 0.0f;
        share[k] = k < p->partials ? exp2(2.0 * (double)(pr->base[k] - open * pr->oct[k])) : 0.0;
        all += share[k];
    }
    /* Sines that all begin at 0 rise together, and where they are whole
     * multiples of the note they go on doing so once every cycle: sixteen
     * as loud as each other peak three times as high as one sine of their
     * power. So each begins where M. Schroeder's rule has it ("Synthesis
     * of low-peak-factor signals and binary sequences with low
     * autocorrelation", 1970), which keeps them out of step: a partial is
     * behind the one before it by a cycle's share that is the share of the
     * power under it. It is counted for the voice at its brightest, where
     * the peak would be highest. */
    for (int k = 0; k < ADD_PARTIALS; k++) {
        double turns = 0.0;

        for (int l = 0; l < k && k < p->partials; l++)
            turns -= (double)(k - l) * share[l] / all;
        pr->phase[k] = (uint32_t)(int64_t)((turns - floor(turns)) * 4294967296.0);
    }
    pr->rise = p->attack * blocks > 1.0f ? 1.0f / (p->attack * blocks) : 1.0f;
    pr->decay = p->decay * DB / blocks;
    pr->release = p->release * DB / blocks;
    pr->sustain = p->sustain * DB > ENV_FLOOR ? p->sustain * DB : ENV_FLOOR;
    pr->pitch_k = expf(-(float)ADD_BLOCK / (rate * 0.016f));
    pr->press_k = 1.0f - expf(-(float)ADD_BLOCK / (rate * PRESS_TIME));
    return true;
}

void add_voice_on(add_voice_t *v, const add_program_t *pr, float note, float velocity,
                  const float *moved)
{
    const add_patch_t *p = &pr->patch;
    const float least = RELEASE_MIN * DB * (float)ADD_BLOCK / pr->rate;
    const float highest = TOO_HIGH / exp2f(p->pitch_drop * (1.0f / 12.0f));
    float freq, soft, faster;

    if (!(note > 0.0f))
        note = 0.0f;
    if (note > 140.0f)
        note = 140.0f;
    if (!(velocity > 0.0f))
        velocity = 0.0f;
    if (velocity > 127.0f)
        velocity = 127.0f;

    freq = 440.0f * exp2f((note - 69.0f) * (1.0f / 12.0f));
    for (int k = 0; k < ADD_PARTIALS; k++) {
        float inc = 0.0f;

        if (k < p->partials) {
            inc = freq * p->ratio[k] * (4294967296.0f / pr->rate);
            if (moved)
                inc *= exp2f(moved[k] * (1.0f / 1200.0f));
        }
        v->inc[k] = inc < highest ? (uint32_t)inc : 0;     /* 0 too if it is not a number */
        v->phase[k] = pr->phase[k];
        v->gain[k] = 0.0f;

        /* Partials that a tuning has put on one pitch are one sine to the
         * ear, and played as so many they would be as loud a one as their
         * places in the cycle happen to make them: more than their power
         * if they are in step, and nothing at all half a cycle apart, which
         * is where the rule in add_program() puts two that are alone. So
         * only the first on a pitch is played, and add_voice_render() gives
         * it the power of them all. */
        v->with[k] = (uint8_t)k;
        for (int l = 0; l < k && v->inc[k]; l++) {
            const uint32_t a = v->inc[k], b = v->inc[l];

            if (v->with[l] == l && (a > b ? a - b : b - a) <= b >> ONE_PITCH) {
                v->with[k] = (uint8_t)l;
                break;
            }
        }
    }
    soft = 1.0f - velocity * (1.0f / 127.0f);
    v->tilt = pr->tilt + pr->vel_tilt * soft;
    v->level = -pr->vel_level * soft;
    faster = exp2f(p->key_decay * (note - MIDDLE_C) * (1.0f / 12.0f));
    v->decay = pr->decay * faster;
    v->release = pr->release * faster > least ? pr->release * faster : least;
    v->env = 0.0f;
    v->rise = 0.0f;
    v->pressure = v->pressure_to = 0.0f;
    v->pitch = p->pitch_drop * (1.0f / 12.0f);
    v->noise_seed = 1u + (uint32_t)(note * 65536) + (uint32_t)(velocity * 257);
    v->noise_gain = v->noise_last = 0.0f;
    v->down = true;
}

void add_voice_off(add_voice_t *v)
{
    v->down = false;
}

float add_voice_level(const add_voice_t *v, const add_program_t *pr)
{
    float most = v->noise_gain;

    for (int k = 0; k < pr->patch.partials; k++)
        if (v->gain[k] > most)
            most = v->gain[k];
    return most;
}

/* ADD_BLOCK samples of one sine, added to out[], with a level that goes
 * from g0 to g1. */
static void sine_add(uint32_t *at, uint32_t inc, float *out, float g0, float g1)
{
    uint32_t phase = *at;
    const float dg = (g1 - g0) * (1.0f / ADD_BLOCK);
    float g = g0;

    for (int i = 0; i < ADD_BLOCK; i++) {
        out[i] += sin24(phase >> 8) * g;
        phase += inc;
        g += dg;
    }
    *at = phase;
}

/* Broadband noise, with an adjustable share of its first difference for
 * the brighter strikes. It follows the same envelope as the tone. */
static void noise_add(add_voice_t *v, float bright, float *out, float g0, float g1)
{
    float g = g0;
    const float dg = (g1 - g0) * (1.0f / ADD_BLOCK);

    for (int i = 0; i < ADD_BLOCK; i++) {
        v->noise_seed = v->noise_seed * 1664525u + 1013904223u;
        float white = (float)(v->noise_seed >> 8) * (1.0f / 8388608.0f) - 1.0f;
        out[i] += (white - bright * v->noise_last) * g;
        v->noise_last = white;
        g += dg;
    }
}

void add_voice_render(add_voice_t *v, const add_program_t *pr, float *out, float fade0, float fade1)
{
    const int n = pr->patch.partials;
    float shape[ADD_PARTIALS], now[ADD_PARTIALS];
    float tilt, top = -1.0e9f, power = 0.0f, loud = 0.0f;

    /* a key that is up is not pressed, whatever it was last said to be */
    v->pressure += ((v->down ? v->pressure_to : 0.0f) - v->pressure) * pr->press_k;
    v->rise += pr->rise;
    if (v->rise > 1.0f)
        v->rise = 1.0f;
    if (v->down || pr->patch.one_shot) {
        v->env -= v->decay;
        if (v->env < pr->sustain)
            v->env = pr->sustain;
    } else {
        v->env -= v->release;
        if (v->env < ENV_FLOOR)
            v->env = ENV_FLOOR;
    }
    tilt = v->tilt - pr->press_tilt * v->pressure;
    if (tilt < 0.0f)
        tilt = 0.0f;

    /* What the strike and the pressure make of the tone: each partial
     * beside the loudest of them, and then all of them by as much as gives
     * them one sine's power together. So the tilt says how bright the tone
     * is and nothing of how loud, and a note so high that some of its
     * partials are left out is as loud as any. */
    for (int k = 0; k < n; k++) {
        shape[k] = pr->base[k] - tilt * pr->oct[k];
        if (v->inc[k] && shape[k] > top)
            top = shape[k];
    }
    for (int k = 0; k < n; k++) {
        shape[k] = v->inc[k] ? gain_of(shape[k] - top) : 0.0f;
        power += shape[k] * shape[k];
    }
    const float gain = v->rise * gain_of(v->level + pr->press_level * v->pressure);
    if (power > 0.0f)
        loud = gain * (1.0f - pr->patch.noise) / sqrtf(power);
    if (pr->patch.noise > 0.0f) {
        const float was = v->noise_gain;
        v->noise_gain = v->env > QUIET ? gain * pr->patch.noise * pow2(v->env) : 0.0f;
        if (was > 0.0f || v->noise_gain > 0.0f)
            noise_add(v, pr->patch.bright_noise, out,
                      was * fade0 * VOICE_GAIN, v->noise_gain * fade1 * VOICE_GAIN);
    }

    for (int k = 0; k < n; k++) {
        const int first = v->with[k];

        /* And what is left of it. A partial that has fallen to QUIET is
         * over, however loud it was. */
        now[k] = 0.0f;
        if (v->env * pr->weight[k] > QUIET)
            now[k] = loud * shape[k] * pow2(v->env * pr->weight[k]);
        if (first != k) {       /* its power goes to the one that is played on its pitch */
            now[first] = sqrtf(now[first] * now[first] + now[k] * now[k]);
            now[k] = 0.0f;
        }
    }
    const float pitch = v->pitch > 0.0001f ? pow2(v->pitch) : 1.0f;
    v->pitch *= pr->pitch_k;
    for (int k = 0; k < n; k++) {
        const float was = v->gain[k];
        const uint32_t inc = pitch == 1.0f ? v->inc[k] : (uint32_t)(v->inc[k] * pitch);

        v->gain[k] = now[k];
        if (was == 0.0f && now[k] == 0.0f)
            v->phase[k] += inc * ADD_BLOCK;       /* not heard, but it goes on turning */
        else
            sine_add(&v->phase[k], inc, out, was * fade0 * VOICE_GAIN, now[k] * fade1 * VOICE_GAIN);
    }
}
