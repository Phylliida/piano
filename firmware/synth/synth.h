/* The instrument: so many FM voices (fm.h), given to the keys as they go
 * down, and the samples that come of them.
 *
 * A key is any number the caller likes; it is only compared. Its note is a
 * number where 69.0 is 440 Hz and a semitone is 1.0, so a tuning is the
 * caller's arithmetic and nothing here.
 *
 * One thread: no call here may run while another does. What a call changes
 * is heard from the next FM_BLOCK samples on. */
#ifndef PIANO_SYNTH_H
#define PIANO_SYNTH_H

#include "fm.h"

#ifndef SYNTH_VOICES
#define SYNTH_VOICES 16
#endif

typedef struct {
    fm_voice_t fm;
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
    fm_program_t program;
    fm_program_t next;      /* the patch that waits for the voices to be silent */
    bool    changing;
    fm_lfo_t lfo;           /* the patch's LFO: one for all the voices */
    synth_voice_t voice[SYNTH_VOICES];
    float   block[FM_BLOCK];
    int     used;           /* how many of block[] have been given out */
    int     fade_blocks;    /* how long a voice takes to be taken away */
    uint32_t notes;         /* how many have begun */
    float   volume;
} synth_t;

/* The patches that come with it. */
extern const fm_patch_t synth_patches[];
extern const int synth_patch_count;

/* Begin: silence, the first of synth_patches[], a volume of 1. False if
 * the rate is not one fm_program() takes (8000 a second or more). */
bool synth_init(synth_t *s, float sample_rate);

/* Another patch. What is sounding is faded out first, in a few
 * milliseconds; notes that come meanwhile wait and are played with the new
 * patch. False, and nothing changes, if the patch is not fm_patch_ok(). */
bool synth_patch(synth_t *s, const fm_patch_t *p);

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
