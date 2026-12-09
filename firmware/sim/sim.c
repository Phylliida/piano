#include "sim.h"

#include "lut.h"

#include <string.h>

/* ------------------------------------------------------------------ nodes --- */

static sim_node_t *node_of(sim_t *s, int i)
{
    return i == SIM_HUB ? &s->hub.n : &s->tile[i].n;
}

static uint8_t ports_of(int i)
{
    return i == SIM_HUB ? 1 : TILE_PORTS;
}

static sim_port_t *port_of(sim_t *s, int i, uint8_t p)
{
    return i == SIM_HUB ? &s->hub.port[0] : &s->tile[i].port[p];
}

/* Its program runs: it has power, is not in its ROM, and did not hang. */
static bool running(const sim_node_t *n)
{
    return n->powered && !n->halted && n->act != SIM_ACT_HANG;
}

static bool busy(const sim_t *s, const sim_node_t *n)
{
    return s->t < n->busy_until;
}

/* A tile whose ROM bootloader runs: that listens. */
static bool in_rom(const sim_t *s, int i)
{
    return i != SIM_HUB && s->tile[i].n.powered && s->tile[i].n.halted && !s->tile[i].n.dead;
}

/* The tiles' power goes through the hub, and the hub's switches are off:
 * its program does not run, or has not switched one on. */
static bool hub_dark(const sim_t *s)
{
    return s->hub_feeds && (!running(&s->hub.n) || !s->hub.fed);
}

/* ---- a tile's BOOT0 ----
 *
 * What is in the capacitor, in units that make whole numbers of it: with
 * power it gains BOOT0_UP a step, without it loses BOOT0_DOWN. */
#define BOOT0_UP    ((uint32_t)SIM_BOOT0_KEEP_MS)
#define BOOT0_DOWN  ((uint32_t)(SIM_BOOT0_FULL_MS - SIM_BOOT0_HIGH_MS))
#define BOOT0_HIGH  ((uint32_t)SIM_BOOT0_HIGH_MS * SIM_STEPS_PER_MS * BOOT0_UP)
#define BOOT0_FULL  ((uint32_t)SIM_BOOT0_FULL_MS * SIM_STEPS_PER_MS * BOOT0_UP)

static bool boot0_high(const sim_t *s, int i)
{
    return i != SIM_HUB && s->tile[i].n.boot0 >= BOOT0_HIGH;
}

bool sim_boot0(const sim_t *s, int tile)
{
    return boot0_high(s, tile);
}

static void boot0_low(sim_node_t *n)
{
    n->boot0_low = true;
    n->boot0 = 0;
}

static void boot0_step(sim_t *s, int i)
{
    sim_node_t *n = &s->tile[i].n;

    if (n->boot0_low)
        n->boot0 = 0;
    else if (n->off || hub_dark(s))
        n->boot0 = n->boot0 > BOOT0_DOWN ? n->boot0 - BOOT0_DOWN : 0;
    else if (n->boot0 < BOOT0_FULL)
        n->boot0 += BOOT0_UP;
}

static uint32_t local_ms(const sim_t *s, const sim_node_t *n)
{
    return (uint32_t)((s->t + n->phase) / SIM_STEPS_PER_MS) + n->clock;
}

uint32_t sim_now(const sim_t *s, int node)
{
    return local_ms(s, node == SIM_HUB ? &s->hub.n : &s->tile[node].n);
}

static void ports_clear(sim_t *s, int i)
{
    for (uint8_t p = 0; p < ports_of(i); p++) {
        sim_port_t *sp = port_of(s, i, p);
        sp->swapped = false;
        sp->baud = rate_baud(RATE_BASE);
        sp->parity = 'n';
        sp->junk = 0;
        sp->tx.len = sp->tx.sent = 0;
        sp->rx_len = 0;
    }
}

/* ---- the program flash ---- */

/* The node's program stands still for this long, after whatever it stands
 * still for already. */
static void flash_takes(sim_node_t *n, uint32_t steps)
{
    const sim_t *s = n->sim;

    n->busy_until = (busy(s, n) ? n->busy_until : s->t) + steps;
    n->flashing = true;
}

static bool chip_erase(void *ctx, uint32_t addr)
{
    sim_node_t *n = ctx;
    fw_flash_t f = flashsim_flash(&n->chip);

    flash_takes(n, SIM_FLASH_MS * SIM_STEPS_PER_MS);
    return f.erase(f.ctx, addr);
}

static bool chip_program(void *ctx, uint32_t addr, const uint8_t *data, uint32_t len)
{
    sim_node_t *n = ctx;
    fw_flash_t f = flashsim_flash(&n->chip);

    flash_takes(n, len / 4u * SIM_WORD_STEPS);
    return f.program(f.ctx, addr, data, len);
}

/* As the node comes from the factory: the bootloader, a program in slot A,
 * the rest erased. */
