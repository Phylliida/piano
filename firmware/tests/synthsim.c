/* synthsim: the instrument in synth/ on this PC. It reads a score, one
 * event a line, and writes what the instrument plays as a WAV file
 * (16 bits, two channels).
 *
 *   synthsim [-r rate] out.wav < score
 *   synthsim -l                        the patches that come with it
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
 * `#` begins a comment. Without `end` every key goes up after the last line
 * and the file ends when the last note has died away (30 seconds at most). */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "synth.h"

#define CHUNK 256

static synth_t synth;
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

static const fm_patch_t *patch_named(const char *name)
{
    char *end;
    long n = strtol(name, &end, 10);

    if (*name && !*end)
        return n >= 0 && n < synth_patch_count ? &synth_patches[n] : NULL;
    for (int i = 0; i < synth_patch_count; i++)
        if (!strcmp(name, synth_patches[i].name))
            return &synth_patches[i];
    return NULL;
}

int main(int argc, char **argv)
{
    double rate = 48000.0, last = 0.0;
    char line[256];
    long lineno = 0;
    bool ended = false;
    int arg = 1;

    if (argc == 2 && !strcmp(argv[1], "-l")) {
        for (int i = 0; i < synth_patch_count; i++)
            printf("%d %s\n", i, synth_patches[i].name);
        return 0;
    }
    if (argc >= 3 && !strcmp(argv[1], "-r")) {
        rate = atof(argv[2]);
        arg = 3;
    }
    if (argc != arg + 1 || argv[arg][0] == '-') {
        fprintf(stderr, "usage: synthsim [-r rate] out.wav < score\n       synthsim -l\n");
        return 2;
    }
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
            if (sscanf(rest, "%lf %lf %lf", &a, &b, &c) < 2 || a < 0)
                die("on: a key and a note, and perhaps a velocity", lineno);
            synth_note_on(&synth, (uint32_t)a, (float)b, (float)c);
        } else if (!strcmp(what, "off")) {
            if (sscanf(rest, "%lf", &a) != 1 || a < 0)
                die("off: a key", lineno);
            synth_note_off(&synth, (uint32_t)a);
        } else if (!strcmp(what, "press")) {
            if (sscanf(rest, "%lf %lf", &a, &b) != 2 || a < 0)
                die("press: a key and a pressure", lineno);
            synth_pressure(&synth, (uint32_t)a, (float)b);
        } else if (!strcmp(what, "patch")) {
            const fm_patch_t *p = patch_named(rest);    /* a name may have spaces in it */

            if (!p || !synth_patch(&synth, p))
                die("patch: no such patch (synthsim -l lists them)", lineno);
        } else if (!strcmp(what, "volume")) {
            if (sscanf(rest, "%lf", &a) != 1)
                die("volume: a number", lineno);
            synth_volume(&synth, (float)a);
        } else if (!strcmp(what, "alloff")) {
            synth_all_off(&synth);
        } else if (!strcmp(what, "end")) {
            ended = true;
        } else {
            die("on, off, press, patch, volume, alloff or end", lineno);
        }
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
