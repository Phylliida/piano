#include "hub.h"

#include <string.h>

#define NO_NOTE        0xFFu
#define NO_CHAN        0xFFu
#define NO_TILE        0xFFu
#define FLASH_WAIT_MS  2000u    /* how long the port gets to write the settings */

/* ------------------------------------------------------------ console out --- */

static void out_put(hub_t *h, const char *s, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (h->out_count == HUB_OUT_LEN) {
            h->stats.out_lost += (uint32_t)(n - i);
            return;
        }
        h->out[(h->out_head + h->out_count) % HUB_OUT_LEN] = s[i];
        h->out_count++;
    }
}

void hub_print(hub_t *h, const char *f, ...)
{
    char buf[200];
    va_list ap;

    va_start(ap, f);
    size_t n = vfmt(buf, sizeof buf, f, ap);
    va_end(ap);
    out_put(h, buf, n);
}

void hub_say(hub_t *h, const char *f, ...)
{
    char buf[200];
    va_list ap;

    va_start(ap, f);
    size_t n = vfmt(buf, sizeof buf, f, ap);
    va_end(ap);
    out_put(h, buf, n);
    out_put(h, "\r\n", 2);
}

size_t hub_console_read(hub_t *h, uint8_t *buf, size_t max)
{
    size_t n = 0;

    while (n < max && h->out_count) {
        buf[n++] = (uint8_t)h->out[h->out_head];
        h->out_head = (uint16_t)((h->out_head + 1) % HUB_OUT_LEN);
        h->out_count--;
    }
    return n;
}

/* ------------------------------------------------------------------- MIDI --- */

/* `status` is the kind of message; it goes to channel `chan`, 0..15. */
static void midi_put(hub_t *h, uint8_t status, uint8_t chan, uint8_t d1, uint8_t d2)
{
    if (h->midi_count == HUB_MIDI_LEN) {
        h->stats.midi_lost++;
        return;
    }
    uint8_t *m = h->midi[(h->midi_head + h->midi_count) % HUB_MIDI_LEN];
    m[0] = (uint8_t)(status | chan);
    m[1] = d1;
    m[2] = d2;
    h->midi_count++;
}

bool hub_midi_get(hub_t *h, uint8_t msg[3])
{
    if (h->midi_count == 0)
        return false;
    memcpy(msg, h->midi[h->midi_head], 3);
    h->midi_head = (uint16_t)((h->midi_head + 1) % HUB_MIDI_LEN);
    h->midi_count--;
    return true;
}

/* Two keys can have the same note. The note sounds while either is down: a
 * second key strikes it again, and it stops when the last one lets go. */
static void note_start(hub_t *h, uint8_t note, uint8_t vel)
{
    if (h->held[note])
        midi_put(h, 0x80, h->set.channel, note, 64);
    if (h->held[note] < 0xFF)
        h->held[note]++;
    midi_put(h, 0x90, h->set.channel, note, vel);
}

static void note_stop(hub_t *h, uint8_t note, uint8_t vel)
{
    if (h->held[note] && --h->held[note] == 0)
        midi_put(h, 0x80, h->set.channel, note, vel);
}

static int tile_index(const hub_t *h, const hub_tile_t *t);

/* -------------------------------------------------------------------- MPE ---
 *
 * In MPE a note has a channel to itself while there are enough: one of the
 * zone's member channels, 2 to `mpe` + 1 as musicians count. Channel 1 is
 * the zone's master. A member channel's pitch bend then tunes one note,
 * and its pressure is one key's. DESIGN.md, "Notes". */

/* A registered parameter of a channel gets a value; and then no parameter
 * is chosen any more, so that a stray data entry changes nothing. `fine`:
 * the value's lower half is sent too, as 0, for a synth that would keep
 * an old one otherwise. */
static void midi_rpn(hub_t *h, uint8_t chan, uint8_t rpn, uint8_t value, bool fine)
{
    midi_put(h, 0xB0, chan, 100, rpn);
    midi_put(h, 0xB0, chan, 101, 0);
    midi_put(h, 0xB0, chan, 6, value);
    if (fine)
        midi_put(h, 0xB0, chan, 38, 0);
    midi_put(h, 0xB0, chan, 100, 127);
    midi_put(h, 0xB0, chan, 101, 127);
}

/* The MPE configuration message for the lower zone: so many member
 * channels under master channel 1. None: no zone, MPE is off. With "reset
 * all controllers" before it, as the specification's examples have it. */
static void midi_zone(hub_t *h, uint8_t members)
{
    midi_put(h, 0xB0, 0, 121, 0);
    midi_rpn(h, 0, 6, members, false);
}

void hub_midi_listener(hub_t *h)
{
    if (!h->set.mpe)
        return;
    midi_zone(h, h->set.mpe);
    for (uint8_t c = 1; c <= h->set.mpe; c++) {
        /* pitch bend sensitivity: so many semitones and no cents */
        midi_rpn(h, c, 0, h->set.pitch_range, true);
        midi_put(h, 0xB0, c, 123, 0);
    }
}

