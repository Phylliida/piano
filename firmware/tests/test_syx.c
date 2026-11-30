/* Tests for synth/syx.c: DX7 voice files.
 *
 * No file of Yamaha's is here. The tests write their own, from the table
 * of where each number of a voice stands, and read them back. */
#include <stdlib.h>

#include "syx.h"
#include "synth.h"
#include "t.h"

#define BANK_BYTES  4096
#define BANK_FILE   4104    /* with the six bytes before, the checksum and F7 */
#define VOICE_BYTES 155
#define VOICE_FILE  163

static uint32_t seed;

static unsigned rnd(unsigned n)     /* 0..n-1 */
{
    seed = seed * 1664525u + 1013904223u;
    return (unsigned)((seed >> 8) % n);
}

/* A patch with every number somewhere in its range. */
static void any_patch(fm_patch_t *p)
{
    unsigned len = rnd(11);

    memset(p, 0, sizeof *p);
    for (unsigned i = 0; i < len; i++)
        p->name[i] = (char)('!' + rnd(94));
    for (unsigned i = 1; i + 1 < len; i++)
        if (rnd(4) == 0)
            p->name[i] = ' ';
    p->algorithm = (uint8_t)(1 + rnd(32));
    p->feedback = (uint8_t)rnd(8);
    p->key_sync = (uint8_t)rnd(2);
    p->transpose = (uint8_t)rnd(49);
    for (int i = 0; i < 4; i++) {
        p->pitch_rate[i] = (uint8_t)rnd(100);
        p->pitch_level[i] = (uint8_t)rnd(100);
    }
    p->lfo_speed = (uint8_t)rnd(100);
    p->lfo_delay = (uint8_t)rnd(100);
    p->lfo_pitch = (uint8_t)rnd(100);
    p->lfo_amp = (uint8_t)rnd(100);
    p->lfo_sync = (uint8_t)rnd(2);
    p->lfo_wave = (uint8_t)rnd(6);
    p->pitch_sens = (uint8_t)rnd(8);
    for (int k = 0; k < FM_OPS; k++) {
        fm_op_patch_t *o = &p->op[k];

        for (int i = 0; i < 4; i++) {
            o->rate[i] = (uint8_t)rnd(100);
            o->level[i] = (uint8_t)rnd(100);
        }
        o->out = (uint8_t)rnd(100);
        o->vel = (uint8_t)rnd(8);
        o->rate_scale = (uint8_t)rnd(8);
        o->fixed = (uint8_t)rnd(2);
        o->coarse = (uint8_t)rnd(32);
        o->fine = (uint8_t)rnd(100);
        o->detune = (int8_t)((int)rnd(15) - 7);
        o->brk = (uint8_t)rnd(100);
        o->depth[0] = (uint8_t)rnd(100);
        o->depth[1] = (uint8_t)rnd(100);
        o->curve[0] = (uint8_t)rnd(4);
        o->curve[1] = (uint8_t)rnd(4);
        o->amp_sens = (uint8_t)rnd(4);
    }
}

static void put_name(const fm_patch_t *p, uint8_t *b)
{
    size_t len = strlen(p->name);

    memset(b, ' ', 10);
    memcpy(b, p->name, len);
}

/* A patch as a voice by itself: 155 bytes, a number to a byte. The
 * operators come first, 21 bytes each and operator 6 before the others. */
static void as_voice(const fm_patch_t *p, uint8_t *v)
{
    for (int k = 0; k < 6; k++) {
        const fm_op_patch_t *o = &p->op[5 - k];
        uint8_t *b = v + 21 * k;

        memcpy(b, o->rate, 4);
        memcpy(b + 4, o->level, 4);
        b[8] = o->brk;
        b[9] = o->depth[0];
        b[10] = o->depth[1];
        b[11] = o->curve[0];
        b[12] = o->curve[1];
        b[13] = o->rate_scale;
        b[14] = o->amp_sens;
        b[15] = o->vel;
        b[16] = o->out;
        b[17] = o->fixed;
        b[18] = o->coarse;
        b[19] = o->fine;
        b[20] = (uint8_t)(o->detune + 7);
    }
    memcpy(v + 126, p->pitch_rate, 4);
    memcpy(v + 130, p->pitch_level, 4);
    v[134] = (uint8_t)(p->algorithm - 1);
    v[135] = p->feedback;
    v[136] = p->key_sync;
    v[137] = p->lfo_speed;
    v[138] = p->lfo_delay;
    v[139] = p->lfo_pitch;
    v[140] = p->lfo_amp;
    v[141] = p->lfo_sync;
    v[142] = p->lfo_wave;
    v[143] = p->pitch_sens;
    v[144] = p->transpose;
    put_name(p, v + 145);
}

