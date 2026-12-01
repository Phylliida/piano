/* synthsim: the instrument in synth/ on this PC. It reads a score, one
 * event a line, and writes what the instrument plays as a WAV file
 * (16 bits, two channels).
 *
 *   synthsim [-r rate] [-b voices.syx] out.wav < score
 *   synthsim [-b voices.syx] -l            the patches there are
 *   synthsim [-b voices.syx] -s patch      one patch's numbers
 *   synthsim -t scale.scl                  what a Scala scale file holds
 *
 * The patches are the FM ones that come with the instrument and, numbered
 * on from them, the ones of sines. With -b they are the voices of a DX7
 * voice file (.syx) and no others.
 *
 * A line of the score is a time in seconds from the start, and what
 * happens then; the times may not go backwards:
 *
 *   0.0   patch SWELL          a patch, by name or number
 *   0.0   volume 1.0
 *   0.5   on 7 60.0 100        key 7 down: note 60.0 (69 is 440 Hz, a semitone
 *                              is 1), velocity 100 (0..127; left out, 100)
 *   0.9   press 7 0.6          key 7 is held 0.6 of the way past the note's start
 *   1.5   off 7
 *   2.0   alloff
 *   4.0   end                  stop here
 *
 * A tuning, to count the notes in and to fit the sound to (synth.h):
 *
 *   0.0   tuning equal 5       the octave in 5 equal steps
 *   0.0   tuning equal 13 1901.955     13 equal steps to a period of so many cents
 *   0.0   tuning scale slendro.scl     a Scala scale file (.scl)
 *   0.0   tuning none          none, as at the start
 *   0.0   base 60.0            the note that the tuning's note 0 is: 60 unless said
 *   0.0   match 1.0            how far the sound is moved to the tuning, 0..1: not
 *                              at all unless said
 *   0.5   deg 7 -3 100         key 7 down on note -3 of the tuning (a whole number,
 *                              counted from the base), velocity 100. With no tuning
 *                              the notes are semitones
 *
 * A tuning, a base or a match is for the notes that begin after it: what
 * sounds stays as it is.
 *
 * `#` begins a comment. Without `end` every key goes up after the last line
 * and the file ends when the last note has died away (30 seconds at most). */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "synth.h"
#include "syx.h"

#define CHUNK 256
#define FILE_MAX    (1 << 20)   /* a voice file is no longer than this, */
#define BANK_MAX    4096        /* and this many of its voices are taken */
#define SCALE_MAX   (1 << 18)   /* a scale file is no longer than this */

static synth_t synth;
static const fm_patch_t *patches;   /* the FM ones that come with it, or a file's */
static int patch_count;
static const add_patch_t *sines;    /* the ones of sines, numbered on from those: with a file,
                                     * none */
static int sine_count;
static tuning_t tuning;             /* the score's, while it has one */
static bool tuned;
static uint8_t bank_file[FILE_MAX];
static fm_patch_t bank[BANK_MAX];
static FILE *out;
static long long frames;        /* written so far */
static float peak;

static void die(const char *what, long line)
{
    if (line)
        fprintf(stderr, "synthsim: line %ld: %s\n", line, what);
    else
        fprintf(stderr, "synthsim: %s\n", what);
    exit(1);
}

static void put16(unsigned v)
{
    fputc((int)(v & 255), out);
    fputc((int)(v >> 8 & 255), out);
}

static void put32(unsigned long v)
{
    put16((unsigned)(v & 65535));
    put16((unsigned)(v >> 16 & 65535));
}

static void header(unsigned long rate, unsigned long count)
{
    fputs("RIFF", out);
    put32(36 + count * 4);
    fputs("WAVEfmt ", out);
    put32(16);
    put16(1);                   /* PCM */
    put16(2);
    put32(rate);
    put32(rate * 4);
    put16(4);
    put16(16);
    fputs("data", out);
    put32(count * 4);
}