static void voices_reset(hub_t *h)
{
    memset(h->voice, 0, sizeof h->voice);
    for (int i = 0; i < NOTES_MPE_MAX; i++) {
        h->voice[i].note = NO_NOTE;
        h->voice[i].tile = NO_TILE;
        h->voice[i].bend = NOTES_BEND_NONE;
    }
    h->voice_seq = 0;
}

/* Does a key other than `but`'s `but_key` hold this note on this channel? */
static bool voice_shares(const hub_t *h, const hub_tile_t *but, uint8_t but_key, uint8_t chan,
                         uint8_t note)
{
    for (int i = 0; i < HUB_MAX_TILES; i++) {
        const hub_tile_t *t = &h->tile[i];

        for (uint8_t k = 0; t->used && k < KEYS_N; k++) {
            if (t->note[k] == note && t->chan[k] == chan && !(t == but && k == but_key))
                return true;
        }
    }
    return false;
}

/* The channel for a new note, as an index into h->voice. The best there
 * is, in this order:
 *   3  a free one that played this very note last (the latest such): so a
 *      note struck again does not sound twice while the old one dies away;
 *   2  a free one, the one that has been free longest;
 *   1  one with notes that has the pitch bend this note needs: they share
 *      it, and all of them are in tune. The one with the fewest notes, of
 *      those the one whose last note is oldest;
 *   0  one with notes and another bend. Its notes will have to end: a note
 *      out of tune is worse than a note cut short. Chosen as for 1. */
static int voice_choose(const hub_t *h, uint8_t note, uint16_t bend)
{
    int best = 0, best_rank = -1;

    for (int i = 0; i < h->set.mpe; i++) {
        const hub_voice_t *v = &h->voice[i], *b = &h->voice[best];
        int rank = v->count == 0 ? (v->note == note ? 3 : 2) : v->bend == bend ? 1 : 0;
        bool better;

        if (rank != best_rank)
            better = rank > best_rank;
        else if (rank == 3)
            better = v->seq > b->seq;
        else if (rank == 2)
            better = v->seq < b->seq;
        else
            better = v->count < b->count || (v->count == b->count && v->seq < b->seq);
        if (better) {
            best = i;
            best_rank = rank;
        }
    }
    return best;
}

/* End every note on a channel; their keys stay down and silent. */
static void voice_clear(hub_t *h, uint8_t chan)
{
    hub_voice_t *v = &h->voice[chan - 1];

    if (v->press)
        midi_put(h, 0xD0, chan, 0, 0);
    for (int i = 0; i < HUB_MAX_TILES; i++) {
        hub_tile_t *t = &h->tile[i];

        for (uint8_t k = 0; t->used && k < KEYS_N; k++) {
            uint8_t note = t->note[k];

            if (note == NO_NOTE || t->chan[k] != chan)
                continue;
            t->note[k] = NO_NOTE;
            if (!voice_shares(h, NULL, 0, chan, note))  /* one note off for two keys on a note */
                midi_put(h, 0x80, chan, note, 64);
        }
    }
    v->count = 0;
    v->press = 0;
    v->tile = NO_TILE;
}

/* A key's note begins: the channel's pitch bend first, so that the note
 * starts at its pitch, and no pressure left from a note before. */
static void voice_start(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t note, uint16_t bend,
                        uint8_t vel)
{
    uint8_t chan = (uint8_t)(voice_choose(h, note, bend) + 1);
    hub_voice_t *v = &h->voice[chan - 1];

    if (v->count && v->bend != bend)
        voice_clear(h, chan);
    else if (v->count && voice_shares(h, t, key, chan, note))
        midi_put(h, 0x80, chan, note, 64);      /* struck again, as without MPE */
    midi_put(h, 0xE0, chan, (uint8_t)(bend & 0x7Fu), (uint8_t)(bend >> 7));
    midi_put(h, 0xD0, chan, 0, 0);
    midi_put(h, 0x90, chan, note, vel);
    v->count++;
    v->note = note;
    v->bend = bend;
    v->press = 0;
    v->tile = (uint8_t)tile_index(h, t);
    v->key = key;
    v->seq = ++h->voice_seq;
    t->chan[key] = chan;
}

static bool voice_is(const hub_t *h, const hub_voice_t *v, const hub_tile_t *t, uint8_t key)
{
    return v->tile == tile_index(h, t) && v->key == key;
}