/* And as one of 32: 128 bytes, an operator in 17 of them. */
static void as_packed(const fm_patch_t *p, uint8_t *v)
{
    for (int k = 0; k < 6; k++) {
        const fm_op_patch_t *o = &p->op[5 - k];
        uint8_t *b = v + 17 * k;

        memcpy(b, o->rate, 4);
        memcpy(b + 4, o->level, 4);
        b[8] = o->brk;
        b[9] = o->depth[0];
        b[10] = o->depth[1];
        b[11] = (uint8_t)(o->curve[0] | o->curve[1] << 2);
        b[12] = (uint8_t)(o->rate_scale | (o->detune + 7) << 3);
        b[13] = (uint8_t)(o->amp_sens | o->vel << 2);
        b[14] = o->out;
        b[15] = (uint8_t)(o->fixed | o->coarse << 1);
        b[16] = o->fine;
    }
    memcpy(v + 102, p->pitch_rate, 4);
    memcpy(v + 106, p->pitch_level, 4);
    v[110] = (uint8_t)(p->algorithm - 1);
    v[111] = (uint8_t)(p->feedback | p->key_sync << 3);
    v[112] = p->lfo_speed;
    v[113] = p->lfo_delay;
    v[114] = p->lfo_pitch;
    v[115] = p->lfo_amp;
    v[116] = (uint8_t)(p->lfo_sync | p->lfo_wave << 1 | p->pitch_sens << 4);
    v[117] = p->transpose;
    put_name(p, v + 118);
}

/* What a DX7 sends: `count` bytes of voices with what stands before and
 * after them. Returns how long that is. */
static size_t message(uint8_t *file, const uint8_t *data, size_t count, unsigned channel)
{
    unsigned sum = 0;

    file[0] = 0xF0;
    file[1] = 0x43;
    file[2] = (uint8_t)channel;
    file[3] = count == BANK_BYTES ? 0x09 : 0x00;
    file[4] = (uint8_t)(count >> 7);
    file[5] = (uint8_t)(count & 127);
    memmove(file + 6, data, count);
    for (size_t i = 0; i < count; i++)
        sum += data[i];
    file[6 + count] = (uint8_t)((128 - sum % 128) % 128);
    file[7 + count] = 0xF7;
    return count + 8;
}

static fm_patch_t want[SYX_BANK];
static uint8_t data[BANK_BYTES];
static uint8_t file[3 * BANK_FILE];

/* 32 patches of any kind, and the file a DX7 would send of them */
static void any_bank(void)
{
    for (int n = 0; n < SYX_BANK; n++) {
        any_patch(&want[n]);
        as_packed(&want[n], data + 128 * n);
    }
    CHECK_EQ(message(file, data, BANK_BYTES, rnd(16)), BANK_FILE);
}

static void any_voice(void)
{
    any_patch(&want[0]);
    as_voice(&want[0], data);
    CHECK_EQ(message(file, data, VOICE_BYTES, rnd(16)), VOICE_FILE);
}

/* The patch that was read is the one that was written, number for number. */
static void check_patch(const fm_patch_t *got, const fm_patch_t *p)
{
    CHECK(!strcmp(got->name, p->name));
    CHECK_EQ(got->algorithm, p->algorithm);
    CHECK_EQ(got->feedback, p->feedback);
    CHECK_EQ(got->key_sync, p->key_sync);
    CHECK_EQ(got->transpose, p->transpose);
    CHECK(!memcmp(got->pitch_rate, p->pitch_rate, 4));
    CHECK(!memcmp(got->pitch_level, p->pitch_level, 4));
    CHECK_EQ(got->lfo_speed, p->lfo_speed);
    CHECK_EQ(got->lfo_delay, p->lfo_delay);
    CHECK_EQ(got->lfo_pitch, p->lfo_pitch);
    CHECK_EQ(got->lfo_amp, p->lfo_amp);
    CHECK_EQ(got->lfo_sync, p->lfo_sync);
    CHECK_EQ(got->lfo_wave, p->lfo_wave);
    CHECK_EQ(got->pitch_sens, p->pitch_sens);
    for (int k = 0; k < FM_OPS; k++) {
        const fm_op_patch_t *a = &got->op[k], *b = &p->op[k];

        CHECK(!memcmp(a->rate, b->rate, 4));
        CHECK(!memcmp(a->level, b->level, 4));
        CHECK_EQ(a->out, b->out);
        CHECK_EQ(a->vel, b->vel);
        CHECK_EQ(a->rate_scale, b->rate_scale);
        CHECK_EQ(a->fixed, b->fixed);
        CHECK_EQ(a->coarse, b->coarse);
        CHECK_EQ(a->fine, b->fine);
        CHECK_EQ(a->detune, b->detune);
        CHECK_EQ(a->press, 0);
        CHECK_EQ(a->brk, b->brk);
        CHECK_EQ(a->depth[0], b->depth[0]);
        CHECK_EQ(a->depth[1], b->depth[1]);
        CHECK_EQ(a->curve[0], b->curve[0]);
        CHECK_EQ(a->curve[1], b->curve[1]);
        CHECK_EQ(a->amp_sens, b->amp_sens);
    }
    /* and nothing is left of what stood there before */
    CHECK(!memcmp(got, p, sizeof *p));
}

