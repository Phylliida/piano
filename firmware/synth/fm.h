/* One voice of six-operator FM in the DX7's terms: six sine oscillators,
 * each with an envelope of four rates and four levels, wired to one another
 * by one of 32 algorithms. README.md in this directory says what is here
 * and what is not yet.
 *
 * Nothing in here is the keyboard's: a note is a number (69.0 is 440 Hz, a
 * semitone is 1.0, any fraction is allowed), a velocity is 0..127, and how
 * far down the key is held after that is a pressure, 0..1.
 *
 * Single-precision floats throughout, no memory allocated, no libm in the
 * loop that makes the samples. */
#ifndef PIANO_FM_H
#define PIANO_FM_H

#include <stdbool.h>
#include <stdint.h>

#define FM_OPS      6
#define FM_BLOCK    32      /* samples made at a time; a level changes in a straight line across them */
#define FM_ALGORITHMS 32

/* What one operator is set to. The numbers are the DX7's own, as its panel
 * and its voice files have them, except `press`. */
typedef struct {
    uint8_t rate[4];        /* 0..99: how fast the envelope goes to level[i] */
    uint8_t level[4];       /* 0..99. Key down: to [0], [1], [2] and stay; key up: to [3] */
    uint8_t out;            /* output level, 0..99: 0.75 dB a step from 20 up */
    uint8_t vel;            /* 0..7: how much the velocity changes the level */
    uint8_t rate_scale;     /* 0..7: how much faster the envelope runs up the keyboard */
    uint8_t fixed;          /* 0: its frequency is a ratio of the note's; 1: a frequency in Hz */
    uint8_t coarse;         /* ratio: 0..31, where 0 is a half. Fixed: 1, 10, 100 or 1000 Hz (coarse & 3) */
    uint8_t fine;           /* 0..99. Ratio: coarse * (1 + fine / 100). Fixed: times 10^(fine / 100) */
    int8_t  detune;         /* -7..7 */
    int8_t  press;          /* -99..99, not the DX7's: what full pressure adds to the output
                             * level, in the same steps. On a modulator it makes the note
                             * brighter, on a carrier louder. */
    /* Keyboard level scaling: the output level changes with how far the key
     * is from a break point, counted in threes of keys. As on the DX7 the
     * keys where nothing changes are a few below the break point itself. */
    uint8_t brk;            /* the break point, 0..99: 39 is middle C (note 60), 0 the A
                             * at 27.5 Hz (note 21) */
    uint8_t depth[2];       /* 0..99, how much: [0] below the break point, [1] above it */
    uint8_t curve[2];       /* how, for each side. 0: down, so many dB a key. 1: down, and
                             * steeper the further away. 2: up, steeper the further away.
                             * 3: up, so many dB a key. (-LIN, -EXP, +EXP, +LIN) */
    uint8_t amp_sens;       /* 0..3: how much of what the LFO does to levels this operator
                             * takes: none, a quarter, a half, all of it, counted in dB */
} fm_op_patch_t;

typedef struct {
    char    name[11];
    uint8_t algorithm;      /* 1..32 */
    uint8_t feedback;       /* 0..7 */
    uint8_t key_sync;       /* 1: the oscillators begin every note at phase 0 */
    uint8_t transpose;      /* 0..48 semitones; 24 is none */
    /* The pitch envelope: four rates and four levels as an operator has,
     * but what they move is the pitch of the note. */
    uint8_t pitch_rate[4];  /* 0..99 */
    uint8_t pitch_level[4]; /* 0..99: 50 is the note's own pitch, 0 four octaves under it,
                             * 99 nearly four above. A note begins at [3]: all four at 50
                             * for none. */
    /* The LFO, a slow wave that moves the pitch of every operator (vibrato)
     * and the level of those with an amp_sens (tremolo, or on a modulator a
     * wavering brightness). There is one for all the notes, as on a DX7. */
    uint8_t lfo_speed;      /* 0..99: from a cycle in 16 seconds to 49 cycles a second */
    uint8_t lfo_delay;      /* 0..99: how long after a key goes down it stays away, and then
                             * how slowly it comes. 0: it is always there */
    uint8_t lfo_pitch;      /* 0..99: how far it moves the pitch */
    uint8_t lfo_amp;        /* 0..99: how far it moves the levels */
    uint8_t lfo_sync;       /* 1: every key that goes down begins its cycle anew */
    uint8_t lfo_wave;       /* 0 triangle, 1 saw down, 2 saw up, 3 square, 4 sine, 5 another
                             * level by chance every cycle */
    uint8_t pitch_sens;     /* 0..7: how much of lfo_pitch the pitch takes. 7 with an
                             * lfo_pitch of 99 is an octave either way */
    fm_op_patch_t op[FM_OPS];   /* op[0] is operator 1 */
} fm_patch_t;