static void factory(sim_node_t *n, uint8_t kind, uint8_t act)
{
    uint8_t image[SIM_FACTORY_LEN];

    /* nothing here draws from the simulator's own random numbers */
    flashsim_init(&n->chip, get32(n->uid));
    flashsim_boot(&n->chip, FLASHSIM_BOOT_LEN, get32(n->uid + 8));
    flashsim_image(image, sizeof image, kind, FW_SLOT_A,
                   act == SIM_ACT_OLD ? SIM_OLD_VERSION : FW_VERSION, act, get32(n->uid + 4));
    flashsim_put(&n->chip, FW_SLOT_A, image, sizeof image);
}

/* The program from before the two rates never offers the faster one. */
static void old_program(sim_t *s, int i)
{
    if (i == SIM_HUB) {
        s->hub.h.node.port[0].link.rate_max = RATE_BASE;
        return;
    }
    for (uint8_t p = 0; p < TILE_PORTS; p++)
        s->tile[i].t.node.port[p].link.rate_max = RATE_BASE;
}

static void stop(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);

    if (n->saving)
        n->have_flash = false;  /* cut off half way: the sector is erased or half written */
    if (n->flashing && busy(s, n))
        flashsim_cut(&n->chip); /* likewise what the program flash was doing */
    n->powered = false;
    n->halted = n->dead = false;
    n->boot0_low = false;       /* a chip that does not run holds no pin */
    n->saving = false;
    n->flashing = false;
    n->busy_until = 0;
    n->boot_at = 0;
    n->wdt_at = 0;
    ports_clear(s, i);
    if (i == SIM_HUB) {
        s->hub.fed = false;     /* the board's pull-downs have the two switches */
        sim_bridge(s, false);
    }
}

/* The chip runs, and nothing of ours yet. */
static void fresh(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);

    n->powered = true;
    n->halted = n->dead = false;
    n->boot_at = 0;
    n->busy_until = 0;
    n->saving = false;
    n->flashing = false;
    n->wdt_at = 0;
    n->act = SIM_ACT_RUN;
    ports_clear(s, i);
}

/* The ROM bootloader has just started. */
static void rom_begin(sim_node_t *n)
{
    n->rom.mem = n->chip.mem;
    romsim_restart(&n->rom);
    n->rom_port = PORT_NONE;    /* (steer is the board's, and stays) */
}

static void rom_start(sim_t *s, int i)
{
    fresh(s, i);
    node_of(s, i)->halted = true;
    rom_begin(node_of(s, i));
}

/* Is there something at the start of the flash that a chip can start? The
 * two words it starts from, as core/clone.c wants them of a bootloader. */
static bool has_boot(const sim_node_t *n)
{
    uint32_t stack = get32(n->chip.mem), start = get32(n->chip.mem + 4);

    return stack > FW_RAM_BASE && stack <= FW_RAM_END && stack % 4u == 0 && (start & 1u) &&
           start - 1u >= FW_FLASH_BASE + 8u && start - 1u < FW_FLASH_BASE + FW_BOOT_LEN;
}

/* The chip starts what is at the beginning of its flash, out of a reset
 * with BOOT0 low or because its ROM was told to go there. That is the
 * bootloader (boot/main.c), which picks a program; and the program starts
 * from the settings in flash if there is a record, with a clock that starts
 * anywhere. */
static void flash_start(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);
    fw_flash_t chip = flashsim_flash(&n->chip);
    fw_flash_t flash = { n->chip.mem, n, chip_erase, chip_program };

    fresh(s, i);
    n->slot = FW_NO_SLOT;
    n->trial = false;
    if (!has_boot(n)) {
        n->halted = n->dead = true;     /* whatever the chip makes of erased flash */
        n->no_boot++;
        return;
    }

    /* BOOT0 high, and a tile's program is there: the ROM has just written
     * it. The bootloader empties the capacitor and has the watchdog start
     * the chip once more, before anything is written. */
    if (boot0_high(s, i) && fw_holds(n->chip.mem, KIND_TILE)) {
        stop(s, i);
        boot0_low(n);
        n->boot_at = s->t + (SIM_BOOT0_MS + SIM_BOOT_MS) * SIM_STEPS_PER_MS;
        return;
    }

    n->slot = fw_boot_choose(&chip, &n->trial);
    if (n->slot == FW_NO_SLOT) {
        rom_start(s, i);        /* no program: the ROM bootloader waits for one */
        n->no_program++;
        return;
    }
    if (i != SIM_HUB &&
        n->chip.mem[fw_slot_addr(n->slot) - FW_FLASH_BASE + FW_HEADER_AT + FW_H_KIND] == KIND_TILE)
        boot0_low(n);           /* a tile with a program never starts in its ROM */
    n->act = flashsim_act(&n->chip, n->slot);
    if (n->act == SIM_ACT_HANG) {
        if (n->trial)
            n->wdt_at = s->t + SIM_WDT_MS * SIM_STEPS_PER_MS;
        return;
    }
    n->clock = rng_next(&s->rng);
    if (s->wrap_ms)             /* its clock goes round to 0 this long after it starts */
        n->clock = 0u - s->wrap_ms - (uint32_t)(s->t / SIM_STEPS_PER_MS);
    n->phase = (uint8_t)rng_range(&s->rng, 0, SIM_STEPS_PER_MS - 1);

    if (i == SIM_HUB) {
        hub_init(&s->hub.h, n->uid, n->have_flash ? s->hub.flash : NULL,
                 n->have_flash ? STORE_HUB_LEN : 0, local_ms(s, n));
        hub_set_flash(&s->hub.h, &flash, n->slot);
        s->ntyped = 0;
        s->feed_at = s->t + SIM_FEED_MS * SIM_STEPS_PER_MS;
    } else {
        sim_tile_t *st = &s->tile[i];
        st->scan = 0;
        tile_init(&st->t, n->uid, n->have_flash ? st->flash : NULL,
                  n->have_flash ? STORE_TILE_LEN : 0, SIM_SCAN_HZ, local_ms(s, n));
        tile_set_flash(&st->t, &flash, n->slot);
    }
    if (n->act == SIM_ACT_OLD)
        old_program(s, i);
}