static void play(long long n)
{
    float left[CHUNK], right[CHUNK];

    while (n > 0) {
        int c = n > CHUNK ? CHUNK : (int)n;

        synth_render(&synth, left, right, c);
        for (int i = 0; i < c; i++) {
            if (fabsf(left[i]) > peak)
                peak = fabsf(left[i]);
            put16((unsigned)(int)lrintf(left[i] * 32767.0f) & 65535u);
            put16((unsigned)(int)lrintf(right[i] * 32767.0f) & 65535u);
        }
        frames += c;
        n -= c;
    }
}

/* A patch by its name or its number: it is of the one kind or the other.
 * False if there is none. */
static bool patch_named(const char *name, const fm_patch_t **fm, const add_patch_t **add)
{
    char *end;
    long n = strtol(name, &end, 10);

    *fm = NULL;
    *add = NULL;
    if (*name && !*end) {
        if (n >= 0 && n < patch_count)
            *fm = &patches[n];
        else if (n >= patch_count && n < patch_count + sine_count)
            *add = &sines[n - patch_count];
        return *fm || *add;
    }
    for (int i = 0; i < patch_count; i++)
        if (!strcmp(name, patches[i].name)) {
            *fm = &patches[i];
            return true;
        }
    for (int i = 0; i < sine_count; i++)
        if (!strcmp(name, sines[i].name)) {
            *add = &sines[i];
            return true;
        }
    return false;
}

/* A Scala scale file into *t, and what it says the scale is into said[].
 * NULL, or what is wrong with it. */
static const char *scale(const char *path, tuning_t *t, char *said, size_t size)
{
    static const char *const why[] = {
        [SCL_OK] = "",
        [SCL_NO_COUNT] = "the line that says how many notes there are is missing, or is no number",
        [SCL_NO_NOTES] = "it has no note but the first",
        [SCL_TOO_MANY] = "it has more notes than are taken (256)",
        [SCL_BAD_PITCH] = "a line that should be a note's pitch is not one",
        [SCL_TOO_SHORT] = "it ends before the last of its notes",
        [SCL_BAD_NOTES] = "its last note is not above its first, or a note is too far off",
    };
    static char text[SCALE_MAX], wrong[512];
    FILE *f = fopen(path, "rb");
    size_t len;
    int line = 0;
    scl_error_t e;

    if (!f) {
        snprintf(wrong, sizeof wrong, "%.300s: %s", path, strerror(errno));
        return wrong;
    }
    len = fread(text, 1, sizeof text, f);
    if (ferror(f) || fgetc(f) != EOF) {
        fclose(f);
        snprintf(wrong, sizeof wrong, "%.300s: it cannot be read, or is longer than a scale file is",
                 path);
        return wrong;
    }
    fclose(f);
    e = tuning_scl(t, text, len, said, size, &line);
    if (e == SCL_OK)
        return NULL;
    snprintf(wrong, sizeof wrong, "%.300s: line %d of it: %s", path, line, why[e]);
    return wrong;
}

/* -t: what a scale file holds. */
static int tell(const char *path)
{
    char said[200] = "";
    const char *wrong = scale(path, &tuning, said, sizeof said);

    if (wrong)
        die(wrong, 0);
    printf("%s\n%d notes to a period of %.3f cents\n", said, tuning.n,
           (double)tuning_cents(&tuning, tuning.n));
    for (int i = 1; i <= tuning.n; i++)
        printf("%4d  %10.3f\n", i, (double)tuning_cents(&tuning, i));
    return 0;
}

