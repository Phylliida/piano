/* A tuning: the pitches that the notes of a keyboard have. It is a list of
 * notes above a first one, each as so many cents (a hundredth of a semitone
 * of twelve to the octave), and the last of the list is where the list
 * begins again: the period, which in most tunings is an octave. Twelve equal
 * steps are one tuning, and so are five, or thirteen, or seven notes that a
 * gamelan was measured to have.
 *
 * It is here for two things. The one is to say which pitch a note has, so
 * that whoever plays the instrument can count in notes of the tuning. The
 * other is the sound: a tone whose partials stand on pitches of the tuning
 * makes chords in that tuning that do not grate, where the same chord grates
 * with the partials of a string or a pipe (W. Sethares, "Tuning, Timbre,
 * Spectrum, Scale"). tuning_match() is what moves a partial there.
 *
 * A tuning can be read from a Scala scale file (.scl), which is what the
 * collections of thousands of tunings are kept in. A file is not trusted:
 * nothing is read beyond its length, and what is not a scale is refused. */
#ifndef PIANO_TUNING_H
#define PIANO_TUNING_H

#include <stdbool.h>
#include <stddef.h>

#define TUNING_MAX          256     /* the notes in a period, at most */
#define TUNING_PERIOD_MIN   0.01f   /* cents: a period is at least this */
#define TUNING_CENTS_MAX    100000.0f   /* and no note is further than this from the first */

typedef struct {
    int     n;                      /* the notes in a period */
    float   cents[TUNING_MAX];      /* note i + 1 above note 0, in the order they were given:
                                     * they need not go upward. cents[n - 1] is the period */
    float   sorted[TUNING_MAX];     /* the n pitches there are within a period, from 0 upward */
} tuning_t;

/* `steps` equal steps to a period of so many cents: 12 and 1200 is the
 * usual tuning. False, and *t is not touched, if steps is not
 * 1..TUNING_MAX or the period is not TUNING_PERIOD_MIN..TUNING_CENTS_MAX. */
bool tuning_equal(tuning_t *t, int steps, float period);

/* The notes one by one: cents[i] is note i + 1 above note 0, and the last
 * of them is the period. False, and *t is not touched, if n is not
 * 1..TUNING_MAX, a note is further than TUNING_CENTS_MAX from note 0 or
 * not a number, or the period is under TUNING_PERIOD_MIN. */
bool tuning_set(tuning_t *t, const float *cents, int n);

typedef enum {
    SCL_OK,
    SCL_NO_COUNT,       /* the line that says how many notes there are is missing, or does not */
    SCL_NO_NOTES,       /* it says none: there is the first note only, and no period */
    SCL_TOO_MANY,       /* more than TUNING_MAX */
    SCL_BAD_PITCH,      /* a line that should be a note's pitch is not one */
    SCL_TOO_SHORT,      /* the file ends before the last of its notes */
    SCL_BAD_NOTES,      /* the notes are not ones tuning_set() takes: its last is not above
                         * its first, or one is too far off */
} scl_error_t;

/* A Scala scale file, as https://www.huygens-fokker.org/scala/scl_format.html
 * has it: lines that begin with `!` are passed over; of the others the first
 * says what the scale is, the second how many notes it has, and each one
 * after that is a note: cents if the number has a point in it (`701.955`),
 * else a ratio (`3/2`, or `2` for 2/1). What stands after the number on a
 * line is passed over. The first note, 1/1, is not in the file.
 *
 * `text` need not end in a 0. What the scale is said to be is put in
 * said[], cut to fit, if `said` is not NULL. If the file is refused *t and
 * said[] are not touched, and *line (if not NULL) is the line that was
 * wrong, from 1: the one after the file's last if it ended too soon. */
scl_error_t tuning_scl(tuning_t *t, const char *text, size_t len, char *said, size_t size,
                       int *line);

/* Note `degree`, in cents above note 0. Any number, below 0 too: note n is
 * a period above note 0. */
float tuning_cents(const tuning_t *t, int degree);

/* The pitch of the tuning that is nearest to so many cents above note 0;
 * of two that are as near, the lower. */
float tuning_nearest(const tuning_t *t, float cents);

/* A partial that is `ratio` times a note's own frequency, moved toward the
 * tuning: with an amount of 1 it comes to stand on the nearest pitch the
 * tuning has above (or under) that note, with 0 it stays, and between the
 * two it goes that share of the way, counted in cents. A ratio that is not
 * above 0 comes back as it is. */
float tuning_match(const tuning_t *t, float ratio, float amount);

#endif
