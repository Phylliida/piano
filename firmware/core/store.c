#include "store.h"

#include "util.h"

static void head(uint8_t *out, uint32_t magic, uint16_t version)
{
    put32(out, magic);
    put16(out + 4, version);
    put16(out + 6, 0);
}

/* Is this a whole record of the kind, version and length wanted? */
static bool whole(const uint8_t *in, size_t len, uint32_t magic, uint16_t version, size_t want)
{
    if (in == NULL || len < want)
        return false;
    if (get32(in) != magic || get16(in + 4) != version)
        return false;
    return get32(in + want - 4) == crc32_ieee(in, want - 4);
}

void store_tile_pack(const tile_record_t *r, uint8_t out[STORE_TILE_LEN])
{
    uint8_t *p = out + STORE_HEAD_LEN;

    head(out, STORE_TILE_MAGIC, STORE_TILE_VERSION);
    for (unsigned i = 1; i <= TILE_PARAMS; i++, p += 4)
        put32(p, (uint32_t)r->param[i]);
    for (unsigned i = 0; i < KEYS_N; i++, p += 4) {
        put16(p, r->cal[i].rest);
        put16(p + 2, r->cal[i].bottom);
    }
    put32(p, crc32_ieee(out, STORE_TILE_LEN - 4));
}

bool store_tile_unpack(const uint8_t *in, size_t len, tile_record_t *r)
{
    const uint8_t *p = in + STORE_HEAD_LEN;

    if (!whole(in, len, STORE_TILE_MAGIC, STORE_TILE_VERSION, STORE_TILE_LEN))
        return false;
    r->param[0] = 0;
    for (unsigned i = 1; i <= TILE_PARAMS; i++, p += 4)
        r->param[i] = (int32_t)get32(p);
    for (unsigned i = 0; i < KEYS_N; i++, p += 4) {
        r->cal[i].rest = get16(p);
        r->cal[i].bottom = get16(p + 2);
    }
    return true;
}

void store_hub_pack(const hub_settings_t *s, uint8_t out[STORE_HUB_LEN])
{
    uint8_t *p = out + STORE_HEAD_LEN;

    head(out, STORE_HUB_MAGIC, STORE_HUB_VERSION);
    put16(p, (uint16_t)s->base);
    put16(p + 2, (uint16_t)s->step_a);
    put16(p + 4, (uint16_t)s->step_b);
    p[6] = s->channel;
    p[7] = s->aftertouch;
    put16(p + 8, s->vel1);
    put16(p + 10, s->vel127);
    p[12] = (uint8_t)s->bend;
    p[13] = s->pd_volts;
    put16(p + 14, s->divisions);
    put16(p + 16, s->period);
    p[18] = (uint8_t)s->tune;
    p[19] = s->mpe;
    p[20] = s->pitch_range;
    p[21] = s->at_from;
    put16(p + 22, s->plain_ma);
    put32(p + 24, crc32_ieee(out, STORE_HUB_LEN - 4));
}

bool store_hub_unpack(const uint8_t *in, size_t len, hub_settings_t *s)
{
    const uint8_t *p = in + STORE_HEAD_LEN;

    if (!whole(in, len, STORE_HUB_MAGIC, STORE_HUB_VERSION, STORE_HUB_LEN))
        return false;
    s->base = (int16_t)get16(p);
    s->step_a = (int16_t)get16(p + 2);
    s->step_b = (int16_t)get16(p + 4);
    s->channel = p[6];
    s->aftertouch = p[7];
    s->vel1 = get16(p + 8);
    s->vel127 = get16(p + 10);
    s->bend = (int8_t)p[12];
    s->pd_volts = p[13];
    s->divisions = get16(p + 14);
    s->period = get16(p + 16);
    s->tune = (int8_t)p[18];
    s->mpe = p[19];
    s->pitch_range = p[20];
    s->at_from = p[21];
    s->plain_ma = get16(p + 22);
    return true;
}
