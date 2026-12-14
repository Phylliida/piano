/* synthsim: the instrument in synth/ on this PC. It reads a score, one
 * event a line, and writes what the instrument plays as a WAV file
 * (16 bits, two channels).
 *
 *   synthsim [-r rate] [-b voices.syx] out.wav < score
 *   synthsim -p [-c] [-w take.wav] [-r rate] [-b voices.syx]
 *                                          play: what happens comes as it happens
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
 *   0.0   tuning notes 701.955 1200    the notes themselves, each in cents above the
 *                              first: the last of them is the period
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
 * and the file ends when the last note has died away (30 seconds at most).
 *
 * Played (-p), the lines have no time before them: each happens when it
 * comes, on the standard input, and the sound goes out as it is made, on
 * the standard output: 16 bits, two channels, no header, for a program that
 * plays that:
 *
 *   ... | synthsim -p | aplay -q -t raw -f S16_LE -c 2 -r 48000 -
 *   ... | synthsim -p | pw-cat --playback --raw --rate 48000 --channels 2 --format s16 -
 *
 * Whoever reads the sound keeps the time: there is as much of it as is
 * taken. So that what a line begins is heard soon, synthsim makes the pipe
 * to its reader as short as Linux has one, a page: 4096 bytes on most
 * computers, so 1024 frames wait in it, and that and what the reader itself
 * holds is how late the sound is.
 * Where nothing takes the sound at its own rate (> /dev/null), -c keeps the
 * time by the computer's clock. -w writes what was played as a WAV file as
 * well. A line that is wrong is told on the standard error and passed over.
 * It ends when the lines do, at `end` or at a signal: every key goes up and
 * what sounds has a second to die away. If its reader goes first, it ends
 * with exit code 3. */
#define _GNU_SOURCE             /* poll, a clock, signals, and F_SETPIPE_SZ are not C's own */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "synth.h"
#include "syx.h"

#define CHUNK 256
#define LIVE        64          /* -p: frames made between two looks at what has come */
#define LIVE_PIPE   4096        /* -p: bytes that wait in the pipe to the reader at most
                                 * (Linux makes it a whole page) */
#define LIVE_TAIL   1.0         /* -p: seconds that what sounds has to die away at the end */
#define LIVE_LATE   0.1         /* -c: seconds behind the clock that are not caught up */
#define WAV_FRAMES  0x3ffffff0ll    /* what a WAV file's header can count */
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
static double base = 60.0, match;   /* the score's, for synth_tuning() */
static bool ended;                  /* the score said `end` */
static uint8_t bank_file[FILE_MAX];
static fm_patch_t bank[BANK_MAX];
static FILE *out;               /* the WAV file, if there is one */
static bool live;               /* -p: the sound goes to the standard output as it is made */
static bool gone;               /* -p: nobody reads it there any more */
static volatile sig_atomic_t stopped;   /* -p: a signal asked for the end */
static long long frames;        /* made so far */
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

/* -p: bytes to whoever reads the standard output, all of them, so that the
 * reader has what the WAV file has. If nobody reads there any more, `gone`. */
static void send(const unsigned char *data, size_t n)
{
    while (n > 0 && !gone) {
        ssize_t did = write(STDOUT_FILENO, data, n);

        if (did >= 0) {
            data += did;
            n -= (size_t)did;
        } else if (errno == EAGAIN) {
            struct pollfd p = { .fd = STDOUT_FILENO, .events = POLLOUT };

            poll(&p, 1, -1);            /* somebody made the pipe one that does not wait */
        } else if (errno == EPIPE) {
            gone = true;
        } else if (errno != EINTR) {    /* a signal: the end begins when this is out */
            die(strerror(errno), 0);
        }
    }
}

/* Make the next frames, CHUNK at most: for the WAV file if there is one,
 * and for the reader if there is one. */
static void make(int c)
{
    float left[CHUNK], right[CHUNK];
    unsigned char raw[CHUNK * 4];

    synth_render(&synth, left, right, c);
    for (int i = 0; i < c; i++) {
        unsigned l = (unsigned)(int)lrintf(left[i] * 32767.0f) & 65535u;
        unsigned r = (unsigned)(int)lrintf(right[i] * 32767.0f) & 65535u;

        if (fabsf(left[i]) > peak)
            peak = fabsf(left[i]);
        raw[4 * i] = (unsigned char)(l & 255);
        raw[4 * i + 1] = (unsigned char)(l >> 8);
        raw[4 * i + 2] = (unsigned char)(r & 255);
        raw[4 * i + 3] = (unsigned char)(r >> 8);
    }
    frames += c;
    if (out && fwrite(raw, 4, (size_t)c, out) != (size_t)c)
        die("the WAV file cannot be written", 0);
    if (live && !gone)
        send(raw, (size_t)c * 4);
}