/* How an algorithm wires the operators. Bit i of a mask is operator i + 1.
 * A modulator always has a higher number than what it modulates, so the
 * operators can be worked out from 6 down to 1. */
typedef struct {
    uint8_t mods[FM_OPS];   /* the operators whose output is added to this one's phase */
    uint8_t carriers;       /* the operators that are heard */
    uint8_t fb_from;        /* the feedback: from this operator's output (1..6) ... */
    uint8_t fb_to;          /* ... to this one's phase. The same but in algorithms 4 and 6 */
} fm_algorithm_t;

extern const fm_algorithm_t fm_algorithms[FM_ALGORITHMS];

/* A patch made ready for a sample rate: what does not change from note to
 * note is worked out once. */
typedef struct {
    fm_patch_t patch;
    fm_algorithm_t alg;
    float   rate;                   /* samples a second */
    float   fb_gain;                /* 0: no feedback */
    float   out_gain;               /* a carrier at full level, in the output */
    float   eg_level[FM_OPS][4];    /* the envelope's levels, in doublings */
    uint8_t eg_qrate[FM_OPS][4];    /* its rates, 0..63 */
    float   eg_k;                   /* from a rate's number to doublings a block */
    float   press_k;                /* how fast a pressure is followed */
    float   pitch_level[4];         /* the pitch envelope's levels, in octaves */
    float   pitch_step[4];          /* its rates, in octaves a block */
    uint32_t lfo_inc;               /* the LFO's speed: 2^32 is a cycle */
    float   lfo_delay_step;         /* how much of its delay passes in a block */
    float   lfo_fade_step;          /* and how much of it comes in a block after that */
    float   lfo_pitch;              /* how far it moves the pitch, in octaves */
    float   lfo_amp;                /* how far it moves the levels: 1 is down to nothing */
    float   up;                     /* the transpose: how many notes higher than the one that is
                                     * asked for every note is played */
    /* For whoever moves the patch to a tuning (synth.h). Operators that the
     * algorithm wires together make one tone between them, and its partials
     * are where they are because the operators' frequencies are in whole
     * ratios. One operator moved by itself would put every partial of that
     * tone somewhere else, and set the ones that are folded back at 0 Hz
     * beating against the rest. So what is wired together moves as one, by
     * as much as puts one carrier of it on the tuning: the lowest that
     * follows the key and is heard. The partials around that carrier are
     * no nearer the tuning for it: FM cannot do that, and add.h can. */
    float   lead[FM_OPS];           /* for each operator, that carrier: in cents above the note
                                     * that is asked for */
    uint8_t moves;                  /* the operators that can be moved at all: bit i is operator
                                     * i + 1. Not one whose frequency is fixed, and not one that is
                                     * wired to no such carrier */
} fm_program_t;

