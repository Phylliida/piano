/* A voice made of sines.
 *
 * Up to sixteen partials sound together, each a sine with a frequency and a
 * level of its own, and nothing modulates anything. So a partial is where
 * it is put, and it can be put anywhere: on the whole multiples of the
 * note's frequency, where a string or a pipe has them, or on the pitches a
 * tuning has (tuning.h), where the chords of that tuning stop grating. The
 * FM voice (fm.h) cannot do that: all it can move is its operators, and the
 * partials between them fall where the arithmetic of modulation puts them.
 *
 * How bright the tone is, is one number, the tilt: so many dB that a
 * partial loses for each octave it is above the note. A harder strike
 * makes the tilt less, and so does a key that is pressed further down, so
 * the tone opens under the finger. The tilt says nothing of how loud the
 * tone is: whatever it is, the partials have one sine's power together,
 * and the strike and the pressure have a say in the loudness of their own.
 *
 * The note's level falls in a straight line of dB, as a string's does, and
 * a partial falls faster the higher it is, so the tone grows rounder as it
 * dies.
 *
 * Partials that come to be on one pitch, as a tuning of few notes puts
 * them, are one sine with the power of them all.
 *
 * The voice counts in blocks of ADD_BLOCK samples: levels are worked out
 * once a block and go in a straight line between. */
#ifndef PIANO_ADD_H
#define PIANO_ADD_H

#include <stdbool.h>
#include <stdint.h>

#define ADD_PARTIALS    16
#define ADD_BLOCK       32

/* A patch. Levels are in dB and times in seconds, as a person writes them. */
typedef struct {
    char    name[11];
    uint8_t partials;               /* how many there are: 1..ADD_PARTIALS */
    float   ratio[ADD_PARTIALS];    /* a partial's frequency, as so many times the note's:
                                     * 1/16 to 64 */
    float   level[ADD_PARTIALS];    /* dB, -96 to 0: its level beside the others', before the
                                     * tilt. However they are set, the partials have the power
                                     * of one sine together when the key is struck hardest */
    float   tilt;                   /* dB an octave, 0 to 48: what a partial loses for each
                                     * octave it is above the note, struck hardest, not pressed */
    float   vel_tilt;               /* dB an octave, 0 to 48: that much more for the softest strike */
    float   press_tilt;             /* dB an octave, 0 to 48: that much less for a key pressed all
                                     * the way. The tilt is never less than none */
    float   vel_level;              /* dB, 0 to 96: how much quieter the softest strike is */
    float   press_level;            /* dB, 0 to 6: how much louder a key pressed all the way is */
    float   attack;                 /* seconds, 0 to 10: from nothing to all of it */
    float   decay;                  /* dB a second, 0 to 1000: how fast the note falls while its
                                     * key is down */
    float   sustain;                /* dB, -200 to 0: where it stops falling. What has fallen
                                     * 84 dB is over, and is left out */
    float   release;                /* dB a second, 10 to 10000: how fast it falls once the key is up */
    float   damp;                   /* 0 to 2: a partial falls ratio^damp times as fast as the
                                     * note does, and as many times as far. At 1 the second
                                     * partial falls twice as fast. One under the note falls as
                                     * the note does */
    float   key_decay;              /* 0 to 2: a note falls 2^key_decay times as fast for each
                                     * octave it is above middle C, and as much slower below:
                                     * but once its key is up, never slower than 10 dB a second */
    float   noise;                  /* 0..1: share of noise in the attack and decay */
    float   bright_noise;           /* 0..1: how much low end to take out of the noise */
    float   pitch_drop;             /* 0..36 semitones: initial pitch above its tuned note */
    bool    one_shot;               /* the strike decays at its own rate after the key is up */
} add_patch_t;

/* A patch made ready for a sample rate. */
typedef struct {
    add_patch_t patch;
    float   rate;
    float   cents[ADD_PARTIALS];    /* each partial above the note, in cents: for whoever moves
                                     * partials to a tuning */
    float   oct[ADD_PARTIALS];      /* the octaves the tilt counts for it: none under the note */
    float   base[ADD_PARTIALS];     /* its level in doublings */
    uint32_t phase[ADD_PARTIALS];   /* where in its cycle it begins, so that they do not all
                                     * peak together */
    float   weight[ADD_PARTIALS];   /* how many times as fast as the note it falls */
    float   tilt, vel_tilt, press_tilt;     /* doublings an octave */
    float   vel_level, press_level;         /* doublings */
    float   rise;                   /* how much of the attack a block is: 1 is all of it */
    float   decay, release;         /* doublings a block, at middle C */
    float   sustain;                /* doublings */
    float   pitch_k;                /* pitch envelope left after one block */
    float   press_k;                /* how much of the way to a new pressure a block goes */
} add_program_t;

typedef struct {
    uint32_t phase[ADD_PARTIALS];   /* 2^32 is a cycle */
    uint32_t inc[ADD_PARTIALS];     /* 0: too high for the sample rate, and left out */
    uint8_t with[ADD_PARTIALS];     /* the first partial that is on its pitch: itself, but for
                                     * one that is not played because an earlier one has its power */
    float   gain[ADD_PARTIALS];     /* each partial's factor at the end of the last block */
    float   env;                    /* the note's level in doublings: 0 at the top */
    float   rise;                   /* how much of the attack is done: 0..1 */
    float   decay, release;         /* doublings a block, for this note */
    float   tilt;                   /* doublings an octave, for this strike */
    float   level;                  /* doublings, for this strike */
    float   pressure;               /* 0..1, as it is followed */
    float   pressure_to;            /* and as the key has it: whoever plays the voice sets
                                     * this. A key that is up counts as not pressed */
    float   pitch;                  /* how far above the note it still is, in octaves */
    uint32_t noise_seed;
    float   noise_gain, noise_last;
    bool    down;
} add_voice_t;

bool add_patch_ok(const add_patch_t *p);

/* False, and *pr is not touched, if the patch is not one or the rate is
 * not 8000..768000. */
bool add_program(add_program_t *pr, const add_patch_t *p, float rate);

/* A key goes down. `note` is a MIDI note, and need not be a whole one;
 * `velocity` is 0..127. `moved` is NULL, or says for each partial by how
 * many cents it is moved from where the patch puts it. The voice starts
 * from silence: a voice that still sounds is faded out first by whoever
 * owns it. */
void add_voice_on(add_voice_t *v, const add_program_t *pr, float note, float velocity,
                  const float *moved);
void add_voice_off(add_voice_t *v);

/* The next ADD_BLOCK samples, added to out[]. The voice is faded by
 * `fade0` at the block's start and `fade1` at its end: 1 and 1 for a voice
 * that is left alone. */
void add_voice_render(add_voice_t *v, const add_program_t *pr, float *out, float fade0, float fade1);

/* The factor of the loudest partial: 0 when nothing of the voice is heard. */
float add_voice_level(const add_voice_t *v, const add_program_t *pr);

#endif