/* The chip comes out of a reset. BOOT0 high, and it is the ROM that runs,
 * whatever the flash holds. */
static void boot(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);

    n->boot0_low = false;
    if (boot0_high(s, i)) {
        rom_start(s, i);
        n->slot = FW_NO_SLOT;
        n->trial = false;
        n->boot0_roms++;
    } else {
        flash_start(s, i);
    }
}

static void reboot(sim_t *s, int i)
{
    stop(s, i);
    node_of(s, i)->reboots++;
    node_of(s, i)->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
}

void sim_power(sim_t *s, int node, bool on)
{
    sim_node_t *n = node_of(s, node);

    n->off = !on;
    if (!on) {
        stop(s, node);
        return;
    }
    if (node != SIM_HUB && hub_dark(s))
        return;                 /* feed() starts it */
    if (!n->powered && !n->boot_at)
        n->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
}

void sim_factory(sim_t *s, int node, uint8_t act)
{
    sim_node_t *n = node_of(s, node);

    stop(s, node);
    n->have_flash = false;
    n->boot0 = 0;
    factory(n, node == SIM_HUB ? KIND_HUB : KIND_TILE, act);
    if (!n->off && (node == SIM_HUB || !hub_dark(s)))
        n->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
}

void sim_blank(sim_t *s, int node)
{
    sim_node_t *n = node_of(s, node);

    stop(s, node);
    n->have_flash = false;
    n->boot0 = 0;
    flashsim_init(&n->chip, get32(n->uid));
    if (!n->off && (node == SIM_HUB || !hub_dark(s)))
        n->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
}

/* With hub_feeds: no tile has power while the hub's switches are off, and
 * every tile that is not switched off starts when they are on. (Without:
 * the switches are never off, and no tile is without power unless it is
 * switched off.) */
static void feed(sim_t *s)
{
    bool dark = hub_dark(s);

    for (int i = 0; i < s->ntiles; i++) {
        sim_node_t *n = &s->tile[i].n;

        if (dark && (n->powered || n->boot_at))
            stop(s, i);
        else if (!dark && !n->off && !n->powered && !n->boot_at)
            n->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
    }
}

static void uid_make(sim_t *s, uint8_t uid[12])
{
    for (int i = 0; i < 12; i++)
        uid[i] = (uint8_t)rng_next(&s->rng);
}

void sim_init(sim_t *s, uint32_t seed)
{
    memset(s, 0, sizeof *s);
    rng_seed(&s->rng, seed);
    s->hub.n.sim = s;
    s->hub.port[0].cable = -1;
    uid_make(s, s->hub.n.uid);
    romsim_init(&s->hub.n.rom, s->hub.n.chip.mem);
    factory(&s->hub.n, KIND_HUB, SIM_ACT_RUN);
    boot(s, SIM_HUB);
}

int sim_add_tile(sim_t *s)
{
    if (s->ntiles == SIM_MAX_TILES)
        return -1;
    int i = s->ntiles++;
    sim_tile_t *st = &s->tile[i];

    memset(st, 0, sizeof *st);
    st->n.sim = s;
    for (uint8_t p = 0; p < TILE_PORTS; p++)
        st->port[p].cable = -1;
    uid_make(s, st->n.uid);
    romsim_init(&st->n.rom, st->n.chip.mem);
    st->n.rom_port = PORT_NONE;
    st->n.steer = PORT_N;       /* the latch falls one way as the power comes */
    factory(&st->n, KIND_TILE, SIM_ACT_RUN);
    st->scan_phase = (uint8_t)rng_range(&s->rng, 0, SIM_SCAN_STEPS - 1);
    for (int k = 0; k < KEYS_N; k++) {
        int spread = (int)rng_range(&s->rng, 0, 2u * (unsigned)s->rest_spread) - s->rest_spread;
        int pct = (int)rng_range(&s->rng, 0, 2u * (unsigned)s->swing_spread) - s->swing_spread;
        st->rest[k] = (uint16_t)(2000 + spread);
        st->swing[k] = (int16_t)(600 * (100 + pct) / 100);
    }
    if (!hub_dark(s))           /* or else feed() starts it */
        boot(s, i);
    return i;
}

/* ----------------------------------------------------------------- cables --- */