typedef struct {
    uint32_t phase, inc;    /* 2^32 is a cycle */
    float   inc0;           /* inc at the note's own pitch, before anything bends it */
    float   gain;           /* what the level came to at the end of the last block, as a factor */
    float   level;          /* the envelope, in doublings: 15 is the loudest a patch can ask for */
    float   target;
    float   step;           /* doublings a block */
    float   base;           /* the output level and the velocity, in doublings */
    uint8_t rate_add;       /* rate scaling, for this note */
    uint8_t stage;          /* 0..3: on the way to level[stage]; 4: there, after the key went up */
    bool    rising;
    bool    mute;           /* its frequency is too near half the sample rate, for now */
} fm_op_t;

typedef struct {
    fm_op_t op[FM_OPS];
    float   fb[2];          /* the feedback's last two samples */
    float   pressure;       /* as it is heard: it follows pressure_to */
    float   pressure_to;
    float   pitch;          /* the pitch envelope, in octaves from the note's own pitch */
    float   pitch_to;
    float   pitch_step;     /* octaves a block */
    float   bent[2];        /* how far from their own pitch the operators' inc are now, in
                             * octaves: [0] those that follow the key, [1] the fixed ones */
    uint8_t pitch_stage;    /* as an operator's stage */
    bool    down;           /* the key is */
} fm_voice_t;

/* The LFO: one for all the voices that play a patch. */
typedef struct {
    uint32_t phase;         /* 2^32 is a cycle */
    float   delay;          /* 0..1: at 1 the wait after a key went down is over */
    float   fade;           /* 0 to 255/256: how much of the LFO is there */
    uint8_t random;         /* the number that lfo_wave 5 holds for a cycle */
    float   wave;           /* where the wave is in this block, -1..1 */
    float   pitch;          /* what that does to every operator's pitch, in octaves */
    float   amp[4];         /* and to the level of an operator of each amp_sens, as a factor */
} fm_lfo_t;

/* Fill the tables. Once, before anything else; again does nothing. */
void fm_init(void);

/* Are all the patch's numbers in range? */
bool fm_patch_ok(const fm_patch_t *p);

/* Make a patch ready for `rate` samples a second. False, and *pr is not
 * touched, if the patch is not fm_patch_ok() or the rate is under 8000. */
bool fm_program(fm_program_t *pr, const fm_patch_t *p, float rate);

/* Begin a note on a voice that is silent: a new one (all zeros) or one
 * whose last note has ended. `shift` is NULL, or says for each operator by
 * how many cents it is moved from where the patch puts it: the same for
 * operators that have one pr->lead, or their tone goes out of shape. The
 * operators that pr->moves does not have stay where they are whatever it
 * says. */
void fm_voice_on(fm_voice_t *v, const fm_program_t *pr, float note, float velocity,
                 const float *shift);

/* The key went up: the envelopes go to their last level. */
void fm_voice_off(fm_voice_t *v, const fm_program_t *pr);

/* The LFO as it is before any key has gone down: at the beginning of its
 * cycle and all there. Before anything else is done with it. */
void fm_lfo_reset(fm_lfo_t *l);

/* A key went down, whichever: if the patch has an lfo_delay the LFO goes
 * away and waits, and if it has lfo_sync the cycle begins anew. */
void fm_lfo_on(fm_lfo_t *l, const fm_program_t *pr);

/* The LFO for the next block: once, before the voices are rendered. */
void fm_lfo_step(fm_lfo_t *l, const fm_program_t *pr);

/* Add the voice's next FM_BLOCK samples to out[]. The voice is heard at
 * `fade0` of its loudness at the start of the block and `fade1` at the
 * end (1, 1 but for a voice that is being taken away). */
void fm_voice_render(fm_voice_t *v, const fm_program_t *pr, const fm_lfo_t *lfo, float *out,
                     float fade0, float fade1);

/* How loud the voice is now: its loudest carrier's level as a factor, 0 if
 * it cannot be heard. */
float fm_voice_level(const fm_voice_t *v, const fm_program_t *pr);

/* sin(2 pi p / 2^24), from the table: for the tests. */
float fm_sin24(uint32_t p);

/* 2^x for x from -16 up to 2, and 0 below -14: for the tests. */
float fm_gain(float x);

#endif