static void a_bank_of_32(void)
{
    for (seed = 1; seed < 40 * 7919; seed += 7919) {
        fm_patch_t got, before;
        syx_t x;

        any_bank();
        CHECK_EQ(syx_find(&x, file, BANK_FILE), BANK_FILE);
        CHECK(x.data == file + 6);
        CHECK_EQ(x.voices, 32);
        CHECK_EQ(x.size, 128);
        CHECK_EQ(x.sum, SYX_SUM_OK);
        for (int n = 0; n < SYX_BANK; n++) {
            memset(&got, 0xAA, sizeof got);
            CHECK(syx_patch(&x, n, &got));
            check_patch(&got, &want[n]);
            CHECK(fm_patch_ok(&got));
        }
        /* there is no voice before the first or after the last */
        memset(&got, 0xAA, sizeof got);
        before = got;
        CHECK(!syx_patch(&x, -1, &got));
        CHECK(!syx_patch(&x, 32, &got));
        CHECK(!syx_patch(&x, 1000000, &got));
        CHECK(!memcmp(&got, &before, sizeof got));
    }
}

static void a_voice_by_itself(void)
{
    for (seed = 3; seed < 400 * 7919; seed += 7919) {
        fm_patch_t got, before;
        syx_t x;

        any_voice();
        CHECK_EQ(syx_find(&x, file, VOICE_FILE), VOICE_FILE);
        CHECK(x.data == file + 6);
        CHECK_EQ(x.voices, 1);
        CHECK_EQ(x.size, 155);
        CHECK_EQ(x.sum, SYX_SUM_OK);
        memset(&got, 0xAA, sizeof got);
        CHECK(syx_patch(&x, 0, &got));
        check_patch(&got, &want[0]);
        CHECK(fm_patch_ok(&got));
        before = got;
        CHECK(!syx_patch(&x, 1, &got));
        CHECK(!syx_patch(&x, -1, &got));
        CHECK(!memcmp(&got, &before, sizeof got));
    }
}

/* One voice among 32 with its bytes written out, so that the two functions
 * above that write voices are not all there is to say where a number
 * stands. Voice 9 of the 32; the others are zeros. */
