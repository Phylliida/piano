/* synthbench: what the instrument in synth/ costs. Every voice is held
 * down and so many seconds of sound are made; what comes out is the work
 * for one voice's one sample, which is what a chip has to afford 48000
 * times a second for every note that sounds.
 *
 *   synthbench [seconds=20]
 *
 * `make synth-bench` builds it for this PC with -O2 and without the checks
 * the tests are built with, and runs it: the work is then a time.
 * `make synth-bench-arm` builds it for a Cortex-M4F and a Cortex-M7 and
 * runs it in QEMU, where the work is a count of instructions (tests/arm/).
 *
 * The patches are those that come with the instrument, and after the FM
 * ones the most that an FM patch can ask for: all six operators at full
 * level, feedback on, in a few of the algorithms. The patches of sines are
 * played without their dying away, since a partial that has died costs
 * nothing: what is counted is the most they cost. After them come patches
 * of so many sines each, to show what one more sine costs. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "synth.h"

#define RATE    48000
#define CHUNK   256

/* A count that only goes up, and what one of it is called. On the PC it is
 * the processor's time; tests/arm/ has another. */
#ifdef BENCH_CLOCK
unsigned long long BENCH_CLOCK(void);
#define ticks()     BENCH_CLOCK()
#define TICK_NAME   BENCH_TICK_NAME
#define TICK_SCALE  1.0
#else
#include <time.h>
#define ticks()     ((unsigned long long)clock())
#define TICK_NAME   "ns"
#define TICK_SCALE  (1e9 / CLOCKS_PER_SEC)
#endif

static synth_t synth;

/* One of the two is NULL. */
static void run(const fm_patch_t *p, const add_patch_t *sines, const char *name, double seconds)
{
    static float buf[CHUNK];
    long long frames = (long long)(seconds * RATE);
    unsigned long long t0, t1;
    double sum = 0.0, each;

    if (!synth_init(&synth, (float)RATE) ||
        !(p ? synth_patch(&synth, p) : synth_patch_add(&synth, sines))) {
        printf("%-22s is not a patch\n", name);
        return;
    }
    for (uint32_t k = 0; k < SYNTH_VOICES; k++) {
        synth_note_on(&synth, k, 36.0f + 3.0f * (float)k, 100.0f);
        synth_pressure(&synth, k, 0.5f);
    }
    synth_render(&synth, buf, NULL, CHUNK);         /* the notes have begun */

    t0 = ticks();
    for (long long done = 0; done < frames; done += CHUNK) {
        synth_render(&synth, buf, NULL, CHUNK);
        sum += (double)buf[0] * buf[0] + (double)buf[CHUNK - 1] * buf[CHUNK - 1];
    }
    t1 = ticks();

    each = (double)(t1 - t0) * TICK_SCALE / ((double)frames * SYNTH_VOICES);
    printf("%-22s %8.1f %s for a voice's sample   (%d voices sounding, %.3g)\n",
           name, each, TICK_NAME, synth_active(&synth), sum);
}

int main(int argc, char **argv)
{
    static const int algorithms[] = {1, 4, 5, 6, 16, 32};
    static const int sines[] = {1, 4, 8, 12, 16};
    double seconds = argc > 1 ? atof(argv[1]) : 20.0;

    if (!(seconds > 0.0 && seconds <= 3600.0))
        seconds = 20.0;
    printf("%d voices, %d samples a second, %.3g seconds of each\n", SYNTH_VOICES, RATE, seconds);
    for (int n = 0; n < synth_patch_count; n++)
        run(&synth_patches[n], NULL, synth_patches[n].name, seconds);

    for (unsigned a = 0; a < sizeof algorithms / sizeof algorithms[0]; a++) {
        fm_patch_t p = synth_patches[0];
        char name[32];

        p.algorithm = (uint8_t)algorithms[a];
        p.feedback = 7;
        for (int k = 0; k < FM_OPS; k++) {
            fm_op_patch_t *o = &p.op[k];

            for (int i = 0; i < 4; i++) {
                o->rate[i] = 60;
                o->level[i] = i < 3 ? 99 : 0;
            }
            o->out = 99;
            o->coarse = (uint8_t)(k + 1);
            o->press = 10;
        }
        snprintf(name, sizeof name, "all six, algorithm %d", algorithms[a]);
        run(&p, NULL, name, seconds);
    }

    for (int n = 0; n < synth_add_patch_count; n++) {
        add_patch_t p = synth_add_patches[n];

        p.decay = 0.0f;
        run(NULL, &p, p.name, seconds);
    }
    for (unsigned a = 0; a < sizeof sines / sizeof sines[0]; a++) {
        add_patch_t p = synth_add_patches[0];
        char name[32];

        p.partials = (uint8_t)sines[a];
        p.decay = 0.0f;
        snprintf(name, sizeof name, "%d sine%s", sines[a], sines[a] > 1 ? "s" : "");
        run(NULL, &p, name, seconds);
    }
    return 0;
}
