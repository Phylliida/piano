/* The instrument of synth/ for a browser: built as WebAssembly (the
 * Makefile's sound.wasm), it runs where the page's sound is made, and
 * sound.js beside it is what calls it. So the sound needs nothing between
 * pianotool and the loudspeaker that could come late.
 *
 * What is here is what tests/synthsim.c does with a line of a score, with
 * the line already cut into its numbers: the same checks, the same state
 * (the tuning, the note it begins at, how far the sound is moved to it).
 * One check is more than it has: what is not a number is not taken.
 * Every call but the few that only tell something answers 1 if it was
 * taken and 0 if not, and one that is not taken changes nothing.
 *
 * There is no C library in such a build: include/ has the few lines of
 * math.h and string.h that synth/ needs, and lib.rs says where the
 * functions come from. */
#include <math.h>
#include <stdbool.h>
#include <stdint.h>

#include "synth.h"

/* What sound.js calls by the name alone. */
#define CALLED(name) __attribute__((export_name(#name))) sound_##name

#define MOST 4096                   /* samples in one call of render() */

static synth_t synth;
static tuning_t tuning;
static bool tuned;
static double base_note, match_amount;
static float samples[MOST];
static float notes[TUNING_MAX];     /* a tuning's notes, as sound.js has put them here */

/* The one function of math.h that synth/ calls and Rust's library has not:
 * to the nearest whole number, and of two as near the even one. */
long lrintf(float x)
{
    return (long)__builtin_rintf(x);
}

static bool key(double a)
{
    return a >= 0.0 && a <= 4294967295.0 && a == floor(a);
}

static int retune(void)
{
    return synth_tuning(&synth, tuned ? &tuning : NULL, (float)base_note, (float)match_amount);
}

/* Begin: silence, the first patch, no tuning. The rate is the samples in
 * a second. */
int CALLED(begin)(double rate)
{
    if (!(rate >= 8000.0 && rate <= 192000.0) || !synth_init(&synth, (float)rate))
        return 0;
    tuned = false;
    base_note = 60.0;
    match_amount = 0.0;
    return 1;
}

/* The next `frames` samples are made: they are at where(), and there are
 * never more than most() of them. */
int CALLED(render)(int frames)
{
    if (frames < 0 || frames > MOST)
        return 0;
    synth_render(&synth, samples, NULL, frames);
    return 1;
}

const float *CALLED(where)(void)
{
    return samples;
}

int CALLED(most)(void)
{
    return MOST;
}

int CALLED(on)(double k, double note, double velocity)
{
    if (!key(k) || note != note || velocity != velocity)
        return 0;
    synth_note_on(&synth, (uint32_t)k, (float)note, (float)velocity);
    return 1;
}

int CALLED(off)(double k)
{
    if (!key(k))
        return 0;
    synth_note_off(&synth, (uint32_t)k);
    return 1;
}

int CALLED(press)(double k, double pressure)
{
    if (!key(k) || pressure != pressure)
        return 0;
    synth_pressure(&synth, (uint32_t)k, (float)pressure);
    return 1;
}

int CALLED(alloff)(void)
{
    synth_all_off(&synth);
    return 1;
}

int CALLED(volume)(double v)
{
    if (v != v)
        return 0;
    synth_volume(&synth, (float)v);
    return 1;
}

/* The patches are numbered from 0: the FM ones, then the ones of sines. */
int CALLED(patches)(void)
{
    return synth_patch_count + synth_add_patch_count;
}

/* The name of one, with a 0 after it: or nowhere (0) if there is none. */
const char *CALLED(name)(int n)
{
    if (n >= 0 && n < synth_patch_count)
        return synth_patches[n].name;
    if (n >= synth_patch_count && n < synth_patch_count + synth_add_patch_count)
        return synth_add_patches[n - synth_patch_count].name;
    return NULL;
}

int CALLED(patch)(int n)
{
    if (n >= 0 && n < synth_patch_count)
        return synth_patch(&synth, &synth_patches[n]);
    if (n >= synth_patch_count && n < synth_patch_count + synth_add_patch_count)
        return synth_patch_add(&synth, &synth_add_patches[n - synth_patch_count]);
    return 0;
}

/* The five below end in synth_tuning(), which takes whatever has passed
 * the checks here: a tuning that tuning_equal() or tuning_set() made, and
 * a note and an amount that are numbers. */
int CALLED(tuning_none)(void)
{
    tuned = false;
    return retune();
}

int CALLED(tuning_equal)(double steps, double period)
{
    tuning_t equal;

    if (!(steps >= 1.0 && steps <= TUNING_MAX) || steps != floor(steps) ||
        !tuning_equal(&equal, (int)steps, (float)period))
        return 0;
    tuning = equal;
    tuned = true;
    return retune();
}

/* A tuning's notes one by one: sound.js puts `n` of them where notes(n)
 * says, each in cents above the first and the last of them the period,
 * and then calls tuning_notes(n). Nowhere (0) if that many are not taken. */
float *CALLED(notes)(int n)
{
    return n >= 1 && n <= TUNING_MAX ? notes : NULL;
}

int CALLED(tuning_notes)(int n)
{
    tuning_t set;

    if (!tuning_set(&set, notes, n))
        return 0;
    tuning = set;
    tuned = true;
    return retune();
}

int CALLED(base)(double note)
{
    if (!(note >= -1000.0 && note <= 1000.0))
        return 0;
    base_note = note;
    return retune();
}

int CALLED(match)(double amount)
{
    if (!(amount >= 0.0 && amount <= 1.0))
        return 0;
    match_amount = amount;
    return retune();
}

/* How many voices still sound. */
int CALLED(active)(void)
{
    return synth_active(&synth);
}
