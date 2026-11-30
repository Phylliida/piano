/* From a key on a tile to a MIDI note, from a tuning to a pitch bend, and
 * from a speed to a velocity: DESIGN.md, "Notes". Pure arithmetic on the
 * hub's settings. */
#ifndef PIANO_NOTES_H
#define PIANO_NOTES_H

#include "store.h"

#define NOTES_STEP_MAX      1200    /* lattice steps: -1200..1200 steps of the tuning */
#define NOTES_DIVISIONS_MAX 1200    /* a step of a cent, with a period of an octave */
#define NOTES_PERIOD_MIN    100     /* cents */
#define NOTES_PERIOD_MAX    4800
#define NOTES_TUNE_MAX      100     /* cents, either way */
#define NOTES_MPE_MAX       15      /* member channels: 2 to 16 */
#define NOTES_RANGE_MAX     96      /* semitones: what MPE allows a pitch bend range to be */
#define NOTES_BEND_NONE     8192    /* the pitch bend that bends nothing */

void settings_default(hub_settings_t *s);

/* Are all the values ones the hub can work with? */
bool settings_ok(const hub_settings_t *s);

/* The lattice point of key `key` (5 * column + row) on the tile at (u, v):
 * a = 8u + c, b = 5v + r - floor(a / 2). */
void notes_lattice(int u, int v, uint8_t key, int *a, int *b);

/* How many steps of the tuning the key is above lattice point (0, 0). */
int32_t notes_steps(const hub_settings_t *s, int u, int v, uint8_t key);

/* Its MIDI note where the synth has the tuning: base and so many steps, a
 * note number to a step. -1 if that is outside 0..127. */
int notes_note(const hub_settings_t *s, int u, int v, uint8_t key);

/* Its MIDI note where the hub has the tuning (MPE): `base` is the pitch of
 * lattice point (0, 0) as a note of the usual twelve, `tune` cents sharp,
 * and a step is `period / divisions` cents. The answer is the nearest note
 * of the twelve, with the pitch bend that makes up the rest in *bend: for
 * a channel whose pitch bend range is `pitch_range` semitones either way.
 * -1 if the note is outside 0..127. */
int notes_pitch(const hub_settings_t *s, int u, int v, uint8_t key, uint16_t *bend);

/* The layouts with a name: what a step in a and a step in b are, in steps
 * of the tuning. They are made of the tuning's nearest fifth (3/2), major
 * third (5/4) and octave. */
enum {
    LAYOUT_HARMONIC,    /* a major third, a fifth: (4, 7) of the twelve */
    LAYOUT_JANKO,       /* a diatonic semitone, a whole tone: (1, 2). Bosanquet's, in other tunings */
    LAYOUT_WICKI,       /* a fifth, a whole tone: (7, 2) */
    LAYOUT_FIFTHS,      /* a fifth, an octave: (7, 12) */
    LAYOUTS
};
void notes_layout(const hub_settings_t *s, int which, int16_t *a, int16_t *b);

/* The layout the settings' two steps are, or -1 if it has no name. */
int notes_layout_of(const hub_settings_t *s);

/* MIDI pressure, 0..127, for a key that is `depth` (0..255) down: 0 up to
 * `at_from`, and from there in a straight line to 127 on the floor. */
uint8_t notes_pressure(const hub_settings_t *s, uint8_t depth);

/* MIDI velocity, 1..127, for a speed in hundredths of full travel per
 * second: it follows the logarithm of the speed from `vel1` to `vel127`,
 * bent by `bend`. */
uint8_t notes_velocity(const hub_settings_t *s, uint16_t speed);

/* The velocity half way along that curve, for a note whose speed nobody
 * measured. */
uint8_t notes_velocity_mid(const hub_settings_t *s);

/* log2(x) for x >= 1, as a 16.16 fixed-point number. Here for the tests. */
uint32_t notes_log2(uint32_t x);

#endif