static void bytes_written_out(void)
{
    static const uint8_t voice[128] = {
        /* operator 6: rates, levels, break point, depths, curves (left 2, right 1),
         * rate scaling 5 with detune -4, amp sens 2 with velocity 6, output level,
         * fixed with coarse 17, fine */
        11, 12, 13, 14, 21, 22, 23, 24, 31, 32, 33, 2 | 1 << 2, 5 | 3 << 3, 2 | 6 << 2, 41,
        1 | 17 << 1, 51,
        /* operator 5 */
        61, 62, 63, 64, 65, 66, 67, 68, 69, 70, 71, 0 | 3 << 2, 0 | 14 << 3, 0 | 0 << 2, 72,
        0 | 31 << 1, 73,
        /* operators 4, 3 and 2 */
        [34 + 14] = 4, [51 + 14] = 3, [68 + 14] = 2,
        /* operator 1 */
        [85] = 99, 98, 97, 96, 95, 94, 93, 92, 39, 7, 8, 3 | 0 << 2, 7 | 7 << 3, 3 | 7 << 2, 99,
        0 | 1 << 1, 99,
        /* the pitch envelope's rates and levels */
        [102] = 81, 82, 83, 84, 50, 51, 52, 53,
        /* algorithm 18; feedback 5 with key sync; the LFO's speed, delay and
         * depths; its wave 4 with sync and a pitch sensitivity of 6; transpose */
        [110] = 17, 5 | 1 << 3, 34, 35, 36, 37, 1 | 4 << 1 | 6 << 4, 25,
        [118] = ' ', 'A', ' ', 'V', 'O', 'I', 'C', 'E', ' ', ' ',
    };
    fm_patch_t p;
    syx_t x;

    memset(data, 0, sizeof data);
    memcpy(data + 9 * 128, voice, 128);
    CHECK_EQ(message(file, data, BANK_BYTES, 0), BANK_FILE);
    CHECK_EQ(syx_find(&x, file, BANK_FILE), BANK_FILE);
    CHECK_EQ(x.sum, SYX_SUM_OK);
    CHECK(syx_patch(&x, 9, &p));

    CHECK(!strcmp(p.name, "A VOICE"));
    CHECK_EQ(p.algorithm, 18);
    CHECK_EQ(p.feedback, 5);
    CHECK_EQ(p.key_sync, 1);
    CHECK_EQ(p.transpose, 25);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(p.pitch_rate[i], 81 + i);
        CHECK_EQ(p.pitch_level[i], 50 + i);
        CHECK_EQ(p.op[5].rate[i], 11 + i);
        CHECK_EQ(p.op[5].level[i], 21 + i);
        CHECK_EQ(p.op[4].rate[i], 61 + i);
        CHECK_EQ(p.op[4].level[i], 65 + i);
        CHECK_EQ(p.op[0].rate[i], 99 - i);
        CHECK_EQ(p.op[0].level[i], 95 - i);
    }
    CHECK_EQ(p.lfo_speed, 34);
    CHECK_EQ(p.lfo_delay, 35);
    CHECK_EQ(p.lfo_pitch, 36);
    CHECK_EQ(p.lfo_amp, 37);
    CHECK_EQ(p.lfo_sync, 1);
    CHECK_EQ(p.lfo_wave, 4);
    CHECK_EQ(p.pitch_sens, 6);

    CHECK_EQ(p.op[5].brk, 31);
    CHECK_EQ(p.op[5].depth[0], 32);
    CHECK_EQ(p.op[5].depth[1], 33);
    CHECK_EQ(p.op[5].curve[0], 2);
    CHECK_EQ(p.op[5].curve[1], 1);
    CHECK_EQ(p.op[5].rate_scale, 5);
    CHECK_EQ(p.op[5].detune, -4);
    CHECK_EQ(p.op[5].amp_sens, 2);
    CHECK_EQ(p.op[5].vel, 6);
    CHECK_EQ(p.op[5].out, 41);
    CHECK_EQ(p.op[5].fixed, 1);
    CHECK_EQ(p.op[5].coarse, 17);
    CHECK_EQ(p.op[5].fine, 51);

    CHECK_EQ(p.op[4].brk, 69);
    CHECK_EQ(p.op[4].depth[0], 70);
    CHECK_EQ(p.op[4].depth[1], 71);
    CHECK_EQ(p.op[4].curve[0], 0);
    CHECK_EQ(p.op[4].curve[1], 3);
    CHECK_EQ(p.op[4].rate_scale, 0);
    CHECK_EQ(p.op[4].detune, 7);
    CHECK_EQ(p.op[4].amp_sens, 0);
    CHECK_EQ(p.op[4].vel, 0);
    CHECK_EQ(p.op[4].out, 72);
    CHECK_EQ(p.op[4].fixed, 0);
    CHECK_EQ(p.op[4].coarse, 31);
    CHECK_EQ(p.op[4].fine, 73);

    CHECK_EQ(p.op[3].out, 4);
    CHECK_EQ(p.op[2].out, 3);
    CHECK_EQ(p.op[1].out, 2);
    CHECK_EQ(p.op[1].detune, -7);

    CHECK_EQ(p.op[0].brk, 39);
    CHECK_EQ(p.op[0].depth[0], 7);
    CHECK_EQ(p.op[0].depth[1], 8);
    CHECK_EQ(p.op[0].curve[0], 3);
    CHECK_EQ(p.op[0].curve[1], 0);
    CHECK_EQ(p.op[0].rate_scale, 7);
    CHECK_EQ(p.op[0].detune, 0);
    CHECK_EQ(p.op[0].amp_sens, 3);
    CHECK_EQ(p.op[0].vel, 7);
    CHECK_EQ(p.op[0].out, 99);
    CHECK_EQ(p.op[0].fixed, 0);
    CHECK_EQ(p.op[0].coarse, 1);
    CHECK_EQ(p.op[0].fine, 99);

    /* its neighbours are the zeros around it */
    CHECK(syx_patch(&x, 8, &p));
    CHECK_EQ(p.algorithm, 1);
    CHECK_EQ(p.op[0].fine, 0);
    CHECK_EQ(p.op[0].detune, -7);
    CHECK(!strcmp(p.name, ""));
    CHECK(syx_patch(&x, 10, &p));
    CHECK_EQ(p.op[5].rate[0], 0);
}