/* A key's note ends; t->note[key] still says which. */
static void voice_stop(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t vel)
{
    uint8_t chan = t->chan[key], note = t->note[key];
    hub_voice_t *v = &h->voice[chan - 1];

    if (voice_is(h, v, t, key)) {
        /* the pressure was this key's: none of it is left for the note's
         * end, or for the notes that share the channel */
        if (v->press)
            midi_put(h, 0xD0, chan, 0, 0);
        v->press = 0;
        v->tile = NO_TILE;
    }
    if (v->count < 2 || !voice_shares(h, t, key, chan, note))
        midi_put(h, 0x80, chan, note, vel);
    if (v->count)
        v->count--;
    if (v->count == 0)
        v->seq = ++h->voice_seq;
}

static int tile_index(const hub_t *h, const hub_tile_t *t)
{
    return (int)(t - h->tile);
}

/* ------------------------------------------------------------------ depth --- */

/* The `depth` stream. The hub keeps what each tile last said of each key,
 * and a mark on every depth the computer has not been told. A line goes
 * out whole or not at all, and only while it leaves the console
 * HUB_OUT_KEEP characters of room: a mark that has to wait stays, and what
 * is told in the end is the depth as it is by then. So the computer's
 * picture runs late when it reads slowly, and is never wrong for good. */
#define DEPTH_ENDS  10u     /* "depth 31" and the end of the line */
#define DEPTH_PAIR  7u      /* " 39 255" */

static void depth_set(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t d)
{
    if (t->depth[key] == d)
        return;
    t->deep = (uint8_t)(t->deep + (d != 0) - (t->depth[key] != 0));
    t->depth[key] = d;
    h->depth_new[tile_index(h, t)][key >> 3] |= (uint8_t)(1u << (key & 7));
    h->depth_due = true;
}

/* Nothing is known of this tile's keys any more: they count as up. */
static void depth_forget(hub_t *h, hub_tile_t *t)
{
    for (uint8_t k = 0; t->deep && k < KEYS_N; k++)
        depth_set(h, t, k, 0);
}

/* One line for the tile at place i. False: marks are left, for want of room. */
static bool depth_say(hub_t *h, int i)
{
    size_t taken = (size_t)h->out_count + HUB_OUT_KEEP + DEPTH_ENDS;
    size_t room = taken < HUB_OUT_LEN ? (HUB_OUT_LEN - taken) / DEPTH_PAIR : 0;
    uint8_t *mark = h->depth_new[i];
    uint8_t k = (uint8_t)(h->depth_from[i] % KEYS_N);
    bool any = false, all = true;

    for (uint8_t seen = 0; seen < KEYS_N; seen++, k = (uint8_t)((k + 1) % KEYS_N)) {
        if (!KEY_BIT(mark, k))
            continue;
        if (!room) {
            h->depth_from[i] = k;       /* this key first next time, so that none starves */
            all = false;
            break;
        }
        room--;
        if (!any)
            hub_print(h, "depth %d", i);
        any = true;
        hub_print(h, " %u %u", k, h->tile[i].depth[k]);
        mark[k >> 3] &= (uint8_t)~(1u << (k & 7));
    }
    if (any)
        hub_say(h, "%s", "");
    return all;
}

/* Tell the computer what there is room to tell. */
static void depth_run(hub_t *h)
{
    if (!h->stream_depth || !h->depth_due || h->bridging)
        return;
    h->depth_due = false;
    for (int n = 0; n < HUB_MAX_TILES; n++) {
        int i = (h->depth_next + n) % HUB_MAX_TILES;

        if (!depth_say(h, i)) {
            /* the place after it goes first next time, so that no tile starves */
            h->depth_next = (uint8_t)((i + 1) % HUB_MAX_TILES);
            h->depth_due = true;
            return;
        }
    }
}

void hub_depth_stream(hub_t *h, bool on)
{
    if (!h->stream_depth)
        memset(h->depth_new, 0, sizeof h->depth_new);   /* nobody was told anything */
    for (int i = 0; on && i < HUB_MAX_TILES; i++) {
        for (uint8_t k = 0; k < KEYS_N; k++) {
            if (h->tile[i].depth[k])
                h->depth_new[i][k >> 3] |= (uint8_t)(1u << (k & 7));
        }
    }
    h->stream_depth = on;
    h->depth_due = on;
}

/* ------------------------------------------------------------------- keys --- */

/* End the note a key started, where it started: whatever the settings say
 * by now. */
static void key_note_off(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t vel)
{
    if (t->note[key] == NO_NOTE)
        return;
    if (t->chan[key] == NO_CHAN)
        note_stop(h, t->note[key], vel);
    else
        voice_stop(h, t, key, vel);
    t->note[key] = NO_NOTE;
}

static void key_off(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t vel, uint16_t speed)
{
    int note = t->note[key] == NO_NOTE ? -1 : t->note[key];

    if (!KEY_BIT(t->on, key))
        return;
    t->on[key >> 3] &= (uint8_t)~(1u << (key & 7));
    key_note_off(h, t, key, vel);
    if (h->stream_events)
        hub_say(h, "ev %d %u off %u %d", tile_index(h, t), key, speed, note);
}

