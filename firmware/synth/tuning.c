/* Tunings. tuning.h says what this is for.
 *
 * Making a tuning and reading a scale file happen when a tuning is chosen,
 * and count in doubles, which keeps a ratio of two large numbers what it is.
 * tuning_nearest() and tuning_match() are asked for every partial of a note
 * as its key goes down: they count in floats and look a pitch up in a few
 * steps, however many notes the tuning has. */
#include "tuning.h"

#include <math.h>
#include <string.h>

/* `cents` brought into one period: 0 up to, and not, the period. */
static float within(float cents, float period)
{
    double r = (double)cents - floor((double)cents / (double)period) * (double)period;

    return r >= 0.0 && (float)r < period ? (float)r : 0.0f;
}

bool tuning_equal(tuning_t *t, int steps, float period)
{
    if (steps < 1 || steps > TUNING_MAX ||
        !(period >= TUNING_PERIOD_MIN && period <= TUNING_CENTS_MAX))
        return false;
    t->n = steps;
    for (int i = 0; i < steps; i++) {
        t->sorted[i] = (float)((double)period * (double)i / (double)steps);
        t->cents[i] = (float)((double)period * (double)(i + 1) / (double)steps);
    }
    return true;
}

bool tuning_set(tuning_t *t, const float *cents, int n)
{
    float period;

    if (n < 1 || n > TUNING_MAX)
        return false;
    for (int i = 0; i < n; i++)
        if (!(fabsf(cents[i]) <= TUNING_CENTS_MAX))
            return false;                       /* too far off, or not a number */
    period = cents[n - 1];
    if (!(period >= TUNING_PERIOD_MIN))
        return false;

    memmove(t->cents, cents, (size_t)n * sizeof *cents);
    t->n = n;
    /* The pitches within a period: note 0, and every note but the last,
     * which is note 0 again. Each is put where it belongs among those that
     * are there already. */
    t->sorted[0] = 0.0f;
    for (int i = 0; i + 1 < n; i++) {
        float c = within(t->cents[i], period);
        int at = i + 1;

        while (at > 0 && t->sorted[at - 1] > c) {
            t->sorted[at] = t->sorted[at - 1];
            at--;
        }
        t->sorted[at] = c;
    }
    return true;
}

float tuning_cents(const tuning_t *t, int degree)
{
    int q = degree / t->n, r = degree % t->n;

    if (r < 0) {            /* C rounds toward 0; a period is counted downward */
        r += t->n;
        q--;
    }
    return (float)((double)q * (double)t->cents[t->n - 1] +
                   (r ? (double)t->cents[r - 1] : 0.0));
}

float tuning_nearest(const tuning_t *t, float cents)
{
    const float period = t->cents[t->n - 1];
    const float q = floorf(cents / period);
    const float r = cents - q * period;         /* 0 up to the period, give or take the rounding */
    int lo = 0, hi = t->n;                      /* sorted[lo] <= r < sorted[hi], and where the
                                                 * list ends the next period's first note follows */
    float below, above;

    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;

        if (t->sorted[mid] <= r)
            lo = mid;
        else
            hi = mid;
    }
    below = t->sorted[lo];
    above = hi < t->n ? t->sorted[hi] : period;
    return q * period + (r - below <= above - r ? below : above);
}

float tuning_match(const tuning_t *t, float at, float cents, float amount)
{
    float home, to;

    if (!(amount > 0.0f))
        return cents;
    home = tuning_nearest(t, at);
    to = tuning_nearest(t, home + cents) - home;
    return amount >= 1.0f ? to : cents + amount * (to - cents);
}

/* ---- Scala scale files -------------------------------------------------- */

/* The next line of the file, from *at on: where it begins and how long it
 * is, without what ends it (LF, CR LF, or CR). False if there is none. */
static bool next_line(const char *text, size_t len, size_t *at, const char **line, size_t *n)
{
    size_t a = *at, e = a;

    if (a >= len)
        return false;
    while (e < len && text[e] != '\n' && text[e] != '\r')
        e++;
    *line = text + a;
    *n = e - a;
    if (e + 1 < len && text[e] == '\r' && text[e + 1] == '\n')
        e++;
    *at = e < len ? e + 1 : e;
    return true;
}

static bool blank(char c)
{
    return c == ' ' || c == '\t';
}

static bool figure(char c)
{
    return c >= '0' && c <= '9';
}

/* The figures at s[*i]: their number in *v, and how many there were. More
 * of them than a double can hold make it infinite, and whoever asked sees
 * to it that such a number is refused. */