/* Every number at the most a byte can say, and beyond: each comes out at
 * the most it may be. */
static void all_at_most(const fm_patch_t *p)
{
    CHECK(fm_patch_ok(p));
    CHECK_EQ(p->algorithm, 32);
    CHECK_EQ(p->feedback, 7);
    CHECK_EQ(p->key_sync, 1);
    CHECK_EQ(p->transpose, 48);
    CHECK_EQ(p->lfo_speed, 99);
    CHECK_EQ(p->lfo_delay, 99);
    CHECK_EQ(p->lfo_pitch, 99);
    CHECK_EQ(p->lfo_amp, 99);
    CHECK_EQ(p->lfo_sync, 1);
    CHECK_EQ(p->lfo_wave, 5);
    CHECK_EQ(p->pitch_sens, 7);
    for (int i = 0; i < 4; i++) {
        CHECK_EQ(p->pitch_rate[i], 99);
        CHECK_EQ(p->pitch_level[i], 99);
    }
    for (int k = 0; k < FM_OPS; k++) {
        const fm_op_patch_t *o = &p->op[k];

        for (int i = 0; i < 4; i++) {
            CHECK_EQ(o->rate[i], 99);
            CHECK_EQ(o->level[i], 99);
        }
        CHECK_EQ(o->out, 99);
        CHECK_EQ(o->vel, 7);
        CHECK_EQ(o->rate_scale, 7);
        CHECK_EQ(o->fixed, 1);
        CHECK_EQ(o->coarse, 31);
        CHECK_EQ(o->fine, 99);
        CHECK_EQ(o->detune, 7);
        CHECK_EQ(o->press, 0);
        CHECK_EQ(o->brk, 99);
        CHECK_EQ(o->depth[0], 99);
        CHECK_EQ(o->depth[1], 99);
        CHECK_EQ(o->curve[0], 3);
        CHECK_EQ(o->curve[1], 3);
        CHECK_EQ(o->amp_sens, 3);
    }
    CHECK(!strcmp(p->name, ""));
}

static void numbers_out_of_range(void)
{
    static const uint8_t fills[2] = {0x7F, 0xFF};   /* the eighth bit is not looked at */

    for (int f = 0; f < 2; f++) {
        fm_patch_t p;
        syx_t x;

        memset(data, fills[f], sizeof data);
        CHECK_EQ(message(file, data, BANK_BYTES, 0), BANK_FILE);
        CHECK_EQ(syx_find(&x, file, BANK_FILE), BANK_FILE);
        for (int n = 0; n < SYX_BANK; n += 31) {
            CHECK(syx_patch(&x, n, &p));
            all_at_most(&p);
        }
        CHECK_EQ(message(file, data, VOICE_BYTES, 0), VOICE_FILE);
        CHECK_EQ(syx_find(&x, file, VOICE_FILE), VOICE_FILE);
        CHECK(syx_patch(&x, 0, &p));
        all_at_most(&p);
    }

    /* one number at a time, in a voice by itself: a byte to a number */
    seed = 11;
    for (int at = 0; at < 145; at++) {
        fm_patch_t p, q;
        syx_t x;

        any_voice();
        CHECK_EQ(syx_find(&x, file, VOICE_FILE), VOICE_FILE);
        CHECK(syx_patch(&x, 0, &p));
        for (unsigned b = 0; b < 256; b += 1 + rnd(9)) {
            file[6 + at] = (uint8_t)b;
            CHECK(syx_patch(&x, 0, &q));
            CHECK(fm_patch_ok(&q));
            /* in its range it is itself; over it, as if it were the most */
            file[6 + at] = (uint8_t)(b & 127);
            CHECK(syx_patch(&x, 0, &p));
            if (!fm_patch_ok(&p) || memcmp(&p, &q, sizeof p))
                CHECK(false);
        }
    }
}