int sim_cable(sim_t *s, int a, uint8_t a_port, int b, uint8_t b_port, bool crossed)
{
    sim_port_t *pa = port_of(s, a, a_port), *pb = port_of(s, b, b_port);

    if (s->ncables == SIM_MAX_CABLES || pa->cable >= 0 || pb->cable >= 0 || pa == pb)
        return -1;
    int i = s->ncables++;
    sim_cable_t *c = &s->cable[i];

    memset(c, 0, sizeof *c);
    c->used = c->plugged = true;
    c->crossed = crossed;
    c->node[0] = a;
    c->port[0] = a_port;
    c->node[1] = b;
    c->port[1] = b_port;
    pa->cable = pb->cable = i;
    pa->end = 0;
    pb->end = 1;
    return i;
}

void sim_unplug(sim_t *s, int cable)
{
    s->cable[cable].plugged = false;
}

void sim_plug(sim_t *s, int cable)
{
    s->cable[cable].plugged = true;
}

void sim_drop(sim_t *s, int cable, int end, uint8_t type, unsigned count)
{
    s->cable[cable].drop_type[end] = type;
    s->cable[cable].drop_left[end] = (uint16_t)count;
}

/* A port not swapped sends on pin A and listens on pin B; a swapped one the
 * other way round. So over a cable that crosses A and B two ports hear each
 * other when they are the same way round, over one that does not, when they
 * differ. (Otherwise both send into the same wire and both listen to the
 * other, silent, one.) */
static bool hears(const sim_cable_t *c, const sim_port_t *rx, const sim_port_t *tx)
{
    return (rx->swapped != tx->swapped) != c->crossed;
}

/* Does what the port sends come out of the far end of its cable on pin B,
 * whoever listens there? */
static bool lands_on_b(const sim_cable_t *c, const sim_port_t *tx)
{
    return tx->swapped != c->crossed;
}

/* The other end of the port's cable, if it is plugged in. */
static sim_port_t *far_end(sim_t *s, const sim_port_t *p, int *node, uint8_t *port)
{
    if (p->cable < 0 || !s->cable[p->cable].plugged)
        return NULL;
    const sim_cable_t *c = &s->cable[p->cable];
    *node = c->node[!p->end];
    *port = c->port[!p->end];
    return port_of(s, *node, *port);
}

int sim_toward_hub(const sim_t *s, int tile)
{
    uint8_t parent = s->tile[tile].t.node.parent;

    if (parent == PORT_NONE)
        return SIM_NOBODY;
    const sim_port_t *p = &s->tile[tile].port[parent];
    if (p->cable < 0 || !s->cable[p->cable].plugged)
        return SIM_NOBODY;
    return s->cable[p->cable].node[!p->end];
}

/* ----------------------------------------------------------------- frames --- */

/* How long a byte takes on a port's line, in SIM_STEP_TICKS to the step:
 * ten bits, and one more with a parity bit. */
static int byte_ticks(const sim_port_t *p)
{
    return (int)(400000u * (p->parity == 'n' ? 10u : 11u) / p->baud);
}

/* A frame as the program from before the two rates sent it: its HELLO ended
 * after the port, its INFO before the rates. What it passes on for others
 * it passes on whole. */
static size_t old_frame(const sim_node_t *node, uint32_t id, uint8_t *wire, size_t n)
{
    frame_rx_t rx;
    frame_result_t res = FRAME_NONE;
    uint8_t type = 0, len = 0, pl[FRAME_MAX_PAYLOAD];

    frame_rx_reset(&rx);
    for (size_t k = 0; k < n; k++)
        res = frame_rx_byte(&rx, wire[k], &type, pl, &len);
    if (res != FRAME_OK)
        return n;
    if (type == FT_HELLO && len > HELLO_MIN_LEN)
        len = HELLO_MIN_LEN;
    else if (type == FT_INFO && len > INFO_MIN_LEN && get32(pl) == id) {
        /* and its version is its image's, not this PC's program's */
        put16(pl + UP_HEAD_LEN, get16(node->chip.mem + (fw_slot_addr(node->slot) - FW_FLASH_BASE) +
                                      FW_HEADER_AT + FW_H_VERSION));
        len = INFO_MIN_LEN;
    } else {
        return n;
    }
    return frame_encode(type, pl, len, wire);
}

/* The transmitter is free: turn the pins round and change the rate if the
 * link wants them so, and take the next frame. */
