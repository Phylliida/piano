/* synth.c: which voice plays which key, and the way out. */
#include <math.h>
#include <stddef.h>
#include <string.h>

#include "synth.h"

enum {
    V_FREE = 0,
    V_HELD,         /* its key is down, or went up before the note had begun (up_soon) */
    V_RELEASED,     /* its key is up and the note is dying away */
    V_FADING,       /* it is being taken away */
};

#define FADE_TIME   0.004f      /* seconds, to the nearest block: how fast a voice is taken
                                 * away. Shorter clicks */
#define KNEE        0.75f       /* up to here the output is what the voices add up to */
#define VOLUME_MAX  16.0f

bool synth_init(synth_t *s, float sample_rate)
{
    fm_program_t pr;
    int n;

    if (!fm_program(&pr, &synth_patches[0], sample_rate))
        return false;
    memset(s, 0, sizeof *s);
    s->program = pr;
    fm_lfo_reset(&s->lfo);
    n = (int)(sample_rate * FADE_TIME / (float)FM_BLOCK + 0.5f);
    s->fade_blocks = n < 1 ? 1 : n > 255 ? 255 : n;
    s->used = FM_BLOCK;
    s->volume = 1.0f;
    return true;
}

bool synth_patch(synth_t *s, const fm_patch_t *p)
{
    fm_program_t pr;
    bool busy = false;

    if (!fm_program(&pr, p, s->program.rate))
        return false;
    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];

        if (v->state == V_HELD || v->state == V_RELEASED) {
            v->state = V_FADING;
            v->fade = (uint8_t)s->fade_blocks;
        }
        if (v->state != V_FREE)
            busy = true;
    }
    if (busy) {
        s->next = pr;
        s->changing = true;
    } else {
        s->program = pr;
        s->changing = false;
        fm_lfo_reset(&s->lfo);
    }
    return true;
}

void synth_volume(synth_t *s, float volume)
{
    s->volume = !(volume > 0.0f) ? 0.0f : volume > VOLUME_MAX ? VOLUME_MAX : volume;
}

static float unit(float x)
{
    return !(x > 0.0f) ? 0.0f : x > 1.0f ? 1.0f : x;
}

static void let_go(synth_t *s, synth_voice_t *v)
{
    v->fm.pressure_to = 0.0f;
    if (v->fresh) {
        v->up_soon = true;
    } else {
        fm_voice_off(&v->fm, &s->program);
        v->state = V_RELEASED;
    }
}

/* The key is up: for the voice that plays it, and for a note of it that
 * still waits for a voice. */
static void key_up(synth_t *s, uint32_t key)
{
    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];

        if (v->state == V_HELD && !v->up_soon && v->key == key)
            let_go(s, v);
        if (v->waiting && !v->wait_up && v->wait_key == key)
            v->wait_up = true;
    }
}

static void begin(synth_t *s, synth_voice_t *v, uint32_t key, float note, float velocity,
                  uint32_t born)
{
    fm_voice_on(&v->fm, &s->program, note, velocity);
    fm_lfo_on(&s->lfo, &s->program);
    v->key = key;
    v->born = born;
    v->state = V_HELD;
    v->fresh = true;
    v->up_soon = false;
    v->waiting = false;
}

/* The voice to take away for a new note: the quietest whose key is up,
 * else one that is held but has died away, else the oldest. NULL if every
 * voice is being taken away already. */
static synth_voice_t *victim(synth_t *s)
{
    synth_voice_t *best = NULL;
    int best_class = 3;
    float best_level = 0.0f;
    uint32_t best_age = 0;

    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];
        float level;
        uint32_t age;
        int class;

        if (v->state != V_HELD && v->state != V_RELEASED)
            continue;
        level = fm_voice_level(&v->fm, &s->program);
        age = s->notes - v->born;
        class = v->state == V_RELEASED ? 0 : !v->fresh && level == 0.0f ? 1 : 2;
        if (class < best_class ||
            (class == best_class && (class == 0 ? level < best_level : age > best_age))) {
            best = v;
            best_class = class;
            best_level = level;
            best_age = age;
        }
    }
    return best;
}

void synth_note_on(synth_t *s, uint32_t key, float note, float velocity)
{
    synth_voice_t *v = NULL;

    key_up(s, key);                 /* a key that is down already: its old note is let go */
    s->notes++;

    for (int i = 0; i < SYNTH_VOICES && !v; i++)
        if (s->voice[i].state == V_FREE && !s->voice[i].waiting)
            v = &s->voice[i];
    if (v && !s->changing) {
        begin(s, v, key, note, velocity, s->notes);
        return;
    }
    /* no voice is silent, or the patch is changing: the note waits */
    for (int i = 0; i < SYNTH_VOICES && !v; i++)
        if (s->voice[i].state == V_FADING && !s->voice[i].waiting)
            v = &s->voice[i];
    if (!v) {
        v = victim(s);
        if (v) {
            v->state = V_FADING;
            v->fade = (uint8_t)s->fade_blocks;
        }
    }
    if (!v) {
        /* every voice has a note waiting: the one that has waited longest is never heard */
        v = &s->voice[0];
        for (int i = 1; i < SYNTH_VOICES; i++)
            if (s->notes - s->voice[i].wait_born > s->notes - v->wait_born)
                v = &s->voice[i];
    }
    v->waiting = true;
    v->wait_up = false;
    v->wait_key = key;
    v->wait_born = s->notes;
    v->wait_note = note;
    v->wait_velocity = velocity;
    v->wait_pressure = 0.0f;
}