static void names(void)
{
    static const struct {
        const char *in, *out;
    } t[] = {
        {"E.PIANO 1 ", "E.PIANO 1"},
        {"  PIANO   ", "PIANO"},
        {"TENLETTERS", "TENLETTERS"},
        {"         X", "X"},
        {"X         ", "X"},
        {"          ", ""},
        {"A        B", "A        B"},
        {"\x01\x02 AB\x7F \x1F\x00\x00", "AB"},       /* what is no character, at the ends */
        {"A\x01" "B\x7F" "C\x1F" "D\x0A" "E~", "A B C D E~"},   /* and in the middle */
        {"\xC1\xC2\xC3 \xA0\xFF\x81 \xD8\xD9", "ABC     XY"},   /* the eighth bit */
        {"{|}~!\"#$%&", "{|}~!\"#$%&"},
    };

    for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++) {
        fm_patch_t p;
        syx_t x;

        memset(data, 0, sizeof data);
        memcpy(data + 31 * 128 + 118, t[i].in, 10);
        CHECK_EQ(message(file, data, BANK_BYTES, 0), BANK_FILE);
        CHECK_EQ(syx_find(&x, file, BANK_FILE), BANK_FILE);
        memset(&p, 0xAA, sizeof p);
        CHECK(syx_patch(&x, 31, &p));
        CHECK(!strcmp(p.name, t[i].out));

        memset(data, 0, VOICE_BYTES);
        memcpy(data + 145, t[i].in, 10);
        CHECK_EQ(message(file, data, VOICE_BYTES, 0), VOICE_FILE);
        CHECK_EQ(syx_find(&x, file, VOICE_FILE), VOICE_FILE);
        memset(&p, 0xAA, sizeof p);
        CHECK(syx_patch(&x, 0, &p));
        CHECK(!strcmp(p.name, t[i].out));
    }
}

/* The checksum is looked at and said, and the voices are read whatever it
 * is. */
static void checksums(void)
{
    for (int kind = 0; kind < 2; kind++) {
        const size_t count = kind ? VOICE_BYTES : BANK_BYTES;
        fm_patch_t got;
        syx_t x;

        seed = 5 + (uint32_t)kind;
        if (kind)
            any_voice();
        else
            any_bank();

        /* every sum there can be */
        for (unsigned s = 0; s < 128; s++) {
            const uint8_t right = file[6 + count];

            file[6 + count] = (uint8_t)s;
            CHECK_EQ(syx_find(&x, file, count + 8), count + 8);
            CHECK_EQ(x.sum, s == right ? SYX_SUM_OK : SYX_SUM_BAD);
            file[6 + count] = right;
        }
        /* a byte of the voices changed */
        file[6 + count / 2] ^= 1;
        CHECK_EQ(syx_find(&x, file, count + 8), count + 8);
        CHECK_EQ(x.sum, SYX_SUM_BAD);
        file[6 + count / 2] ^= 1;
        CHECK_EQ(syx_find(&x, file, count + 8), count + 8);
        CHECK_EQ(x.sum, SYX_SUM_OK);
        /* the eighth bit of a byte is not in the sum */
        file[6 + 3] |= 128;
        CHECK_EQ(syx_find(&x, file, count + 8), count + 8);
        CHECK_EQ(x.sum, SYX_SUM_OK);
        file[6 + 3] &= 127;

        /* a wrong sum, and the voices are read all the same */
        file[6 + count] ^= 64;
        CHECK_EQ(syx_find(&x, file, count + 8), count + 8);
        CHECK_EQ(x.sum, SYX_SUM_BAD);
        for (int n = 0; n < x.voices; n++) {
            CHECK(syx_patch(&x, n, &got));
            check_patch(&got, &want[n]);
        }
        file[6 + count] ^= 64;

        /* the file ends without F7: nothing is missed */
        CHECK_EQ(syx_find(&x, file, count + 7), count + 7);
        CHECK_EQ(x.sum, SYX_SUM_OK);
        /* it ends without the checksum too */
        CHECK_EQ(syx_find(&x, file, count + 6), count + 6);
        CHECK_EQ(x.sum, SYX_SUM_NONE);
        CHECK(syx_patch(&x, x.voices - 1, &got));
        check_patch(&got, &want[x.voices - 1]);
        /* F7 where the checksum should be */
        file[6 + count] = 0xF7;
        CHECK_EQ(syx_find(&x, file, count + 8), count + 7);
        CHECK_EQ(x.sum, SYX_SUM_NONE);
        /* and something else after a checksum */
        file[6 + count] = 0;
        file[7 + count] = 0x33;
        CHECK_EQ(syx_find(&x, file, count + 8), count + 7);
    }
}

static const syx_t untouched = {.data = NULL, .voices = -5, .size = -6, .sum = SYX_SUM_BAD};

static void nothing_found(const uint8_t *bytes, size_t len)
{
    syx_t x = untouched;

    CHECK_EQ(syx_find(&x, bytes, len), 0);
    CHECK(x.data == untouched.data && x.voices == untouched.voices &&
          x.size == untouched.size && x.sum == untouched.sum);
}