static void start_frame(sim_t *s, int i, uint8_t pi)
{
    sim_port_t *p = port_of(s, i, pi);
    sim_tx_t *tx = &p->tx;
    size_t n;

    if (i == SIM_HUB && s->hub.bridge_on) {
        /* a plain UART: the next bytes that wait, a frame's worth */
        sim_hub_t *b = &s->hub;

        p->swapped = b->h.bridge.swapped;
        p->baud = b->h.bridge.baud;
        p->parity = b->h.bridge.parity;
        n = b->bridge_out_len - b->bridge_out_at;
        if (n > FRAME_MAX_WIRE)
            n = FRAME_MAX_WIRE;
        memcpy(tx->wire, b->bridge_out + b->bridge_out_at, n);
        b->bridge_out_at += n;
        if (b->bridge_out_at == b->bridge_out_len)
            b->bridge_out_at = b->bridge_out_len = 0;
    } else if (i == SIM_HUB) {
        p->swapped = hub_swapped(&s->hub.h);
        p->baud = rate_baud(hub_rate(&s->hub.h));
        p->parity = 'n';
        n = hub_tx(&s->hub.h, tx->wire);
    } else {
        tile_line_t line;

        tile_line(&s->tile[i].t, pi, &line);
        p->swapped = line.swapped;
        p->baud = line.baud;
        p->parity = line.parity;
        n = tile_tx(&s->tile[i].t, pi, tx->wire);
    }
    if (!n)
        return;
    if (node_of(s, i)->act == SIM_ACT_OLD)
        n = old_frame(node_of(s, i), i == SIM_HUB ? s->hub.h.node.id : s->tile[i].t.node.id,
                      tx->wire, n);
    tx->len = (uint8_t)n;
    tx->sent = 0;
    tx->spent = 0;
    tx->lost = false;
    tx->whole = true;

    /* what the cable does to it */
    int j;
    uint8_t pj;
    sim_port_t *q = far_end(s, p, &j, &pj);
    if (!q || !(running(node_of(s, j)) || in_rom(s, j)) || !hears(&s->cable[p->cable], q, p))
        return;                 /* nobody would hear it anyway */
    sim_cable_t *c = &s->cable[p->cable];
    int d = p->end;
    if (c->drop_left[d] && (c->drop_type[d] == 0 || c->drop_type[d] == tx->wire[1])) {
        c->drop_left[d]--;      /* wire[1] is the type: it is never 0, so COBS leaves it alone */
        tx->lost = true;
    } else if (c->loss[d] && rng_range(&s->rng, 0, 999) < c->loss[d]) {
        tx->lost = true;
    } else if (c->corrupt[d] && rng_range(&s->rng, 0, 999) < c->corrupt[d]) {
        tx->wire[rng_range(&s->rng, 0, (uint32_t)n - 1)] ^= (uint8_t)(1u << rng_range(&s->rng, 0, 7));
    }
    if (tx->lost)
        c->lost[d]++;
}

static void arrive(sim_t *s, int j, sim_port_t *q, uint8_t byte)
{
    if (q->rx_len == SIM_RX_MAX)
        node_of(s, j)->rx_overruns++;
    else
        q->rx[q->rx_len++] = byte;
}

/* What a UART makes of a byte that was sent at another rate than its own,
 * or that the cable could not carry: fewer bytes or more, none of them
 * right, and many a 0x00, which ends a frame. */
static void rubbish(sim_t *s, int j, sim_port_t *q, const sim_port_t *tx)
{
    int mine = byte_ticks(q), theirs = byte_ticks(tx);
    int n = 1;

    if (theirs < mine) {
        /* several of theirs go by in the time of one of ours */
        if (++q->junk < mine / theirs)
            return;
        q->junk = 0;
    } else if (theirs > mine) {
        n = (int)rng_range(&s->rng, 1, (uint32_t)(theirs / mine));
    }
    while (n--)
        arrive(s, j, q, rng_range(&s->rng, 0, 3) ? (uint8_t)rng_next(&s->rng) : 0);
}

/* ---- a tile's ROM ---- */

/* Its three UARTs: one on the W port, one on the S port, and one that the
 * N and the E port share. */
static uint8_t rom_uart(uint8_t port)
{
    return port == PORT_W ? 0 : port == PORT_S ? 1 : 2;
}

static uint32_t rom_ms(const sim_t *s)
{
    return (uint32_t)(s->t / SIM_STEPS_PER_MS);
}

/* Of the N and the E port, the one the ROM's UART for the two answers on:
 * the board's latch goes over to a port with every byte on that port's pin
 * B, where the ROM listens. That is what comes down the cable there, and
 * what the tile's own program sends on a port it has swapped. */
static void steer(sim_t *s, int tile, uint8_t port)
{
    if (tile >= 0 && (port == PORT_N || port == PORT_E))
        s->tile[tile].n.steer = port;
}

/* A byte on the listening pin of one of the ROM's ports. The first there
 * ever decides which of its UARTs the ROM has from then on, and at what
 * speed (romsim.h). One on another UART after that it never sees. */
static void rom_hears(sim_t *s, int j, uint8_t pj, uint8_t byte, const sim_port_t *tx)
{
    sim_node_t *n = &s->tile[j].n;

    if (n->rom_port != PORT_NONE && rom_uart(pj) != rom_uart(n->rom_port)) {
        romsim_missed(&n->rom);
        return;
    }
    if (tx->parity == 'e')
        romsim_rx(&n->rom, &byte, 1, tx->baud, rom_ms(s));
    else
        romsim_noise(&n->rom, 1, tx->baud, rom_ms(s));
    if (n->rom_port == PORT_NONE && n->rom.baud)
        n->rom_port = pj;
}

/* One step of a ROM. What it has to say goes out on the port it was spoken
 * to on, with the pins straight; if that is N or E, on the one of the two
 * that the board steers it to.
 * Told to go, it starts what is in the flash once its answer is out; told
 * to reset, the chip starts again. */