static void key_on(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t vel, uint16_t speed)
{
    uint16_t bend = NOTES_BEND_NONE;
    int note = -1;
    char at[16] = "";

    key_off(h, t, key, 64, 0);          /* if it was on, its note off was lost */

    if (t->placed)
        note = h->set.mpe ? notes_pitch(&h->set, t->u, t->v, key, &bend)
                          : notes_note(&h->set, t->u, t->v, key);
    t->on[key >> 3] |= (uint8_t)(1u << (key & 7));
    if (note >= 0 && h->set.mpe) {
        voice_start(h, t, key, (uint8_t)note, bend, vel);
    } else if (note >= 0) {
        t->chan[key] = NO_CHAN;
        note_start(h, (uint8_t)note, vel);
    }
    t->note[key] = note < 0 ? NO_NOTE : (uint8_t)note;
    if (!h->stream_events)
        return;
    /* Where the tile is as this key goes down, which is what its note was
     * made of: whoever makes a note of its own from the key (tools/play.py)
     * has the place the hub had, and not the one of its last `tiles`. */
    if (t->placed)
        fmt(at, sizeof at, " at %d,%d", t->u, t->v);
    /* in MPE, a note is its number, its channel and that channel's pitch bend */
    if (note >= 0 && h->set.mpe)
        hub_say(h, "ev %d %u on %u %d %u %u %u%s", tile_index(h, t), key, speed, note, vel,
                t->chan[key] + 1, bend, at);
    else
        hub_say(h, "ev %d %u on %u %d %u%s", tile_index(h, t), key, speed, note, vel, at);
}

/* A tile that is not heard any more: whatever its keys do now, nobody
 * knows. They count as up. */
static void release_tile(hub_t *h, hub_tile_t *t)
{
    for (uint8_t k = 0; k < KEYS_N; k++)
        key_off(h, t, k, 64, 0);
    memset(t->diff, 0, sizeof t->diff);
    depth_forget(h, t);
}

/* The keys stay down in the hub's books, as they are on the tiles: so STATE
 * finds nothing to put right, and a note stays off until its key is pressed
 * again. */
void hub_release_all(hub_t *h)
{
    for (int i = 0; i < HUB_MAX_TILES; i++) {
        hub_tile_t *t = &h->tile[i];
        for (uint8_t k = 0; t->used && k < KEYS_N; k++) {
            if (KEY_BIT(t->on, k))
                key_note_off(h, t, k, 64);
        }
    }
}

void hub_panic(hub_t *h)
{
    hub_release_all(h);
    /* nothing should be left; if the count is off, this puts it right */
    for (int n = 0; n < 128; n++) {
        if (h->held[n])
            midi_put(h, 0x80, h->set.channel, (uint8_t)n, 64);
        h->held[n] = 0;
    }
    for (int i = 0; i < NOTES_MPE_MAX; i++) {
        h->voice[i].count = 0;
        h->voice[i].press = 0;
        h->voice[i].tile = NO_TILE;
    }
    /* all notes off, for the synth's sake */
    midi_put(h, 0xB0, hub_midi_main(h), 123, 0);
    hub_midi_listener(h);
}

void hub_set(hub_t *h, const hub_settings_t *s)
{
    bool zone = s->mpe != h->set.mpe || (s->mpe && s->pitch_range != h->set.pitch_range);

    /* A zone that changes ends its notes at the synth, and with another
     * pitch bend range the notes that sound would move; and the note offs
     * of the one channel belong on the channel the notes are on. */
    if (zone || (!h->set.mpe && s->channel != h->set.channel))
        hub_release_all(h);
    h->set = *s;
    if (!zone)
        return;
    voices_reset(h);
    if (s->mpe)
        hub_midi_listener(h);
    else
        midi_zone(h, 0);
}

/* -------------------------------------------------------------- the table --- */

hub_tile_t *hub_find(hub_t *h, uint32_t id)
{
    for (int i = 0; i < HUB_MAX_TILES; i++) {
        if (h->tile[i].used && h->tile[i].id == id)
            return &h->tile[i];
    }
    return NULL;
}

static hub_tile_t *find_or_add(hub_t *h, uint32_t id)
{
    hub_tile_t *t = hub_find(h, id);

    if (t)
        return t;
    for (int i = 0; i < HUB_MAX_TILES; i++) {
        t = &h->tile[i];
        if (!t->used) {
            memset(t, 0, sizeof *t);
            t->used = true;
            t->id = id;
            t->parent = PORT_NONE;
            t->hops = 0xFF;
            memset(t->note, NO_NOTE, sizeof t->note);
            memset(t->chan, NO_CHAN, sizeof t->chan);
            h->grid_dirty = true;
            return t;
        }
    }
    return NULL;
}

uint32_t hub_root(const hub_t *h)
{
    const link_t *l = &h->node.port[0].link;

    return l->up && l->nbr_kind == KIND_TILE ? l->nbr_id : ID_NONE;
}