/* What is not a DX7's voices is not taken for them. */
static void not_voices(void)
{
    uint8_t *exact;

    nothing_found(file, 0);
    nothing_found(NULL, 0);

    for (int kind = 0; kind < 2; kind++) {
        const size_t count = kind ? VOICE_BYTES : BANK_BYTES;
        static const struct {
            int     at;
            uint8_t byte;
        } wrong[] = {
            {0, 0xF7}, {0, 0x70}, {1, 0x42}, {1, 0x44}, {2, 0x10}, {2, 0x7F}, {2, 0xF0},
            {3, 0x01}, {3, 0x02}, {3, 0x08}, {4, 0x21}, {4, 0x00}, {4, 0x02}, {5, 0x01},
            {5, 0x1C}, {5, 0x1A},
        };

        seed = 21 + (uint32_t)kind;
        if (kind)
            any_voice();
        else
            any_bank();

        /* the file ends before the voices do: every length there is */
        for (size_t len = 0; len < count + 6; len++) {
            exact = malloc(len ? len : 1);
            memcpy(exact, file, len);
            nothing_found(exact, len);
            free(exact);
        }
        /* a byte of what stands before the voices is another */
        for (unsigned i = 0; i < sizeof wrong / sizeof wrong[0]; i++) {
            const uint8_t right = file[wrong[i].at];

            file[wrong[i].at] = wrong[i].byte;
            nothing_found(file, count + 8);
            file[wrong[i].at] = right;
        }
        /* any of the 16 channels will do */
        for (unsigned channel = 0; channel < 16; channel++) {
            syx_t x;

            file[2] = (uint8_t)channel;
            CHECK_EQ(syx_find(&x, file, count + 8), count + 8);
        }
    }

    /* 32 voices are not one voice, nor the other way round */
    any_bank();
    file[3] = 0x00;
    nothing_found(file, BANK_FILE);
    any_voice();
    file[4] = 0x20;
    file[5] = 0x00;
    nothing_found(file, VOICE_FILE);
}

/* 4096 bytes and nothing else: 32 voices. */
static void voices_with_nothing_around(void)
{
    fm_patch_t got;
    syx_t x;

    seed = 31;
    any_bank();
    CHECK_EQ(syx_find(&x, data, BANK_BYTES), BANK_BYTES);
    CHECK(x.data == data);
    CHECK_EQ(x.voices, 32);
    CHECK_EQ(x.size, 128);
    CHECK_EQ(x.sum, SYX_SUM_NONE);
    for (int n = 0; n < SYX_BANK; n++) {
        CHECK(syx_patch(&x, n, &got));
        check_patch(&got, &want[n]);
    }
    /* not a byte more or less */
    memcpy(file, data, BANK_BYTES);
    file[BANK_BYTES] = 0;
    nothing_found(file, BANK_BYTES - 1);
    nothing_found(file, BANK_BYTES + 1);
    /* and not what a DX7 sent, cut off at that length */
    CHECK_EQ(message(file, data, BANK_BYTES, 0), BANK_FILE);
    nothing_found(file, BANK_BYTES);
}

/* A file with more in it than one lot of voices: each call finds the next. */
static void one_after_another(void)
{
    static uint8_t all[64 + 2 * VOICE_FILE + 7 + 2 * BANK_FILE + 6 + 300];
    static fm_patch_t wanted[2 + 2 * SYX_BANK];
    size_t len = 0, at = 0, used;
    int found = 0, n = 0;
    syx_t x;

    seed = 41;
    /* what another instrument sent, then a DX7 something that is no voice */
    memcpy(all, "\xF0\x41\x10\x16\x12\x00\xF7\xF0\x43\x00\x01\x00\x02\x11\x22\x4D\xF7", 17);
    len = 17;
    any_voice();
    wanted[0] = want[0];
    memcpy(all + len, file, VOICE_FILE);
    len += VOICE_FILE;
    memcpy(all + len, "between", 7);
    len += 7;
    for (int b = 0; b < 2; b++) {
        any_bank();
        memcpy(&wanted[1 + SYX_BANK * b], want, sizeof want);
        memcpy(all + len, file, BANK_FILE);
        len += BANK_FILE;
    }
    /* the first bytes of 32 voices that do not follow, a voice that does,
     * and the beginning of 32 that the file ends in */
    memcpy(all + len, file, 6);
    len += 6;
    any_voice();
    wanted[1 + 2 * SYX_BANK] = want[0];
    memcpy(all + len, file, VOICE_FILE);
    len += VOICE_FILE;
    any_bank();
    memcpy(all + len, file, 300);
    len += 300;

    while ((used = syx_find(&x, all + at, len - at)) != 0) {
        static const size_t ends[4] = {17 + VOICE_FILE, 17 + VOICE_FILE + 7 + BANK_FILE,
                                       17 + VOICE_FILE + 7 + 2 * BANK_FILE,
                                       17 + VOICE_FILE + 7 + 2 * BANK_FILE + 6 + VOICE_FILE};

        CHECK(found < 4);
        if (found >= 4)
            break;
        at += used;
        CHECK_EQ(at, ends[found]);
        CHECK_EQ(x.voices, found == 1 || found == 2 ? 32 : 1);
        CHECK_EQ(x.sum, SYX_SUM_OK);
        for (int i = 0; i < x.voices; i++) {
            fm_patch_t got;

            CHECK(syx_patch(&x, i, &got));
            check_patch(&got, &wanted[n++]);
        }
        found++;
    }
    CHECK_EQ(found, 4);
    CHECK_EQ(n, 2 + 2 * SYX_BANK);
}