static void play(long long n)
{
    while (n > 0) {
        int c = n > CHUNK ? CHUNK : (int)n;

        make(c);
        n -= c;
    }
}

/* Every key goes up, and the sound goes on until the last note has died
 * away, or for so many seconds. */
static void die_away(double rate, double seconds)
{
    long long limit = frames + llround(seconds * rate);

    synth_all_off(&synth);
    while (synth_active(&synth) && frames < limit)
        play(CHUNK);
    play(llround(0.05 * rate));
}

/* The WAV file's header says how long it has become. */
static void finish(double rate)
{
    if (fseek(out, 0, SEEK_SET))
        die("the output must be a file", 0);
    header((unsigned long)rate, (unsigned long)(frames < WAV_FRAMES ? frames : WAV_FRAMES));
    if (fclose(out))
        die(strerror(errno), 0);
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

/* A line of the score, cut where its parts are: the time before it if it
 * has one (`timed`), its word, and what comes after the word. 1, or 0 if
 * there is nothing on the line, or -1 if it is no such line. */
static int cut(char *line, bool timed, double *t, char what[16], const char **rest)
{
    int at = 0;

    line[strcspn(line, "#\n")] = 0;
    if (!line[strspn(line, " \t\r")])
        return 0;
    if (timed ? sscanf(line, "%lf %15s %n", t, what, &at) != 2
              : sscanf(line, "%15s %n", what, &at) != 1)
        return -1;
    *rest = line + at;
    for (size_t end = strlen(line); end > 0 && (line[end - 1] == ' ' || line[end - 1] == '\t' ||
                                                line[end - 1] == '\r'); end--)
        line[end - 1] = 0;
    return 1;
}

#define NOTES_WRONG "tuning notes: 1 to 256 of them, each in cents above the first, and the " \
                    "last of them the period"

/* What a line says happens, now. NULL, or what is wrong with the line. */
static const char *event(const char *what, const char *rest)
{
    double a = 0.0, b = 0.0, c = 100.0;

    if (!strcmp(what, "on")) {
        if (sscanf(rest, "%lf %lf %lf", &a, &b, &c) < 2 || !key(a))
            return "on: a key and a note, and perhaps a velocity";
        synth_note_on(&synth, (uint32_t)a, (float)b, (float)c);
    } else if (!strcmp(what, "deg")) {
        if (sscanf(rest, "%lf %lf %lf", &a, &b, &c) < 2 || !key(a) || b != floor(b) ||
            fabs(b) > 10000.0)
            return "deg: a key and a note of the tuning (a whole number), and perhaps a velocity";
        b = tuned ? (double)tuning_cents(&tuning, (int)b) / 100.0 : b;
        synth_note_on(&synth, (uint32_t)a, (float)(base + b), (float)c);
    } else if (!strcmp(what, "off")) {
        if (sscanf(rest, "%lf", &a) != 1 || !key(a))
            return "off: a key";
        synth_note_off(&synth, (uint32_t)a);
    } else if (!strcmp(what, "press")) {
        if (sscanf(rest, "%lf %lf", &a, &b) != 2 || !key(a))
            return "press: a key and a pressure";
        synth_pressure(&synth, (uint32_t)a, (float)b);
    } else if (!strcmp(what, "patch")) {
        const fm_patch_t *fm;
        const add_patch_t *add;

        if (!patch_named(rest, &fm, &add) ||        /* a name may have spaces in it */
            !(fm ? synth_patch(&synth, fm) : synth_patch_add(&synth, add)))
            return "patch: no such patch (synthsim -l lists them)";
    } else if (!strcmp(what, "volume")) {
        if (sscanf(rest, "%lf", &a) != 1)
            return "volume: a number";
        synth_volume(&synth, (float)a);
    } else if (!strcmp(what, "tuning")) {
        char kind[8] = "";
        int after = 0;

        sscanf(rest, "%7s %n", kind, &after);
        if (!strcmp(kind, "none")) {
            tuned = false;
        } else if (!strcmp(kind, "equal")) {
            tuning_t equal;

            b = 1200.0;
            if (sscanf(rest + after, "%lf %lf", &a, &b) < 1 || !(a >= 1.0 && a <= TUNING_MAX) ||
                a != floor(a) || !tuning_equal(&equal, (int)a, (float)b))
                return "tuning equal: 1 to 256 steps, and perhaps the period in cents";
            tuning = equal;
            tuned = true;
        } else if (!strcmp(kind, "scale") && rest[after]) {
            static tuning_t file;
            const char *wrong = scale(rest + after, &file, NULL, 0);    /* its name may have
                                                                         * spaces in it */
            if (wrong)
                return wrong;
            tuning = file;
            tuned = true;
        } else if (!strcmp(kind, "notes")) {
            static tuning_t set;
            float cents[TUNING_MAX];
            int n = 0;

            for (const char *at = rest + after; *at; at += after) {
                after = 0;
                if (n == TUNING_MAX || sscanf(at, "%lf %n", &a, &after) != 1 || !after)
                    return NOTES_WRONG;
                /* what is too far off for a float to hold is too far off for tuning_set() too */
                cents[n++] = fabs(a) <= 1e30 ? (float)a : 1e30f;
            }
            if (!tuning_set(&set, cents, n))
                return NOTES_WRONG;
            tuning = set;
            tuned = true;
        } else {
            return "tuning: equal and how many steps, notes and their cents, scale and a file, "
                   "or none";
        }
    } else if (!strcmp(what, "base")) {
        if (sscanf(rest, "%lf", &a) != 1 || !(a >= -1000.0 && a <= 1000.0))
            return "base: a note";
        base = a;
    } else if (!strcmp(what, "match")) {
        if (sscanf(rest, "%lf", &a) != 1 || !(a >= 0.0 && a <= 1.0))
            return "match: 0 to 1";
        match = a;
    } else if (!strcmp(what, "alloff")) {
        synth_all_off(&synth);
    } else if (!strcmp(what, "end")) {
        ended = true;
    } else {
        return "on, deg, off, press, patch, volume, tuning, base, match, alloff or end";
    }
    if (!strcmp(what, "tuning") || !strcmp(what, "base") || !strcmp(what, "match"))
        if (!synth_tuning(&synth, tuned ? &tuning : NULL, (float)base, (float)match))
            return "the tuning is not taken";
    return NULL;
}

/* ------------------------------------------------------------------- -p --- */

static void on_signal(int number)
{
    (void)number;
    stopped = 1;
}

static double seconds(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

/* A line that has come: it happens now. */
static void said(char *line, long lineno)
{
    char what[16];
    const char *rest, *wrong;
    double t;

    if (ended || cut(line, false, &t, what, &rest) <= 0)
        return;
    wrong = event(what, rest);
    if (wrong)
        fprintf(stderr, "synthsim: line %ld: %s\n", lineno, wrong);
}

/* -p: the lines as they come and the sound as it is made, until the lines
 * end. `clocked`: the time is the clock's, and not the reader's. */
static void play_live(double rate, bool clocked)
{
    static char held[4400];     /* what has come of a line that is not whole yet */
    size_t have = 0;
    long lineno = 0;
    bool more = true;           /* lines may still come */
    bool skip = false;          /* what comes is the rest of a line that was too long */
    double start = seconds();

    while (more && !ended && !stopped && !gone) {
        struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };
        int wait = 0;

        if (clocked) {
            double early = (double)frames / rate - (seconds() - start);

            if (early > 0.0)
                wait = (int)ceil(early * 1000.0);
            else if (early < -LIVE_LATE)
                start -= early;         /* it stood still for a while: that is not made up */
        }
        if (poll(&p, 1, wait) > 0) {
            ssize_t n = read(STDIN_FILENO, held + have, sizeof held - have);

            if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN))
                more = false;
            for (have += n > 0 ? (size_t)n : 0;;) {
                char *end = memchr(held, '\n', have);
                size_t len = end ? (size_t)(end - held) + 1 : 0;

                if (!end)
                    break;
                *end = 0;
                lineno++;
                if (!skip)
                    said(held, lineno);
                skip = false;
                memmove(held, held + len, have - len);
                have -= len;
            }
            if (have == sizeof held) {          /* all of that, and no end of a line */
                if (!skip)
                    fprintf(stderr, "synthsim: line %ld: the line is longer than is taken\n",
                            lineno + 1);
                skip = true;
                have = 0;
            }
            if (!more && have && !skip) {       /* the last line had no end */
                held[have] = 0;
                said(held, lineno + 1);
            }
            if (wait)
                continue;               /* it is not time for more sound yet */
        }
        if (more)
            make(LIVE);
    }
}