/* ------------------------------------------------------ frames from tiles --- */

static void on_note(hub_t *h, hub_tile_t *t, const uint8_t *b)
{
    uint8_t counter = b[0], key = b[1] & 0x7Fu;
    bool on = (b[1] & 0x80u) != 0;
    uint16_t speed = get16(b + 2);

    if (key >= KEYS_N)
        return;
    if (t->have_events) {
        int8_t d = (int8_t)(uint8_t)(counter - t->events);
        if (d <= 0) {
            /* this one, or a later one, was counted already */
            h->stats.notes_old++;
            return;
        }
        h->stats.notes_lost += (uint32_t)(d - 1);
    }
    t->have_events = true;
    t->events = counter;
    t->behind = 0;

    t->diff[key >> 3] &= (uint8_t)~(1u << (key & 7));
    if (on)
        key_on(h, t, key, notes_velocity(&h->set, speed), speed);
    else
        key_off(h, t, key, notes_velocity(&h->set, speed), speed);
}

/* STATE: what the tile holds on, every 100 ms. A key the hub has wrong in
 * two STATEs running is put right: that is what makes a lost NOTE harmless. */
static void on_state(hub_t *h, hub_tile_t *t, const uint8_t *b)
{
    uint8_t counter = b[0];

    if (!t->have_events) {
        t->have_events = true;
        t->events = counter;
    } else if ((int8_t)(uint8_t)(counter - t->events) < 0) {
        /* Older than notes already heard: it was overtaken on the way. If it
         * happens twice running, the tile started again and counts from 0. */
        if (++t->behind < 2)
            return;
        t->events = counter;
    }
    /* A counter ahead of the hub's does not move the hub's: the NOTE it
     * counts may still come, and is welcome. */
    t->behind = 0;

    for (uint8_t i = 0; i < HUB_KEY_BYTES; i++) {
        uint8_t d = b[1 + i] ^ t->on[i];
        uint8_t sure = d & t->diff[i];
        t->diff[i] = d & (uint8_t)~sure;
        for (uint8_t bit = 0; bit < 8 && sure; bit++) {
            uint8_t key = (uint8_t)(8 * i + bit);
            if (!((sure >> bit) & 1u) || key >= KEYS_N)
                continue;
            if ((b[1 + i] >> bit) & 1u) {
                h->stats.healed_on++;
                key_on(h, t, key, notes_velocity_mid(&h->set), 0);
            } else {
                h->stats.healed_off++;
                key_off(h, t, key, 64, 0);
            }
        }
    }
}

static void on_info(hub_t *h, hub_tile_t *t, const uint8_t *b, uint8_t n)
{
    bool moved = !t->have_info || t->cols != b[3] || t->rows != b[4];

    t->have_info = true;
    t->version = get16(b);
    t->flags = b[2];
    t->cols = b[3];
    t->rows = b[4];
    t->parent = b[5];
    t->hops = b[6];
    for (uint8_t p = 0; p < TILE_PORTS; p++) {
        uint32_t id = get32(b + 7 + 5 * p);
        uint8_t port = b[7 + 5 * p + 4];
        if (id != t->nbr_id[p] || port != t->nbr_port[p])
            moved = true;
        t->nbr_id[p] = id;
        t->nbr_port[p] = port;
    }
    t->uptime = get16(b + 27);
    t->crc_drops = get16(b + 29);
    t->queue_drops = get16(b + 31);
    t->have_rates = n >= INFO_LEN - UP_HEAD_LEN;
    t->rates = t->have_rates ? b[33] : 0;
    t->slow = t->have_rates ? b[34] : 0;
    if (moved)
        h->grid_dirty = true;
}

/* Aftertouch: polyphonic key pressure for the note; in MPE, where that is
 * not to be sent, the pressure of the note's channel, from the key whose
 * note is the channel's newest. */
static void aftertouch(hub_t *h, hub_tile_t *t, uint8_t key, uint8_t depth)
{
    uint8_t chan = t->chan[key], press = notes_pressure(&h->set, depth);

    if (chan == NO_CHAN) {
        midi_put(h, 0xA0, h->set.channel, t->note[key], press);
        return;
    }
    hub_voice_t *v = &h->voice[chan - 1];
    if (voice_is(h, v, t, key) && v->press != press) {
        midi_put(h, 0xD0, chan, press, 0);
        v->press = press;
    }
}

/* POS: how far down keys are. Aftertouch, if that is wanted; and kept, for
 * the `depth` stream. */
static void on_pos(hub_t *h, hub_tile_t *t, const uint8_t *b, uint8_t n)
{
    t->pos_heard = h->now;
    for (uint8_t i = 0; i + 1 < n; i += 2) {
        uint8_t key = b[i];
        if (key >= KEYS_N)
            continue;
        if (h->set.aftertouch && KEY_BIT(t->on, key) && t->note[key] != NO_NOTE)
            aftertouch(h, t, key, b[i + 1]);
        depth_set(h, t, key, b[i + 1]);
    }
}