/* Whatever is in a file, nothing is read outside it (the buffers here are
 * as long as the file and no longer, and the address sanitizer sees to the
 * rest), and every patch that comes out is one the instrument takes. */
static void anything_at_all(void)
{
    static synth_t synth;
    static float left[64], right[64];
    long voices = 0, files = 0;

    CHECK(synth_init(&synth, 48000.0f));
    for (seed = 77; files < 3000; files++) {
        size_t len, at = 0, used;
        uint8_t *f;
        syx_t x;
        const unsigned how = rnd(6);

        if (how < 2) {              /* what a DX7 sends, with bytes of it changed */
            if (how)
                any_voice();
            else
                any_bank();
            len = how ? VOICE_FILE : BANK_FILE;
            f = malloc(len);
            memcpy(f, file, len);
            for (unsigned i = rnd(40); i > 0; i--)
                f[rnd((unsigned)len)] = (uint8_t)rnd(256);
            if (rnd(3) == 0)
                len -= rnd(12);
        } else if (how < 5) {       /* anything, with a beginning somewhere in it */
            static const uint8_t heads[2][6] = {{0xF0, 0x43, 0x00, 0x09, 0x20, 0x00},
                                                {0xF0, 0x43, 0x05, 0x00, 0x01, 0x1B}};

            len = 1 + rnd(how == 2 ? 9000 : 400);
            f = malloc(len);
            for (size_t i = 0; i < len; i++)
                f[i] = (uint8_t)rnd(256);
            for (unsigned i = rnd(4); i > 0; i--) {
                size_t where = rnd((unsigned)len);

                for (size_t k = 0; k < 6 && where + k < len; k++)
                    f[where + k] = heads[rnd(2)][k];
            }
        } else {                    /* 4096 bytes of anything */
            len = BANK_BYTES;
            f = malloc(len);
            for (size_t i = 0; i < len; i++)
                f[i] = (uint8_t)rnd(256);
        }

        while (at < len && (used = syx_find(&x, f + at, len - at)) != 0) {
            CHECK(used <= len - at);
            CHECK(x.voices == 1 || x.voices == 32);
            CHECK(x.data >= f + at && x.data + (size_t)x.voices * (size_t)x.size <= f + len);
            for (int n = 0; n < x.voices; n++) {
                fm_patch_t p;
                fm_program_t pr;

                CHECK(syx_patch(&x, n, &p));
                CHECK(fm_patch_ok(&p));
                CHECK(strlen(p.name) <= 10);
                CHECK(fm_program(&pr, &p, 48000.0f));
                voices++;
                /* now and then one is played */
                if (rnd(50) == 0) {
                    CHECK(synth_patch(&synth, &p));
                    synth_note_on(&synth, 1, 20.0f + (float)rnd(90), 100.0f);
                    for (int i = 0; i < 20; i++) {
                        synth_render(&synth, left, right, 64);
                        for (int k = 0; k < 64; k++)
                            CHECK(left[k] >= -1.0f && left[k] <= 1.0f);
                    }
                    synth_all_off(&synth);
                }
            }
            at += used;
        }
        free(f);
    }
    /* the files were not all thrown out */
    CHECK(voices > 10000);
}

int main(void)
{
    RUN(a_bank_of_32);
    RUN(a_voice_by_itself);
    RUN(bytes_written_out);
    RUN(numbers_out_of_range);
    RUN(names);
    RUN(checksums);
    RUN(not_voices);
    RUN(voices_with_nothing_around);
    RUN(one_after_another);
    RUN(anything_at_all);
    return T_DONE();
}