void synth_note_off(synth_t *s, uint32_t key)
{
    key_up(s, key);
}

void synth_pressure(synth_t *s, uint32_t key, float pressure)
{
    pressure = unit(pressure);
    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];

        if (v->state == V_HELD && !v->up_soon && v->key == key)
            v->fm.pressure_to = pressure;
        if (v->waiting && !v->wait_up && v->wait_key == key)
            v->wait_pressure = pressure;
    }
}

void synth_all_off(synth_t *s)
{
    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];

        if (v->state == V_HELD && !v->up_soon)
            let_go(s, v);
        if (v->waiting)
            v->wait_up = true;
    }
}

int synth_active(const synth_t *s)
{
    int n = 0;

    for (int i = 0; i < SYNTH_VOICES; i++)
        n += s->voice[i].state != V_FREE || s->voice[i].waiting;
    return n;
}

int synth_held(const synth_t *s)
{
    int n = 0;

    for (int i = 0; i < SYNTH_VOICES; i++) {
        const synth_voice_t *v = &s->voice[i];

        if (v->waiting)
            n += !v->wait_up;
        else
            n += v->state == V_HELD && !v->up_soon;
    }
    return n;
}

static void next_block(synth_t *s)
{
    float *out = s->block;
    const float volume = s->volume;

    for (int i = 0; i < FM_BLOCK; i++)
        out[i] = 0.0f;

    if (s->changing) {
        bool silent = true;

        for (int i = 0; i < SYNTH_VOICES; i++)
            if (s->voice[i].state != V_FREE)
                silent = false;
        if (silent) {
            s->program = s->next;
            s->changing = false;
            fm_lfo_reset(&s->lfo);
        }
    }

    /* the notes that waited for a voice, then the LFO, which a key that
     * goes down may begin anew, and then the voices */
    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];

        if (v->state == V_FREE && v->waiting && !s->changing) {
            bool up = v->wait_up;

            begin(s, v, v->wait_key, v->wait_note, v->wait_velocity, v->wait_born);
            v->fm.pressure_to = v->wait_pressure;
            if (up)
                let_go(s, v);
        }
    }
    fm_lfo_step(&s->lfo, &s->program);

    for (int i = 0; i < SYNTH_VOICES; i++) {
        synth_voice_t *v = &s->voice[i];

        switch (v->state) {
        case V_HELD:
            fm_voice_render(&v->fm, &s->program, &s->lfo, out, 1.0f, 1.0f);
            v->fresh = false;
            if (v->up_soon) {
                v->up_soon = false;
                let_go(s, v);
            }
            break;
        case V_RELEASED:
            fm_voice_render(&v->fm, &s->program, &s->lfo, out, 1.0f, 1.0f);
            if (fm_voice_level(&v->fm, &s->program) == 0.0f)
                v->state = V_FREE;
            break;
        case V_FADING: {
            float f = 1.0f / (float)s->fade_blocks;

            fm_voice_render(&v->fm, &s->program, &s->lfo, out, (float)v->fade * f,
                            (float)(v->fade - 1) * f);
            if (--v->fade == 0)
                v->state = V_FREE;
            break;
        }
        default:
            break;
        }
    }

    /* What the voices add up to goes out as it is up to KNEE; beyond that
     * it is bent so that it comes near 1 and never to it. */
    for (int i = 0; i < FM_BLOCK; i++) {
        float x = out[i] * volume;
        float a = fabsf(x);

        if (a > KNEE) {
            float u = (a - KNEE) * (1.0f / (1.0f - KNEE));

            a = KNEE + (1.0f - KNEE) * u / (1.0f + u);
            x = x < 0.0f ? -a : a;
        }
        out[i] = x;
    }
}

void synth_render(synth_t *s, float *left, float *right, int frames)
{
    while (frames > 0) {
        int n;

        if (s->used == FM_BLOCK) {
            next_block(s);
            s->used = 0;
        }
        n = FM_BLOCK - s->used;
        if (n > frames)
            n = frames;
        memcpy(left, s->block + s->used, (size_t)n * sizeof(float));
        left += n;
        if (right) {
            memcpy(right, s->block + s->used, (size_t)n * sizeof(float));
            right += n;
        }
        s->used += n;
        frames -= n;
    }
}