static void on_raw(hub_t *h, hub_tile_t *t, const uint8_t *b, uint8_t n)
{
    if (h->stream_adc != t->id || n < 3 || n < 3 + 2 * b[2])
        return;
    hub_print(h, "adc %d %u %u", tile_index(h, t), b[0], b[1]);
    for (uint8_t i = 0; i < b[2]; i++)
        hub_print(h, " %u", get16(b + 3 + 2 * i));
    hub_say(h, "%s", "");
}

static void on_reply(hub_t *h, hub_tile_t *t, const uint8_t *b, uint8_t n)
{
    hub_job_t *j = &h->job;

    if (j->kind == JOB_NONE || !j->waiting || j->replied)
        return;
    if (j->target[j->at] != t->id || b[0] != j->counter)
        return;
    j->replied = true;
    j->took = since(h->now, j->first_sent);
    j->reply_len = (uint8_t)(n - 1 > (int)sizeof j->reply ? sizeof j->reply : n - 1u);
    memcpy(j->reply, b + 1, j->reply_len);
}

static void on_log(hub_t *h, hub_tile_t *t, const uint8_t *b, uint8_t n)
{
    char text[FRAME_MAX_PAYLOAD + 1];

    if (!h->stream_events)
        return;                 /* the hub says nothing unasked */
    for (uint8_t i = 0; i < n; i++)
        text[i] = b[i] >= 0x20 && b[i] < 0x7F ? (char)b[i] : '.';
    text[n] = 0;
    hub_say(h, "log %d %s", tile_index(h, t), text);
}

static void on_frame(void *ctx, uint8_t port, uint8_t type, const uint8_t *pl, uint8_t len,
                     uint32_t now)
{
    hub_t *h = ctx;
    uint32_t id = get32(pl);
    const uint8_t *b = pl + UP_HEAD_LEN;
    uint8_t n = (uint8_t)(len - UP_HEAD_LEN);

    (void)port;
    h->now = now;
    if (id == ID_NONE || id == ID_ALL || id == h->node.id)
        return;
    hub_tile_t *t = find_or_add(h, id);
    if (!t) {
        h->stats.no_room++;
        return;
    }
    t->last_heard = now;
    t->silent = false;

    switch (type) {
    case FT_NOTE:
        if (n >= NOTE_LEN - UP_HEAD_LEN)
            on_note(h, t, b);
        break;
    case FT_STATE:
        if (n >= STATE_LEN - UP_HEAD_LEN)
            on_state(h, t, b);
        break;
    case FT_INFO:
        if (n >= INFO_MIN_LEN - UP_HEAD_LEN)
            on_info(h, t, b, n);
        break;
    case FT_POS:
        on_pos(h, t, b, n);
        break;
    case FT_RAW:
        on_raw(h, t, b, n);
        break;
    case FT_REPLY:
        if (n >= 2)
            on_reply(h, t, b, n);
        break;
    case FT_LOG:
        on_log(h, t, b, n);
        break;
    default:
        break;
    }
}

/* ---------------------------------------------------------------- commands --- */

/* A counter for a new command: never the one this tile ran last, or it
 * would take the new command for a repeat. */
static uint8_t next_counter(hub_t *h, hub_tile_t *t)
{
    h->counter++;
    if (t) {
        if (t->have_counter && t->last_counter == h->counter)
            h->counter++;
        t->have_counter = true;
        t->last_counter = h->counter;
    } else {
        /* a command for everybody: tiles keep those counters apart */
        if (h->have_bcast && h->last_bcast == h->counter)
            h->counter++;
        h->have_bcast = true;
        h->last_bcast = h->counter;
    }
    return h->counter;
}

static void send_cmd(hub_t *h, uint32_t target, uint8_t counter, uint8_t op,
                     const uint8_t *arg, uint8_t arg_len)
{
    uint8_t pl[CMD_HEAD_LEN + sizeof h->job.arg];

    put32(pl, target);
    pl[4] = counter;
    pl[5] = op;
    if (arg_len)
        memcpy(pl + CMD_HEAD_LEN, arg, arg_len);
    node_send_down(&h->node, FT_CMD, pl, (uint8_t)(CMD_HEAD_LEN + arg_len));
}

void hub_broadcast(hub_t *h, uint8_t op, const uint8_t *arg, uint8_t arg_len)
{
    put32(h->bcast, ID_ALL);
    h->bcast[4] = next_counter(h, NULL);
    h->bcast[5] = op;
    if (arg_len)
        memcpy(h->bcast + CMD_HEAD_LEN, arg, arg_len);
    h->bcast_len = (uint8_t)(CMD_HEAD_LEN + arg_len);
    h->bcast_left = BCAST_REPEATS;
    h->bcast_next = h->now;
}