static size_t figures(const char *s, size_t n, size_t *i, double *v)
{
    size_t count = 0;

    *v = 0.0;
    for (; *i < n && figure(s[*i]); (*i)++, count++)
        *v = *v * 10.0 + (double)(s[*i] - '0');
    return count;
}

/* The line that says how many notes there are: a number, with blanks
 * before it, and after it nothing or a blank and whatever. */
static bool count_line(const char *s, size_t n, double *count)
{
    size_t i = 0;

    while (i < n && blank(s[i]))
        i++;
    return figures(s, n, &i, count) > 0 && (i == n || blank(s[i]));
}

/* A note's line: its pitch in cents. With a point in the number it is
 * cents as it stands, and may be below 0. Without one it is a ratio, one
 * whole number over another with nothing but the stroke between them, or
 * one alone; a ratio has no sign and no 0 in it. */
static bool pitch_line(const char *s, size_t n, double *cents)
{
    size_t i = 0, whole;
    bool sign = false, minus = false;
    double a, b = 1.0;

    while (i < n && blank(s[i]))
        i++;
    if (i < n && (s[i] == '-' || s[i] == '+')) {
        sign = true;
        minus = s[i++] == '-';
    }
    whole = figures(s, n, &i, &a);
    if (i < n && s[i] == '.') {
        double f = 0.0, tenth = 1.0;
        size_t part = 0;

        /* eighteen figures after the point are more than a double tells apart */
        for (i++; i < n && figure(s[i]); i++, part++)
            if (part < 18) {
                f = f * 10.0 + (double)(s[i] - '0');
                tenth *= 10.0;
            }
        if (whole + part == 0)
            return false;                       /* a point and nothing to it */
        a += f / tenth;
        *cents = minus ? -a : a;
        return true;
    }
    if (sign)
        return false;
    if (i < n && s[i] == '/') {
        i++;
        if (figures(s, n, &i, &b) == 0)
            return false;
        if (i < n && (s[i] == '/' || s[i] == '.'))
            return false;                       /* 3/2/2, 3/2.5: neither is a ratio */
    } else {
        /* `3 /2` may have been meant as 3/2, and is not taken for 3/1 */
        while (i < n && blank(s[i]))
            i++;
        if (i < n && s[i] == '/')
            return false;
    }
    if (!(a >= 1.0 && b >= 1.0))
        return false;                           /* a 0, or no number at all */
    *cents = 1200.0 * log2(a / b);
    return true;
}

scl_error_t tuning_scl(tuning_t *t, const char *text, size_t len, char *said, size_t size,
                       int *line)
{
    float cents[TUNING_MAX];
    const char *s, *what = "";
    size_t n, at = 0, what_len = 0;
    int stage = 0;              /* what the next line is: 0 what the scale is, 1 how many
                                 * notes, 2 a note */
    int count = 0, got = 0, lineno = 0;
    scl_error_t error = SCL_OK;

    /* a file that an editor has marked as UTF-8 begins with three bytes that are no text */
    if (len >= 3 && !memcmp(text, "\xef\xbb\xbf", 3))
        at = 3;

    while (!error && !(stage == 2 && got == count) && next_line(text, len, &at, &s, &n)) {
        double v;

        lineno++;
        if (n > 0 && s[0] == '!')
            continue;
        if (stage == 0) {
            what = s;
            what_len = n;
            stage = 1;
        } else if (stage == 1) {
            if (!count_line(s, n, &v))
                error = SCL_NO_COUNT;
            else if (v < 1.0)
                error = SCL_NO_NOTES;
            else if (v > (double)TUNING_MAX)
                error = SCL_TOO_MANY;
            count = error ? 0 : (int)v;
            stage = 2;
        } else if (!pitch_line(s, n, &v)) {
            error = SCL_BAD_PITCH;
        } else {
            /* what is too far off for a float to hold is too far off for tuning_set() too */
            cents[got++] = fabs(v) <= 1e30 ? (float)v : 1e30f;
        }
    }
    if (!error && stage < 2) {
        error = SCL_NO_COUNT;
        lineno++;                               /* the line that is not there */
    } else if (!error && got < count) {
        error = SCL_TOO_SHORT;
        lineno++;
    } else if (!error && !tuning_set(t, cents, count)) {
        error = SCL_BAD_NOTES;
    }
    if (line)
        *line = error ? lineno : 0;
    if (error)
        return error;

    if (said && size) {
        size_t k = 0;

        while (what_len && blank(what[0])) {
            what++;
            what_len--;
        }
        while (what_len && blank(what[what_len - 1]))
            what_len--;
        for (; k < what_len && k + 1 < size; k++)
            said[k] = what[k] >= ' ' && what[k] <= '~' ? what[k] : '?';
        said[k] = 0;
    }
    return SCL_OK;
}
