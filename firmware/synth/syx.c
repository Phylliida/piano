/* DX7 voice files. syx.h says what this is for.
 *
 * Where each number stands in a voice is Yamaha's format for the DX7. It
 * was taken from how music-synthesizer-for-android reads such a file
 * (https://github.com/google/music-synthesizer-for-android, Copyright 2012
 * Google Inc., Apache License 2.0; the licence is LICENSE-Apache-2.0.txt
 * beside this file). */
#include "syx.h"

#include <string.h>

#define PACKED      128     /* the bytes of a voice among 32 */
#define VOICE       155     /* and of a voice by itself */
#define HEAD        6
#define OP_PACKED   17
#define OP_VOICE    21

/* A voice by itself: where the numbers stand that it has once, after
 * those of its six operators. */
enum {
    V_PITCH_RATE = 126, V_PITCH_LEVEL = 130, V_ALGORITHM = 134, V_FEEDBACK, V_KEY_SYNC,
    V_LFO_SPEED, V_LFO_DELAY, V_LFO_PITCH, V_LFO_AMP, V_LFO_SYNC, V_LFO_WAVE, V_PITCH_SENS,
    V_TRANSPOSE, V_NAME,
};

/* And where an operator's stand, from that operator's first byte. */
enum {
    O_RATE = 0, O_LEVEL = 4, O_BREAK = 8, O_DEPTH = 9, O_CURVE = 11, O_RATE_SCALE = 13,
    O_AMP_SENS, O_VEL, O_OUT, O_FIXED, O_COARSE, O_FINE, O_DETUNE,
};

/* A byte of the file as a number of at most `max`. A byte of MIDI data has
 * seven bits; the eighth is not looked at. */
static uint8_t upto(uint8_t b, uint8_t max)
{
    b &= 127;
    return b > max ? max : b;
}

/* A character of a name. The DX7 has a few of its own; what is not a
 * letter, a figure or a sign of ours becomes a space. */
static char letter(uint8_t b)
{
    b &= 127;
    return b < ' ' || b > '~' ? ' ' : (char)b;
}

/* A voice among 32 has several numbers to a byte where they fit. Written
 * out as a voice by itself: */
static void unpack(const uint8_t *in, uint8_t *v)
{
    for (int k = 0; k < FM_OPS; k++) {
        const uint8_t *i = in + k * OP_PACKED;
        uint8_t *o = v + k * OP_VOICE;

        memcpy(o, i, 11);               /* rates, levels, break point, depths */
        o[O_CURVE] = i[11] & 3;
        o[O_CURVE + 1] = i[11] >> 2 & 3;
        o[O_RATE_SCALE] = i[12] & 7;
        o[O_DETUNE] = i[12] >> 3 & 15;
        o[O_AMP_SENS] = i[13] & 3;
        o[O_VEL] = i[13] >> 2 & 7;
        o[O_OUT] = i[14];
        o[O_FIXED] = i[15] & 1;
        o[O_COARSE] = i[15] >> 1 & 31;
        o[O_FINE] = i[16];
    }
    in += FM_OPS * OP_PACKED;
    memcpy(v + V_PITCH_RATE, in, 8);    /* the pitch envelope's rates and levels */
    v[V_ALGORITHM] = in[8] & 31;
    v[V_FEEDBACK] = in[9] & 7;
    v[V_KEY_SYNC] = in[9] >> 3 & 1;
    memcpy(v + V_LFO_SPEED, in + 10, 4);    /* speed, delay and the two depths */
    v[V_LFO_SYNC] = in[14] & 1;
    v[V_LFO_WAVE] = in[14] >> 1 & 7;
    v[V_PITCH_SENS] = in[14] >> 4 & 7;
    memcpy(v + V_TRANSPOSE, in + 15, 11);   /* and the name */
}