/* -b: the voices of a DX7 voice file are the patches. */
static void load(const char *path)
{
    FILE *f = fopen(path, "rb");
    size_t len, at = 0, used;
    bool wrong = false;
    syx_t x;

    if (!f) {
        fprintf(stderr, "synthsim: %s: %s\n", path, strerror(errno));
        exit(1);
    }
    len = fread(bank_file, 1, sizeof bank_file, f);
    if (ferror(f) || fgetc(f) != EOF) {
        fprintf(stderr, "synthsim: %s: it cannot be read, or is longer than a voice file is\n", path);
        exit(1);
    }
    fclose(f);

    patches = bank;
    patch_count = 0;
    sine_count = 0;
    while (at < len && (used = syx_find(&x, bank_file + at, len - at)) != 0) {
        if (x.sum == SYX_SUM_BAD)
            wrong = true;
        for (int n = 0; n < x.voices && patch_count < BANK_MAX; n++)
            if (syx_patch(&x, n, &bank[patch_count]))
                patch_count++;
        at += used;
    }
    if (!patch_count) {
        fprintf(stderr, "synthsim: %s: there are no DX7 voices in it\n", path);
        exit(1);
    }
    if (wrong)
        fprintf(stderr, "synthsim: %s: a checksum in it is wrong; the voices are taken as they are\n",
                path);
}

/* -s: a patch's numbers, as a DX7 would show them. */
static void show(const fm_patch_t *p)
{
    static const char *const waves[6] = {"triangle", "saw down", "saw up", "square", "sine",
                                         "chance"};
    static const char *const curves[4] = {"-lin", "-exp", "+exp", "+lin"};

    printf("%s\n", p->name);
    printf("algorithm %d  feedback %d  key sync %d  transpose %d\n", p->algorithm, p->feedback,
           p->key_sync, p->transpose - 24);
    printf("pitch envelope  rates %d %d %d %d  levels %d %d %d %d\n", p->pitch_rate[0],
           p->pitch_rate[1], p->pitch_rate[2], p->pitch_rate[3], p->pitch_level[0],
           p->pitch_level[1], p->pitch_level[2], p->pitch_level[3]);
    printf("LFO  %s  speed %d  delay %d  sync %d  pitch %d, sensitivity %d  levels %d\n",
           waves[p->lfo_wave], p->lfo_speed, p->lfo_delay, p->lfo_sync, p->lfo_pitch,
           p->pitch_sens, p->lfo_amp);
    printf("op  rates        levels       out  frequency   detune  vel  rate  break  depths"
           "  curves     amp  press\n");
    for (int k = 0; k < FM_OPS; k++) {
        const fm_op_patch_t *o = &p->op[k];
        char frequency[24];

        if (o->fixed)
            snprintf(frequency, sizeof frequency, "%.4g Hz",
                     pow(10.0, (double)(o->coarse & 3) + (double)o->fine / 100.0));
        else
            snprintf(frequency, sizeof frequency, "x %.2f",
                     (o->coarse ? (double)o->coarse : 0.5) * (1.0 + (double)o->fine / 100.0));
        printf("%d   %2d %2d %2d %2d  %2d %2d %2d %2d  %3d  %-10s  %6d  %3d  %4d  %5d  %2d %2d"
               "   %s %s  %3d  %5d\n", k + 1, o->rate[0], o->rate[1], o->rate[2], o->rate[3],
               o->level[0], o->level[1], o->level[2], o->level[3], o->out, frequency, o->detune,
               o->vel, o->rate_scale, o->brk, o->depth[0], o->depth[1], curves[o->curve[0]],
               curves[o->curve[1]], o->amp_sens, o->press);
    }
}

/* -s: the numbers of a patch of sines. */
static void show_sines(const add_patch_t *p)
{
    printf("%s\n", p->name);
    printf("sines: %d partials\n", p->partials);
    printf("tilt %g dB an octave: %g more for the softest strike, %g less for a key pressed down\n",
           (double)p->tilt, (double)p->vel_tilt, (double)p->press_tilt);
    printf("level: %g dB less for the softest strike, %g more for a key pressed down\n",
           (double)p->vel_level, (double)p->press_level);
    printf("attack %g s  decay %g dB/s  sustain %g dB  release %g dB/s  damp %g  key decay %g\n",
           (double)p->attack, (double)p->decay, (double)p->sustain, (double)p->release,
           (double)p->damp, (double)p->key_decay);
    printf("partial   ratio     cents   level\n");
    for (int k = 0; k < p->partials; k++)
        printf("%2d      %7.4f  %8.2f  %6.1f\n", k + 1, (double)p->ratio[k],
               1200.0 * log2((double)p->ratio[k]), (double)p->level[k]);
}