void hub_job_start(hub_t *h, uint8_t kind, uint8_t op, const uint8_t *arg, uint8_t arg_len)
{
    hub_job_t *j = &h->job;

    j->kind = kind;
    j->stage = STAGE_TILES;
    j->op = op;
    j->arg_len = arg_len;
    if (arg_len)
        memcpy(j->arg, arg, arg_len);
    j->at = 0;
    j->failed = 0;
    j->waiting = false;
}

static void job_finish(hub_t *h)
{
    hub_job_t *j = &h->job;

    if (j->failed == 0)
        hub_say(h, "ok");
    else
        hub_say(h, "error: %u failed", j->failed);
    j->kind = JOB_NONE;
}

/* The tiles are done: what else did the command want? */
static void job_after_tiles(hub_t *h, uint32_t now)
{
    hub_job_t *j = &h->job;

    if (j->then_quiet) {
        j->then_quiet = false;
        if (j->failed == 0) {
            uint8_t arg[2];
            put16(arg, j->quiet_ms);
            hub_broadcast(h, OP_QUIET, arg, sizeof arg);
            node_quiet(&h->node, j->quiet_ms, now);
            return;             /* back here when the copies have gone out */
        }
    }
    if (j->then_flash) {
        j->then_flash = false;
        j->stage = STAGE_FLASH;
        j->flash_done = false;
        j->sent_at = now;
        h->actions |= HUB_ACT_SAVE;
        return;
    }
    job_finish(h);
}

/* ---- `power cycle` ---- */

/* The tiles are about to lose their power: whatever the table says of them
 * is over. */
static void forget_tiles(hub_t *h)
{
    for (int i = 0; i < HUB_MAX_TILES; i++) {
        hub_tile_t *t = &h->tile[i];
        if (!t->used)
            continue;
        release_tile(h, t);
        t->used = false;
    }
    h->stream_adc = 0;
    h->grid_dirty = true;
}

void hub_power_cycle(hub_t *h, uint16_t ms)
{
    memset(&h->job, 0, sizeof h->job);
    hub_job_start(h, JOB_PLAIN, 0, NULL, 0);
    h->job.stage = STAGE_CHARGE;
    h->job.off_ms = ms;
}

static void cycle_step(hub_t *h, uint32_t now)
{
    hub_job_t *j = &h->job;
    const power_t *p = &h->power;

    switch (j->stage) {
    case STAGE_CHARGE:
        /* A blank tile comes back in its ROM only if its capacitor had the
         * time to fill (DESIGN.md, "What the board does"). */
        if (p->path == PWR_NONE) {
            hub_say(h, "power: the tiles' power went off");
            j->failed++;
            job_finish(h);
            return;
        }
        if (since(now, p->on_since) < HUB_CYCLE_CHARGE_MS)
            return;
        power_command(&h->power, PWR_CMD_OFF, now);
        forget_tiles(h);
        node_hush(&h->node, now);
        j->stage = STAGE_OFF;
        j->sent_at = now;
        return;
    case STAGE_OFF:
        if (since(now, j->sent_at) < j->off_ms)
            return;
        power_command(&h->power, PWR_CMD_AUTO, now);
        j->stage = STAGE_BACK;
        j->sent_at = now;
        return;
    default:
        if (p->path != PWR_NONE && since(now, p->on_since) >= HUB_CYCLE_BACK_MS) {
            job_finish(h);
        } else if (since(now, j->sent_at) >= HUB_CYCLE_WAIT_MS) {
            hub_say(h, "power: did not come back");
            j->failed++;
            job_finish(h);
        }
        return;
    }
}

/* One step of the job. True if the next step can follow at once. */
static bool job_step(hub_t *h, uint32_t now)
{
    hub_job_t *j = &h->job;

    if (j->kind == JOB_NONE || h->bcast_left)
        return false;

    if (j->stage >= STAGE_CHARGE) {
        cycle_step(h, now);
        return false;
    }
    if (j->stage == STAGE_FLASH) {
        if (!j->flash_done && since(now, j->sent_at) < FLASH_WAIT_MS)
            return false;
        if (!j->flash_done || !j->flash_ok) {
            hub_say(h, "hub: flash failed");
            j->failed++;
        }
        job_finish(h);
        return false;
    }

    if (j->at >= j->ntargets) {
        job_after_tiles(h, now);
        return false;
    }

    hub_tile_t *t = hub_find(h, j->target[j->at]);
    if (!t) {
        hub_say(h, "tile %08x: gone", (unsigned)j->target[j->at]);
        j->failed++;
        j->waiting = false;
        j->at++;
        return true;
    }
    if (!j->waiting) {
        j->counter = next_counter(h, t);
        j->tries = 1;
        j->waiting = true;
        j->replied = false;
        j->first_sent = j->sent_at = now;
        send_cmd(h, t->id, j->counter, j->op, j->arg, j->arg_len);
        return false;
    }
    if (j->replied) {
        if (j->reply[0] != ST_OK)
            j->failed++;
        console_reply(h, t, j->reply[0], j->reply + 1, (uint8_t)(j->reply_len - 1));
        j->waiting = false;
        j->at++;
        return true;
    }
    if (since(now, j->sent_at) >= CMD_RETRY_MS) {
        if (j->tries >= CMD_TRIES) {
            hub_say(h, "tile %d: no answer", tile_index(h, t));
            h->stats.no_answer++;
            j->failed++;
            j->waiting = false;
            j->at++;
            return true;
        }
        j->tries++;
        j->sent_at = now;
        send_cmd(h, t->id, j->counter, j->op, j->arg, j->arg_len);
    }
    return false;
}