bool syx_patch(const syx_t *x, int n, fm_patch_t *p)
{
    uint8_t unpacked[VOICE];
    const uint8_t *v;
    int from = 0, to = 10;

    if (n < 0 || n >= x->voices)
        return false;
    v = x->data + (size_t)n * (size_t)x->size;
    if (x->size == PACKED) {
        unpack(v, unpacked);
        v = unpacked;
    }

    memset(p, 0, sizeof *p);
    /* the file has operator 6 first */
    for (int k = 0; k < FM_OPS; k++) {
        const uint8_t *o = v + (FM_OPS - 1 - k) * OP_VOICE;
        fm_op_patch_t *op = &p->op[k];

        for (int i = 0; i < 4; i++) {
            op->rate[i] = upto(o[O_RATE + i], 99);
            op->level[i] = upto(o[O_LEVEL + i], 99);
        }
        op->brk = upto(o[O_BREAK], 99);
        for (int i = 0; i < 2; i++) {
            op->depth[i] = upto(o[O_DEPTH + i], 99);
            op->curve[i] = upto(o[O_CURVE + i], 3);
        }
        op->rate_scale = upto(o[O_RATE_SCALE], 7);
        op->amp_sens = upto(o[O_AMP_SENS], 3);
        op->vel = upto(o[O_VEL], 7);
        op->out = upto(o[O_OUT], 99);
        op->fixed = upto(o[O_FIXED], 1);
        op->coarse = upto(o[O_COARSE], 31);
        op->fine = upto(o[O_FINE], 99);
        op->detune = (int8_t)(upto(o[O_DETUNE], 14) - 7);
    }
    for (int i = 0; i < 4; i++) {
        p->pitch_rate[i] = upto(v[V_PITCH_RATE + i], 99);
        p->pitch_level[i] = upto(v[V_PITCH_LEVEL + i], 99);
    }
    p->algorithm = (uint8_t)(upto(v[V_ALGORITHM], FM_ALGORITHMS - 1) + 1);
    p->feedback = upto(v[V_FEEDBACK], 7);
    p->key_sync = upto(v[V_KEY_SYNC], 1);
    p->lfo_speed = upto(v[V_LFO_SPEED], 99);
    p->lfo_delay = upto(v[V_LFO_DELAY], 99);
    p->lfo_pitch = upto(v[V_LFO_PITCH], 99);
    p->lfo_amp = upto(v[V_LFO_AMP], 99);
    p->lfo_sync = upto(v[V_LFO_SYNC], 1);
    p->lfo_wave = upto(v[V_LFO_WAVE], 5);
    p->pitch_sens = upto(v[V_PITCH_SENS], 7);
    p->transpose = upto(v[V_TRANSPOSE], 48);

    /* the name: ten characters, without the spaces around them */
    while (from < to && letter(v[V_NAME + from]) == ' ')
        from++;
    while (to > from && letter(v[V_NAME + to - 1]) == ' ')
        to--;
    for (int i = from; i < to; i++)
        p->name[i - from] = letter(v[V_NAME + i]);
    return true;
}

/* What a DX7 sends begins F0 43 0n (n is the MIDI channel), then which
 * kind it is, and how many bytes follow, in two bytes of seven bits. After
 * those bytes comes a checksum, which makes the sum of them all a multiple
 * of 128, and F7. */
size_t syx_find(syx_t *x, const uint8_t *file, size_t len)
{
    static const struct {
        uint8_t kind[3];
        int     voices, size;
    } kinds[2] = {
        {{0x09, 0x20, 0x00}, SYX_BANK, PACKED},
        {{0x00, 0x01, 0x1B}, 1, VOICE},
    };

    for (size_t at = 0; at + HEAD <= len; at++) {
        if (file[at] != 0xF0 || file[at + 1] != 0x43 || file[at + 2] > 0x0F)
            continue;
        for (int k = 0; k < 2; k++) {
            const size_t count = (size_t)kinds[k].voices * (size_t)kinds[k].size;
            size_t end = at + HEAD + count;
            unsigned sum = 0;

            if (memcmp(file + at + 3, kinds[k].kind, 3) || end > len)
                continue;
            x->data = file + at + HEAD;
            x->voices = kinds[k].voices;
            x->size = kinds[k].size;
            x->sum = SYX_SUM_NONE;
            if (end < len && file[end] < 0x80) {
                for (size_t i = 0; i < count; i++)
                    sum += x->data[i];
                x->sum = (sum + file[end]) % 128 ? SYX_SUM_BAD : SYX_SUM_OK;
                end++;
            }
            if (end < len && file[end] == 0xF7)
                end++;
            return end;
        }
    }
    if (len == (size_t)SYX_BANK * PACKED && file[0] != 0xF0) {
        x->data = file;
        x->voices = SYX_BANK;
        x->size = PACKED;
        x->sum = SYX_SUM_NONE;
        return len;
    }
    return 0;
}
