/* The patches that come with the instrument. They are ours, made for this
 * keyboard: first the FM ones, in the DX7's terms (fm.h), and after them
 * the ones made of sines (add.h), which are the ones that can be fitted to
 * a tuning whole.
 *
 * How loud a modulator is decides how bright its carrier sounds: at an
 * output level of 99 it moves the carrier's phase two cycles either way,
 * and every 8 less halves that. */
#include "synth.h"

/*           rates              levels            out vel rs fixed coarse fine detune press */
#define OP(r1, r2, r3, r4, l1, l2, l3, l4, out, vel, rs, coarse, fine, detune, press) \
    {{r1, r2, r3, r4}, {l1, l2, l3, l4}, out, vel, rs, 0, coarse, fine, detune, press}
#define OFF OP(99, 99, 99, 99, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0)
/* The same, and after it the keyboard level scaling (break point, the depth
 * and the curve below it, the depth and the curve above it) and how much of
 * the LFO the operator's level takes. */
#define OPS(r1, r2, r3, r4, l1, l2, l3, l4, out, vel, rs, coarse, fine, detune, press, \
            brk, dl, cl, dr, cr, amp) \
    {{r1, r2, r3, r4}, {l1, l2, l3, l4}, out, vel, rs, 0, coarse, fine, detune, press, \
     brk, {dl, dr}, {cl, cr}, amp}
/* no pitch envelope */
#define LEVEL .pitch_rate = {99, 99, 99, 99}, .pitch_level = {50, 50, 50, 50}