static void rom_step(sim_t *s, int i)
{
    sim_tile_t *st = &s->tile[i];
    sim_node_t *n = &st->n;
    uint8_t out[FRAME_MAX_WIRE];
    size_t len;

    for (uint8_t p = 0; p < TILE_PORTS; p++) {
        if (st->port[p].tx.len)
            return;             /* still sending */
    }
    len = n->rom_port == PORT_NONE ? 0 : romsim_tx(&n->rom, out, sizeof out, rom_ms(s));
    if (len) {
        sim_port_t *sp = &st->port[rom_uart(n->rom_port) == rom_uart(PORT_N) ? n->steer : n->rom_port];

        sp->swapped = false;
        sp->baud = n->rom.baud;
        sp->parity = 'e';
        memcpy(sp->tx.wire, out, len);
        sp->tx.len = (uint8_t)len;
        sp->tx.sent = 0;
        sp->tx.spent = 0;
        sp->tx.lost = false;
        sp->tx.whole = true;
    }
    if (len || !romsim_idle(&n->rom))
        return;
    if (n->rom.went) {
        n->rom_goes++;
        flash_start(s, i);
    } else if (n->rom.reset) {
        stop(s, i);
        n->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
    }
}

/* The port's frame goes down the cable for up to `ticks` of time. Returns
 * how much of that it took. */
static int carry(sim_t *s, int i, uint8_t pi, int ticks)
{
    sim_port_t *p = port_of(s, i, pi);
    sim_tx_t *tx = &p->tx;
    int j = SIM_NOBODY, used = 0, cost = byte_ticks(p);
    uint8_t pj = 0;

    sim_port_t *q = far_end(s, p, &j, &pj);
    sim_cable_t *c = p->cable >= 0 ? &s->cable[p->cable] : NULL;

    if (cost > SIM_STEP_TICKS && tx->sent < tx->len) {
        /* a rate at which a byte is longer than a step (a bridge may be that
         * slow): the byte is out in the step its time is up in */
        tx->spent += (uint16_t)ticks;
        if (tx->spent < cost)
            return ticks;
        tx->spent -= (uint16_t)cost;
        ticks = cost;
    }
    for (; used + cost <= ticks && tx->sent < tx->len; used += cost) {
        uint8_t byte = tx->wire[tx->sent++];
        if (p->swapped)
            steer(s, i, pi);
        if (q && !tx->lost && lands_on_b(c, p))
            steer(s, j, pj);
        if (!q || tx->lost || !hears(c, q, p)) {
            tx->whole = false;
        } else if (in_rom(s, j)) {
            rom_hears(s, j, pj, byte, p);
            tx->whole = false;  /* no frame for a program, whatever it was */
        } else if (!running(node_of(s, j))) {
            tx->whole = false;
        } else if (q->baud != p->baud || q->parity != p->parity ||
                   (p->baud > rate_baud(RATE_BASE) && c->fast_dead[p->end])) {
            rubbish(s, j, q, p);
            tx->whole = false;
        } else {
            if (q->rx_len == SIM_RX_MAX)
                tx->whole = false;
            arrive(s, j, q, byte);
        }
    }
    if (tx->sent < tx->len)
        return ticks;           /* what is left of the step is less than a byte */

    /* the frame is out */
    if (c)
        c->sent[p->end]++;
    if (c && tx->whole) {
        c->arrived[p->end]++;
        if (s->tap) {
            frame_rx_t rx;
            frame_result_t res = FRAME_NONE;
            uint8_t type = 0, len = 0, pl[FRAME_MAX_PAYLOAD];

            frame_rx_reset(&rx);
            for (uint8_t k = 0; k < tx->len; k++)
                res = frame_rx_byte(&rx, tx->wire[k], &type, pl, &len);
            if (res == FRAME_OK)
                s->tap(s->tap_ctx, i, pi, j, pj, type, pl, len);
        }
    }
    tx->len = tx->sent = 0;
    return used;
}

/* One step of a port's transmitter. A frame that ends in the middle of it
 * is followed by the next at once. While the program writes flash, the
 * frame on its way goes on and no new one starts. */
static void transmit(sim_t *s, int i, uint8_t pi)
{
    sim_node_t *n = node_of(s, i);
    sim_port_t *p = port_of(s, i, pi);
    int room = SIM_STEP_TICKS;

    while (room > 0) {
        if (p->tx.len == 0) {
            if (!running(n) || busy(s, n))
                return;
            start_frame(s, i, pi);
            if (p->tx.len == 0)
                return;
        }
        room -= carry(s, i, pi, room);
    }
}

/* ------------------------------------------------------------------- keys --- */

void sim_move(sim_t *s, int tile, int key, int to, uint32_t ms)
{
    sim_tile_t *st = &s->tile[tile];

    if (ms == 0) {
        st->x[key] = to;
        st->moving[key] = false;
        return;
    }
    st->from[key] = st->x[key];
    st->to[key] = to;
    st->t0[key] = s->t;
    st->t1[key] = s->t + (uint64_t)ms * SIM_STEPS_PER_MS;
    st->moving[key] = true;
}