static int usage(void)
{
    fprintf(stderr, "usage: synthsim [-r rate] [-b voices.syx] out.wav < score\n"
                    "       synthsim -p [-c] [-w take.wav] [-r rate] [-b voices.syx]\n"
                    "       synthsim [-b voices.syx] -l\n"
                    "       synthsim [-b voices.syx] -s patch\n"
                    "       synthsim -t scale.scl\n");
    return 2;
}

int main(int argc, char **argv)
{
    double rate = 48000.0, last = 0.0;
    const char *shown = NULL, *told = NULL, *take = NULL;
    char line[4400];            /* a line may name a file, and the name of one may be long */
    long lineno = 0;
    bool list = false, clocked = false;
    int arg = 1;

    patches = synth_patches;
    patch_count = synth_patch_count;
    sines = synth_add_patches;
    sine_count = synth_add_patch_count;
    while (arg < argc && argv[arg][0] == '-') {
        const char *option = argv[arg++];

        if (!strcmp(option, "-l"))
            list = true;
        else if (!strcmp(option, "-p"))
            live = true;
        else if (!strcmp(option, "-c"))
            clocked = true;
        else if (!strcmp(option, "-w") && arg < argc)
            take = argv[arg++];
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
    if ((clocked || take) && !live)
        return usage();
    if (list || shown || told) {
        const fm_patch_t *fm;
        const add_patch_t *add;

        if (arg != argc || !!list + !!shown + !!told != 1 || live)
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
    if (argc != arg + (live ? 0 : 1))
        return usage();
    if (!(rate >= 8000.0 && rate <= 192000.0) || !synth_init(&synth, (float)rate))
        die("the rate must be 8000 to 192000", 0);

    if (live) {
        struct sigaction act = { .sa_handler = on_signal, .sa_flags = (int)SA_RESETHAND };
        struct stat to;

        if (isatty(STDOUT_FILENO))
            die("the sound is samples as they are: for a program that plays them (the top of "
                "tests/synthsim.c), not for a terminal", 0);
        if (fstat(STDOUT_FILENO, &to))
            die(strerror(errno), 0);
        if (!clocked && !S_ISFIFO(to.st_mode) && !S_ISSOCK(to.st_mode))
            die("the sound does not go into a pipe, so nothing there keeps the time: -c keeps it "
                "by the clock", 0);
#ifdef F_SETPIPE_SZ
        if (S_ISFIFO(to.st_mode) && fcntl(STDOUT_FILENO, F_SETPIPE_SZ, LIVE_PIPE) < 0)
            fprintf(stderr, "synthsim: the pipe cannot be made short (%s): the sound is later "
                            "than it need be\n", strerror(errno));
#endif
        if (take) {
            out = fopen(take, "wb");
            if (!out)
                die(strerror(errno), 0);
            header((unsigned long)rate, 0);
        }
        signal(SIGPIPE, SIG_IGN);       /* a reader that goes is an error of write(), no more */
        sigaction(SIGINT, &act, NULL);  /* once: the second one ends it where it stands */
        sigaction(SIGTERM, &act, NULL);
        play_live(rate, clocked);
        die_away(rate, LIVE_TAIL);
        if (out)
            finish(rate);
        fprintf(stderr, "synthsim: %.2f s, peak %.3f%s\n", (double)frames / rate, (double)peak,
                gone ? ": nobody takes the sound any more" : "");
        return gone ? 3 : 0;
    }

    out = fopen(argv[arg], "wb");
    if (!out)
        die(strerror(errno), 0);
    header((unsigned long)rate, 0);

    while (!ended && fgets(line, sizeof line, stdin)) {
        char what[16];
        const char *rest, *wrong;
        double t;
        int got;

        lineno++;
        if (strlen(line) == sizeof line - 1 && line[sizeof line - 2] != '\n')
            die("the line is longer than is taken", lineno);
        got = cut(line, true, &t, what, &rest);
        if (!got)
            continue;                           /* nothing on it */
        if (got < 0)
            die("a time, then what happens", lineno);
        if (!(t >= last) || t > 3600.0)
            die("the times must not go backwards (nor past an hour)", lineno);
        last = t;
        play(llround(t * rate) - frames);
        wrong = event(what, rest);
        if (wrong)
            die(wrong, lineno);
    }
    if (!ended)
        die_away(rate, 30.0);

    finish(rate);
    fprintf(stderr, "synthsim: %.2f s, peak %.3f\n", (double)frames / rate, (double)peak);
    return 0;
}