const fm_patch_t synth_patches[] = {
    /* An electric piano of the kind FM is known for. Operators 1 and 2 are
     * the tine: a modulator fourteen times the note that is gone in a
     * moment, and louder the harder the key is struck. 3 with 4 and 5 with
     * 6 are the body, a little apart in pitch so that it moves. */
    {
        .name = "TINE EP", .algorithm = 5, .feedback = 5, .key_sync = 1, .transpose = 24,
        LEVEL,
        .op = {
            OP(97, 28, 24, 62,  99, 72, 0, 0,  99, 2, 3,   1, 0,  2, 0),
            OP(96, 52, 34, 72,  99, 70, 0, 0,  60, 7, 3,  14, 0,  0, 0),
            OP(96, 22, 20, 52,  99, 93, 0, 0,  97, 2, 3,   1, 0,  0, 0),
            OP(96, 30, 20, 52,  99, 92, 0, 0,  86, 6, 3,   1, 0,  0, 0),
            OP(96, 22, 20, 52,  99, 93, 0, 0,  97, 1, 3,   1, 0, -6, 0),
            OP(96, 30, 20, 52,  99, 92, 0, 0,  80, 6, 3,   1, 0,  6, 0),
        },
    },
    /* A held sound for this keyboard's keys: it stays for as long as the
     * key is down, soft, and pressing further into the key opens it up.
     * The modulators (2, 4, 6) are what the pressure moves most. */
    {
        .name = "SWELL", .algorithm = 5, .feedback = 4, .key_sync = 0, .transpose = 24,
        LEVEL,
        .op = {
            OP(62, 40, 30, 48,  99, 96, 94, 0,  99, 2, 1,  1, 0, -2,  6),
            OP(58, 40, 30, 50,  99, 95, 92, 0,  67, 3, 1,  1, 0,  0, 26),
            OP(62, 40, 30, 48,  99, 96, 94, 0,  97, 2, 1,  1, 0,  3,  6),
            OP(58, 40, 30, 50,  99, 95, 92, 0,  60, 3, 1,  2, 0,  0, 26),
            OP(60, 40, 30, 48,  99, 96, 94, 0,  88, 2, 1,  2, 0,  0,  8),
            OP(56, 40, 30, 50,  99, 95, 92, 0,  63, 3, 1,  1, 0,  0, 24),
        },
    },
    /* Six sines, the first six harmonics, as steady as an organ's pipe:
     * for hearing a tuning, since intervals that are out beat plainly.
     * Pressure brings the upper ones forward. */
    {
        .name = "SINES", .algorithm = 32, .feedback = 0, .key_sync = 1, .transpose = 24,
        LEVEL,
        .op = {
            OP(88, 50, 50, 58,  99, 99, 99, 0,  99, 1, 0,  1, 0, 0,  2),
            OP(88, 50, 50, 58,  99, 99, 99, 0,  91, 1, 0,  2, 0, 0,  6),
            OP(88, 50, 50, 58,  99, 99, 99, 0,  86, 1, 0,  3, 0, 0, 10),
            OP(88, 50, 50, 60,  99, 99, 99, 0,  81, 1, 0,  4, 0, 0, 14),
            OP(88, 50, 50, 60,  99, 99, 99, 0,  76, 1, 0,  5, 0, 0, 18),
            OP(88, 50, 50, 62,  99, 99, 99, 0,  72, 1, 0,  6, 0, 0, 20),
        },
    },
    /* One sine and nothing else: for measuring. */
    {
        .name = "SINE", .algorithm = 32, .feedback = 0, .key_sync = 1, .transpose = 24,
        LEVEL,
        .op = {
            OP(90, 50, 50, 60,  99, 99, 99, 0,  99, 0, 0,  1, 0, 0, 0),
            OFF, OFF, OFF, OFF, OFF,
        },
    },
    /* A voice for a tune, something between a clarinet and a reed organ,
     * and the one patch here that uses what a DX7 has besides its operators.
     * Every note comes up to its pitch from three quarters of a semitone
     * under it, in a twentieth of a second (the pitch envelope). A third of
     * a second after a key goes down a vibrato begins to come, and with it
     * the brightness wavers a little (the LFO, and the modulators' share in
     * it). And the modulators are quieter the higher the key and louder the
     * lower, so that the bottom is reedy and the top nearly pure (level
     * scaling, around middle C). Pressure opens it as it does SWELL. */
    {
        .name = "REED", .algorithm = 5, .feedback = 3, .key_sync = 1, .transpose = 24,
        .pitch_rate = {40, 99, 99, 0}, .pitch_level = {50, 50, 50, 48},
        .lfo_speed = 33, .lfo_delay = 50, .lfo_pitch = 10, .lfo_amp = 22, .lfo_sync = 0,
        .lfo_wave = 4, .pitch_sens = 3,
        .op = {
            OPS(68, 40, 30, 54,  99, 97, 95, 0,  99, 2, 1,  1, 0,  0,  5,   0,  0, 0,  0, 0,  0),
            OPS(66, 45, 30, 56,  99, 95, 93, 0,  80, 3, 1,  2, 0,  0,  5,  39, 10, 3, 26, 0,  2),
            OPS(68, 40, 30, 54,  99, 97, 95, 0,  93, 2, 1,  1, 0,  0,  5,   0,  0, 0,  0, 0,  0),
            OPS(66, 45, 30, 56,  99, 95, 93, 0,  74, 3, 1,  1, 0,  1, 12,  39, 10, 3, 26, 0,  2),
            OPS(70, 40, 30, 54,  99, 97, 95, 0,  88, 2, 1,  1, 0,  0,  5,   0,  0, 0,  0, 0,  0),
            OPS(80, 58, 30, 56,  99, 80, 76, 0,  66, 5, 2,  3, 0, -1,  4,  39, 10, 3, 28, 0,  0),
        },
    },
};

const int synth_patch_count = (int)(sizeof synth_patches / sizeof synth_patches[0]);

/* ------------------------------------------------------------------ sines --- */

/* Where a string or a pipe has its partials, and where a pipe that is
 * closed at one end has them. */
#define HARMONICS   {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}
#define ODD         {1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31}

