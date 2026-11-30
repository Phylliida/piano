/* The instrument: so many voices, given to the keys as they go down, and
 * the samples that come of them. A patch is of one of two kinds, and the
 * voices are of the kind the patch is: FM (fm.h), or sines added up
 * (add.h).
 *
 * A key is any number the caller likes; it is only compared. Its note is a
 * number where 69.0 is 440 Hz and a semitone is 1.0, so which pitch a key
 * has is the caller's arithmetic and nothing here. What the instrument can
 * be told of a tuning is for the sound: synth_tuning().
 *
 * One thread: no call here may run while another does. What a call changes
 * is heard from the next FM_BLOCK samples on. */
#ifndef PIANO_SYNTH_H
#define PIANO_SYNTH_H

#include "add.h"
#include "fm.h"
#include "tuning.h"

#ifndef SYNTH_VOICES
#define SYNTH_VOICES 16
#endif

typedef struct {
    bool    sines;          /* which of the two it is */
    union {
        fm_program_t fm;
        add_program_t add;
    } of;
} synth_program_t;

typedef struct {
    union {                 /* the one that the patch it began with is of */
        fm_voice_t fm;
        add_voice_t add;
    } of;
    uint32_t key;
    uint32_t born;          /* the count of notes when this one began */
    uint8_t state;
    uint8_t fade;           /* blocks until it is silent, for one that is being taken away */
    bool    fresh;          /* nothing of its note has been made yet */
    bool    up_soon;        /* its key is up already: let go once the note has begun */
    bool    waiting;        /* a note waits for this voice to be silent */
    bool    wait_up;        /* and its key has already gone up again */
    uint32_t wait_key, wait_born;
    float   wait_note, wait_velocity, wait_pressure;
} synth_voice_t;

typedef struct {
    float   rate;
    synth_program_t program;
    synth_program_t next;   /* the patch that waits for the voices to be silent */
    bool    changing;
    fm_lfo_t lfo;           /* an FM patch's LFO: one for all the voices */
    tuning_t tuning;        /* the tuning that partials are moved to */
    float   tuning_at;      /* the note that its note 0 is */
    float   match;          /* how far they are moved: 0 is not at all, 1 all of the way */
    synth_voice_t voice[SYNTH_VOICES];
    float   block[FM_BLOCK];
    int     used;           /* how many of block[] have been given out */
    int     fade_blocks;    /* how long a voice takes to be taken away */
    uint32_t notes;         /* how many have begun */
    float   volume;
} synth_t;

/* The patches that come with it: the FM ones, and the ones of sines. */
extern const fm_patch_t synth_patches[];
extern const int synth_patch_count;
extern const add_patch_t synth_add_patches[];
extern const int synth_add_patch_count;

/* Begin: silence, the first of synth_patches[], a volume of 1. False if
 * the rate is not one fm_program() takes (8000 a second or more). */
bool synth_init(synth_t *s, float sample_rate);

/* Another patch. What is sounding is faded out first, in a few
 * milliseconds; notes that come meanwhile wait and are played with the new
 * patch. False, and nothing changes, if the patch is not fm_patch_ok(), or
 * add_patch_ok() for one of sines. */
bool synth_patch(synth_t *s, const fm_patch_t *p);
bool synth_patch_add(synth_t *s, const add_patch_t *p);

/* The tuning that is played in, so that the sound can be made to fit it.
 * `note0` is the note that the tuning's note 0 is: 60.0 if it begins at
 * middle C. From then on the partials of a note that begins are moved
 * toward the pitches the tuning has above that note, by `amount` of the
 * way: 1 puts them there, and 0, or a tuning of NULL, leaves them where
 * the patch has them. See tuning_match().
 *
 * A patch of sines has every partial moved, so with an amount of 1 all of
 * its sound is on pitches of the tuning. An FM patch cannot have that: its
 * partials come of how its operators stand to one another, and are where
 * they are. What is moved there is each lot of operators that the
 * algorithm wires together, as one, by what puts the lowest carrier of the
 * lot on the tuning (fm.h). So a patch whose carriers are all at the note
 * itself is not changed at all, and one of six carriers side by side is
 * moved as a patch of sines is.
 *
 * Notes that sound already stay as they are. The pitch of a key is not
 * changed by this: that is its note, as ever.
 *
 * The tuning is copied. It must be one that tuning_equal(), tuning_set()
 * or tuning_scl() made. False, and nothing changes, if note0 is not a
 * number or the tuning is plainly not one, whatever the amount. */
bool synth_tuning(synth_t *s, const tuning_t *t, float note0, float amount);

/* 1 is as the patches are balanced: one note at its loudest is about a
 * fifth of what the output holds, and more than fits is rounded off, not
 * cut off. */
void synth_volume(synth_t *s, float volume);

/* A key went down. If every voice is busy one is taken away: the quietest
 * whose key is up, else the oldest. */
void synth_note_on(synth_t *s, uint32_t key, float note, float velocity);

/* The key went up; its note dies away as the patch has it. However soon
 * after the key went down that is, the note's beginning is heard. */
void synth_note_off(synth_t *s, uint32_t key);

/* How far past its note's beginning the key is held down, 0..1. */
void synth_pressure(synth_t *s, uint32_t key, float pressure);

/* Every key up. */
void synth_all_off(synth_t *s);

/* The next `frames` samples, never beyond -1..1. `right` may be NULL; for
 * now it gets what `left` gets. */
void synth_render(synth_t *s, float *left, float *right, int frames);

/* How many voices are busy, and how many of them still have their key down. */
int synth_active(const synth_t *s);
int synth_held(const synth_t *s);

#endif