static void scan(sim_t *s, int i)
{
    sim_tile_t *st = &s->tile[i];
    uint16_t adc[KEYS_N];

    for (int k = 0; k < KEYS_N; k++) {
        if (st->moving[k]) {
            if (s->t >= st->t1[k]) {
                st->x[k] = st->to[k];
                st->moving[k] = false;
            } else {
                st->x[k] = st->from[k] + (int32_t)((int64_t)(st->to[k] - st->from[k]) *
                           (int64_t)(s->t - st->t0[k]) / (int64_t)(st->t1[k] - st->t0[k]));
            }
        }
        int v = st->rest[k] + st->swing[k] * (int)lut_apply(lut_field, (uint16_t)st->x[k]) / 65535;
        if (s->noise)
            v += (int)rng_range(&s->rng, 0, 2u * (unsigned)s->noise) - s->noise;
        adc[k] = (uint16_t)(v < 0 ? 0 : v > 4095 ? 4095 : v);
    }
    st->scan++;                 /* the ADC goes on while the program is busy; those scans are lost */
    if (running(&st->n) && !busy(s, &st->n))
        tile_scan(&st->t, st->scan, adc, local_ms(s, &st->n));
}

/* ------------------------------------------------------- flash and restart --- */

static void save_begin(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);

    if (i == SIM_HUB)
        hub_save_image(&s->hub.h, s->hub.image);
    else
        tile_save_image(&s->tile[i].t, s->tile[i].image);
    n->saving = true;
    n->busy_until = s->t + SIM_FLASH_MS * SIM_STEPS_PER_MS;
}

static void save_end(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);
    bool ok = !n->flash_fails;

    n->saving = false;
    n->saves++;
    n->have_flash = ok;         /* a write that failed leaves no record */
    if (i == SIM_HUB) {
        if (ok)
            memcpy(s->hub.flash, s->hub.image, STORE_HUB_LEN);
        hub_save_done(&s->hub.h, ok);
    } else {
        if (ok)
            memcpy(s->tile[i].flash, s->tile[i].image, STORE_TILE_LEN);
        tile_save_done(&s->tile[i].t, ok);
    }
}

/* The program had the chip start its ROM: through a reset, which lets go
 * of every pin, and the bootloader's jump. */
static void halt(sim_t *s, int i)
{
    sim_node_t *n = node_of(s, i);

    n->halted = true;
    n->boot0_low = false;
    n->bootloaders++;
    ports_clear(s, i);
    rom_begin(n);
    if (i == SIM_HUB) {
        s->hub.fed = false;
        sim_bridge(s, false);
    }
}

/* ------------------------------------------------------------------ ticks --- */

static void tick_tile(sim_t *s, int i)
{
    sim_tile_t *st = &s->tile[i];

    tile_tick(&st->t, local_ms(s, &st->n));
    unsigned a = tile_actions(&st->t);
    if (a & TILE_ACT_SAVE)
        save_begin(s, i);
    if (a & TILE_ACT_BOOTLOADER)
        halt(s, i);
    else if (a & TILE_ACT_REBOOT)
        reboot(s, i);
}

/* The hub's power, as hub/main.c runs it every millisecond: what it
 * measures is a computer that gives 5 V and has the USB set up SIM_FEED_MS
 * after the program started, and no charger; what it switches is the
 * tiles' power. Currents are not played: the tiles draw nothing here, and
 * what the computer has for them (DESIGN.md, "Power") is never at stake. */
static void power_run(sim_t *s, uint32_t now)
{
    power_in_t in;
    power_out_t out;

    memset(&in, 0, sizeof in);
    in.vhost_mv = 5000;
    in.vin_mv = s->hub.fed ? 4900 : 0;
    in.usb_configured = s->t >= s->feed_at;
    power_step(&s->hub.h.power, &in, now, &out);
    s->hub.fed = out.en_host || out.en_pd;
}

static void tick_hub(sim_t *s)
{
    hub_t *h = &s->hub.h;
    uint32_t now = local_ms(s, &s->hub.n);
    uint8_t m[3], buf[256];
    size_t n;

    power_run(s, now);
    if (s->hub.n.act == SIM_ACT_DEAF)
        s->ntyped = 0;
    /* what was typed; the hub may leave some for later */
    if (s->ntyped) {
        n = hub_console_rx(h, (const uint8_t *)s->typed, s->ntyped, now);
        memmove(s->typed, s->typed + n, s->ntyped - n);
        s->ntyped -= n;
    }
    hub_tick(h, now);

    while (hub_midi_get(h, m)) {
        if (s->nmidi < SIM_MIDI_MAX) {
            memcpy(s->midi[s->nmidi], m, 3);
            s->midi_t[s->nmidi++] = s->t;
        }
    }
    while ((n = hub_console_read(h, buf, sizeof buf)) != 0) {
        if (s->ntext + n < SIM_TEXT_MAX) {
            memcpy(s->text + s->ntext, buf, n);
            s->ntext += n;
            s->text[s->ntext] = 0;
        }
    }

    unsigned a = hub_actions(h);
    if (a & HUB_ACT_BRIDGE)
        s->hub.bridges++;
    if (a & HUB_ACT_SAVE)
        save_begin(s, SIM_HUB);
    if (a & HUB_ACT_BOOTLOADER)
        halt(s, SIM_HUB);
    else if (a & HUB_ACT_REBOOT)
        reboot(s, SIM_HUB);
}