/* A key is a whole number that the instrument takes: what a score has for
 * one may be anything. */
static bool key(double a)
{
    return a >= 0.0 && a <= 4294967295.0 && a == floor(a);
}

static int usage(void)
{
    fprintf(stderr, "usage: synthsim [-r rate] [-b voices.syx] out.wav < score\n"
                    "       synthsim [-b voices.syx] -l\n"
                    "       synthsim [-b voices.syx] -s patch\n"
                    "       synthsim -t scale.scl\n");
    return 2;
}

int main(int argc, char **argv)
{
    double rate = 48000.0, last = 0.0, base = 60.0, match = 0.0;
    const char *shown = NULL, *told = NULL;
    char line[4400];            /* a line may name a file, and the name of one may be long */
    long lineno = 0;
    bool ended = false, list = false;
    int arg = 1;

    patches = synth_patches;
    patch_count = synth_patch_count;
    sines = synth_add_patches;
    sine_count = synth_add_patch_count;
    while (arg < argc && argv[arg][0] == '-') {
        const char *option = argv[arg++];

        if (!strcmp(option, "-l"))
            list = true;
        else if (!strcmp(option, "-r") && arg < argc)
            rate = atof(argv[arg++]);
        else if (!strcmp(option, "-b") && arg < argc)
            load(argv[arg++]);
        else if (!strcmp(option, "-s") && arg < argc)
            shown = argv[arg++];
        else if (!strcmp(option, "-t") && arg < argc)
            told = argv[arg++];
        else
            return usage();
    }
    if (list || shown || told) {
        const fm_patch_t *fm;
        const add_patch_t *add;

        if (arg != argc || !!list + !!shown + !!told != 1)
            return usage();
        if (told)
            return tell(told);
        if (shown && !patch_named(shown, &fm, &add))
            die("no such patch (synthsim -l lists them)", 0);
        if (shown && fm)
            show(fm);
        else if (shown)
            show_sines(add);
        for (int i = 0; list && i < patch_count; i++)
            printf("%d %s\n", i, patches[i].name);
        for (int i = 0; list && i < sine_count; i++)
            printf("%d %s\n", patch_count + i, sines[i].name);
        return 0;
    }
    if (argc != arg + 1)
        return usage();
    if (!(rate >= 8000.0 && rate <= 192000.0) || !synth_init(&synth, (float)rate))
        die("the rate must be 8000 to 192000", 0);
    out = fopen(argv[arg], "wb");
    if (!out)
        die(strerror(errno), 0);
    header((unsigned long)rate, 0);

    while (!ended && fgets(line, sizeof line, stdin)) {
        char what[16];
        const char *rest;
        double t, a = 0.0, b = 0.0, c = 100.0;
        int at = 0;

        lineno++;
        if (strlen(line) == sizeof line - 1 && line[sizeof line - 2] != '\n')
            die("the line is longer than is taken", lineno);
        line[strcspn(line, "#\n")] = 0;
        if (!line[strspn(line, " \t\r")])
            continue;                           /* nothing on it */
        if (sscanf(line, "%lf %15s %n", &t, what, &at) != 2)
            die("a time, then what happens", lineno);
        rest = line + at;                   /* what comes after the word */
        for (size_t end = strlen(line); end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t' ||
                                                    line[end - 1] == '\r'); end--)
            line[end - 1] = 0;
        if (!(t >= last) || t > 3600.0)
            die("the times must not go backwards (nor past an hour)", lineno);
        last = t;
        play(llround(t * rate) - frames);

        if (!strcmp(what, "on")) {
            if (sscanf(rest, "%lf %lf %lf", &a, &b, &c) < 2 || !key(a))
                die("on: a key and a note, and perhaps a velocity", lineno);
            synth_note_on(&synth, (uint32_t)a, (float)b, (float)c);
        } else if (!strcmp(what, "deg")) {
            if (sscanf(rest, "%lf %lf %lf", &a, &b, &c) < 2 || !key(a) || b != floor(b) ||
                fabs(b) > 10000.0)
                die("deg: a key and a note of the tuning (a whole number), and perhaps a velocity",
                    lineno);
            b = tuned ? (double)tuning_cents(&tuning, (int)b) / 100.0 : b;
            synth_note_on(&synth, (uint32_t)a, (float)(base + b), (float)c);
        } else if (!strcmp(what, "off")) {
            if (sscanf(rest, "%lf", &a) != 1 || !key(a))
                die("off: a key", lineno);
            synth_note_off(&synth, (uint32_t)a);
        } else if (!strcmp(what, "press")) {
            if (sscanf(rest, "%lf %lf", &a, &b) != 2 || !key(a))
                die("press: a key and a pressure", lineno);
            synth_pressure(&synth, (uint32_t)a, (float)b);
        } else if (!strcmp(what, "patch")) {
            const fm_patch_t *fm;
            const add_patch_t *add;

            if (!patch_named(rest, &fm, &add) ||        /* a name may have spaces in it */
                !(fm ? synth_patch(&synth, fm) : synth_patch_add(&synth, add)))
                die("patch: no such patch (synthsim -l lists them)", lineno);
        } else if (!strcmp(what, "volume")) {
            if (sscanf(rest, "%lf", &a) != 1)
                die("volume: a number", lineno);
            synth_volume(&synth, (float)a);
        } else if (!strcmp(what, "tuning")) {
            char kind[8] = "";
            int after = 0;

            sscanf(rest, "%7s %n", kind, &after);
            if (!strcmp(kind, "none")) {
                tuned = false;
            } else if (!strcmp(kind, "equal")) {
                b = 1200.0;
                if (sscanf(rest + after, "%lf %lf", &a, &b) < 1 || !(a >= 1.0 && a <= TUNING_MAX) ||
                    a != floor(a) || !tuning_equal(&tuning, (int)a, (float)b))
                    die("tuning equal: 1 to 256 steps, and perhaps the period in cents", lineno);
                tuned = true;
            } else if (!strcmp(kind, "scale") && rest[after]) {
                const char *wrong = scale(rest + after, &tuning, NULL, 0);  /* its name may have
                                                                             * spaces in it */
                if (wrong)
                    die(wrong, lineno);
                tuned = true;
            } else {
                die("tuning: equal and how many steps, scale and a file, or none", lineno);
            }
        } else if (!strcmp(what, "base")) {
            if (sscanf(rest, "%lf", &a) != 1 || !(a >= -1000.0 && a <= 1000.0))
                die("base: a note", lineno);
            base = a;
        } else if (!strcmp(what, "match")) {
            if (sscanf(rest, "%lf", &a) != 1 || !(a >= 0.0 && a <= 1.0))
                die("match: 0 to 1", lineno);
            match = a;
        } else if (!strcmp(what, "alloff")) {
            synth_all_off(&synth);
        } else if (!strcmp(what, "end")) {
            ended = true;
        } else {
            die("on, deg, off, press, patch, volume, tuning, base, match, alloff or end", lineno);
        }
        if (!strcmp(what, "tuning") || !strcmp(what, "base") || !strcmp(what, "match"))
            if (!synth_tuning(&synth, tuned ? &tuning : NULL, (float)base, (float)match))
                die("the tuning is not taken", lineno);
    }
    if (!ended) {
        long long limit = frames + llround(30.0 * rate);

        synth_all_off(&synth);
        while (synth_active(&synth) && frames < limit)
            play(CHUNK);
        play(llround(0.05 * rate));
    }

    if (fseek(out, 0, SEEK_SET))
        die("the output must be a file", 0);
    header((unsigned long)rate, (unsigned long)frames);
    if (fclose(out))
        die(strerror(errno), 0);
    fprintf(stderr, "synthsim: %.2f s, peak %.3f\n", (double)frames / rate, (double)peak);
    return 0;
}