/* ---------------------------------------------------------------- hardware --- */

unsigned hub_actions(hub_t *h)
{
    unsigned a = h->actions;

    h->actions = 0;
    return a;
}

void hub_save_image(const hub_t *h, uint8_t out[STORE_HUB_LEN])
{
    store_hub_pack(&h->set, out);
}

void hub_save_done(hub_t *h, bool ok)
{
    if (h->job.kind != JOB_NONE && h->job.stage == STAGE_FLASH) {
        h->job.flash_done = true;
        h->job.flash_ok = ok;
    }
}

void hub_bridge_end(hub_t *h, uint32_t now)
{
    if (!h->bridging)
        return;
    h->bridging = false;
    h->line_len = 0;
    h->line_over = false;
    node_resume(&h->node, now);
}

/* ------------------------------------------------------------- the program --- */

void hub_init(hub_t *h, const uint8_t uid[12], const uint8_t *record, size_t record_len,
              uint32_t now)
{
    hub_settings_t s;

    memset(h, 0, sizeof *h);
    node_init(&h->node, KIND_HUB, 1, id_from_uid(uid), on_frame, h, now);
    settings_default(&h->set);
    if (store_hub_unpack(record, record_len, &s) && settings_ok(&s))
        h->set = s;
    voices_reset(h);
    power_init(&h->power, h->set.pd_volts, h->set.plain_ma, now);
    h->now = now;
    h->started = now;
    /* Tiles forget the last hub's counters before this one's first beacon;
     * starting somewhere random is for the tile that did not. */
    h->counter = (uint8_t)rng_next(&h->node.rng);
    fw_init(&h->fw, NULL, KIND_HUB, FW_NO_SLOT);
}

void hub_set_flash(hub_t *h, const fw_flash_t *flash, uint8_t slot)
{
    fw_init(&h->fw, flash, KIND_HUB, slot);
}

void hub_rx(hub_t *h, const uint8_t *data, size_t len, uint32_t now)
{
    h->now = now;
    if (!h->bridging)
        node_rx(&h->node, 0, data, len, now);
}

void hub_tick(hub_t *h, uint32_t now)
{
    h->now = now;
    node_tick(&h->node, now);
    if (h->node.changed) {
        h->node.changed = false;        /* another tile on the cable, or none */
        h->grid_dirty = true;
    }

    for (int i = 0; i < HUB_MAX_TILES; i++) {
        hub_tile_t *t = &h->tile[i];
        if (!t->used)
            continue;
        uint32_t age = since(now, t->last_heard);
        if (!t->silent && age >= TILE_SILENT_MS) {
            /* unplugged, most likely: no note may hang */
            t->silent = true;
            t->have_events = false;     /* it may come back as a tile that started again */
            t->behind = 0;
            h->stats.silent++;
            release_tile(h, t);
        }
        /* It sends no POS any more (`pos mode` 0 now, or it started again),
         * or three of its once-a-second rounds were lost in a row. */
        if (t->deep && since(now, t->pos_heard) >= POS_STALE_MS)
            depth_forget(h, t);
        if (age >= TILE_FORGET_MS) {
            release_tile(h, t);
            if (h->stream_adc == t->id)
                h->stream_adc = 0;
            t->used = false;
            h->grid_dirty = true;
        }
    }

    if (h->grid_dirty) {
        h->grid_dirty = false;
        grid_layout(h);
    }

    if (h->bcast_left && reached(now, h->bcast_next)) {
        node_send_down(&h->node, FT_CMD, h->bcast, h->bcast_len);
        h->bcast_left--;
        h->bcast_next = now + BCAST_GAP_MS;
    }
    while (job_step(h, now))
        ;
    depth_run(h);

    if (h->later && reached(now, h->later_at)) {
        h->actions |= h->later;
        h->later = 0;
    }

    /* A new program that nobody confirmed: the computer cannot talk to it,
     * or does not like what it sees. Back to the one before. */
    if (h->fw.trial && !h->trial_over && since(now, h->started) >= FW_TRIAL_MS) {
        h->trial_over = true;
        h->actions |= HUB_ACT_REBOOT;
    }
}