void sim_bridge(sim_t *s, bool on)
{
    s->hub.bridge_on = on;
    s->hub.bridge_out_len = s->hub.bridge_out_at = s->hub.bridge_in_len = 0;
}

size_t sim_bridge_write(sim_t *s, const uint8_t *data, size_t n)
{
    sim_hub_t *b = &s->hub;

    if (!b->bridge_on)
        return 0;
    if (n > sizeof b->bridge_out - b->bridge_out_len)
        n = sizeof b->bridge_out - b->bridge_out_len;
    memcpy(b->bridge_out + b->bridge_out_len, data, n);
    b->bridge_out_len += n;
    return n;
}

size_t sim_bridge_read(sim_t *s, uint8_t *out, size_t max)
{
    sim_hub_t *b = &s->hub;
    size_t n = b->bridge_in_len < max ? b->bridge_in_len : max;

    memcpy(out, b->bridge_in, n);
    memmove(b->bridge_in, b->bridge_in + n, b->bridge_in_len - n);
    b->bridge_in_len -= n;
    return n;
}

bool sim_bridge_idle(const sim_t *s)
{
    return s->hub.bridge_out_at == s->hub.bridge_out_len && s->hub.port[0].tx.len == 0;
}

void sim_type(sim_t *s, const char *text)
{
    size_t n = strlen(text);

    if (s->ntyped + n > SIM_TYPED_MAX)
        n = SIM_TYPED_MAX - s->ntyped;
    memcpy(s->typed + s->ntyped, text, n);
    s->ntyped += n;
}

/* ------------------------------------------------------------------- time --- */

static void step(sim_t *s)
{
    s->t++;
    feed(s);
    for (int i = 0; i < s->ntiles; i++)
        boot0_step(s, i);

    for (int i = SIM_HUB; i < s->ntiles; i++) {
        sim_node_t *n = node_of(s, i);
        if (!n->powered && n->boot_at && s->t >= n->boot_at)
            boot(s, i);
        if (n->saving && s->t >= n->busy_until)
            save_end(s, i);
        if (n->flashing && s->t >= n->busy_until)
            n->flashing = false;
        if (n->powered && n->wdt_at && s->t >= n->wdt_at) {
            /* nobody fed the watchdog: the chip starts again */
            stop(s, i);
            n->wdt_resets++;
            n->boot_at = s->t + SIM_BOOT_MS * SIM_STEPS_PER_MS;
        }
    }

    /* the cables */
    for (int i = 0; i < s->ntiles; i++) {
        if (in_rom(s, i))
            rom_step(s, i);
    }
    for (int i = SIM_HUB; i < s->ntiles; i++) {
        for (uint8_t p = 0; p < ports_of(i); p++)
            transmit(s, i, p);
    }

    /* what arrived goes to the programs */
    for (int i = SIM_HUB; i < s->ntiles; i++) {
        sim_node_t *n = node_of(s, i);
        for (uint8_t p = 0; p < ports_of(i); p++) {
            sim_port_t *sp = port_of(s, i, p);
            if (!running(n) || n->act == SIM_ACT_DEAF) {
                sp->rx_len = 0;
            } else if (i == SIM_HUB && s->hub.bridge_on) {
                /* the bridge's, not the program's; what does not fit is lost */
                sim_hub_t *b = &s->hub;
                size_t room = sizeof b->bridge_in - b->bridge_in_len;
                size_t len = sp->rx_len < room ? sp->rx_len : room;

                memcpy(b->bridge_in + b->bridge_in_len, sp->rx, len);
                b->bridge_in_len += len;
                sp->rx_len = 0;
            } else if (sp->rx_len && !busy(s, n)) {
                if (i == SIM_HUB)
                    hub_rx(&s->hub.h, sp->rx, sp->rx_len, local_ms(s, n));
                else
                    tile_rx(&s->tile[i].t, p, sp->rx, sp->rx_len, local_ms(s, n));
                sp->rx_len = 0;
            }
        }
    }

    for (int i = 0; i < s->ntiles; i++) {
        if ((s->t + s->tile[i].scan_phase) % SIM_SCAN_STEPS == 0)
            scan(s, i);
    }

    for (int i = SIM_HUB; i < s->ntiles; i++) {
        sim_node_t *n = node_of(s, i);
        if (!running(n) || busy(s, n) || (s->t + n->phase) % SIM_STEPS_PER_MS != 0)
            continue;
        if (i == SIM_HUB)
            tick_hub(s);
        else
            tick_tile(s, i);
    }
}

void sim_run(sim_t *s, uint32_t ms)
{
    for (uint64_t n = (uint64_t)ms * SIM_STEPS_PER_MS; n; n--)
        step(s);
}

void sim_step(sim_t *s)
{
    step(s);
}