const add_patch_t synth_add_patches[] = {
    /* A string that a hammer strikes. Struck hard it is bright, struck
     * softly round and a good deal quieter, and it rings for some seconds
     * with its top going first. Low notes ring longer than high ones. */
    {
        .name = "KEYS", .partials = 12, .ratio = HARMONICS,
        .tilt = 7, .vel_tilt = 8, .vel_level = 30,
        .attack = 0, .decay = 6, .sustain = -200, .release = 160,
        .damp = 0.6f, .key_decay = 0.5f,
    },
    /* A string that is plucked: all its brightness is in the first moment,
     * and it is soon gone. */
    {
        .name = "PLUCK", .partials = 16, .ratio = HARMONICS,
        .tilt = 4, .vel_tilt = 8, .vel_level = 30,
        .attack = 0, .decay = 12, .sustain = -200, .release = 120,
        .damp = 1.0f, .key_decay = 0.6f,
    },
    /* Organ pipes, for chords that are held: this is the one to hear a
     * tuning with. It stays as it is for as long as the key is down, and
     * pressing the key further opens it and makes it a little louder. */
    {
        .name = "PIPES", .partials = 16, .ratio = HARMONICS,
        .tilt = 9, .vel_tilt = 2, .press_tilt = 5, .vel_level = 12, .press_level = 4,
        .attack = 0.03f, .decay = 0, .sustain = 0, .release = 180,
    },
    /* The odd partials only, which is the hollow sound of a clarinet. It
     * is the tone for a tuning that has no octave in it and counts in
     * twelfths, as Bohlen and Pierce's does. Pressure opens it. */
    {
        .name = "HOLLOW", .partials = 12, .ratio = ODD,
        .tilt = 8, .vel_tilt = 2, .press_tilt = 4, .vel_level = 12, .press_level = 4,
        .attack = 0.04f, .decay = 0, .sustain = 0, .release = 200,
    },
    /* A bell, whose partials are not whole multiples of anything: under
     * the note the hum, an octave down, and over it the minor third, the
     * fifth and the octave that a church bell is tuned to have, and a few
     * more above those, about where such a bell has them. It rings on for
     * a while after the key is up. */
    {
        .name = "BELL", .partials = 11,
        .ratio = {0.5f, 1, 1.2f, 1.5f, 2, 2.5f, 3, 4.1f, 5.4f, 6.8f, 8.2f},
        .level = {-6, 0, -3, -12, 0, -6, -9, -6, -9, -12, -12},
        .tilt = 2, .vel_tilt = 6, .vel_level = 30,
        .attack = 0, .decay = 3.5f, .sustain = -200, .release = 14,
        .damp = 1.0f, .key_decay = 0.5f,
    },
    /* A low sine with a quick pitch drop and a short beater transient. */
    {
        .name = "KICK", .partials = 3, .ratio = {0.25f, 0.5f, 3.1f},
        .level = {0, -15, -21}, .tilt = 4, .vel_level = 32,
        .decay = 100, .sustain = -200, .release = 100, .damp = 1.2f,
        .pitch_drop = 24, .noise = 0.035f, .one_shot = true,
    },
    /* A membrane's inharmonic modes and the little fall in pitch at the strike. */
    {
        .name = "TOM", .partials = 6, .ratio = {0.5f, 0.8f, 1.07f, 1.29f, 1.5f, 2.45f},
        .level = {0, -7, -13, -19, -23, -23}, .tilt = 3, .vel_tilt = 4, .vel_level = 32,
        .decay = 145, .sustain = -200, .release = 145, .damp = 1.6f, .key_decay = 0.5f,
        .pitch_drop = 5, .noise = 0.10f, .one_shot = true,
    },
    /* The head sets the pitch. Noise provides most of the snare sound. */
    {
        .name = "SNARE", .partials = 5, .ratio = {0.5f, 0.78f, 1.11f, 1.46f, 2.77f},
        .level = {0, -5, -10, -13, -15}, .vel_level = 30,
        .decay = 300, .sustain = -200, .release = 300, .damp = 0.5f,
        .pitch_drop = 3, .noise = 0.72f, .bright_noise = 0.45f, .one_shot = true,
    },
    /* Closed hats: a short wash of bright noise with metallic modes. */
    {
        .name = "HI-HAT", .partials = 6, .ratio = {11.7f, 13.3f, 17.1f, 21.3f, 27.9f, 31.1f},
        .vel_level = 38, .decay = 750, .sustain = -200, .release = 750, .damp = 0.15f,
        .noise = 0.86f, .bright_noise = 0.92f, .one_shot = true,
    },
};

const int synth_add_patch_count = (int)(sizeof synth_add_patches / sizeof synth_add_patches[0]);
