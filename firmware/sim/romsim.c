#include "romsim.h"

#include <string.h>

#include "util.h"

#define ACK     0x79
#define NACK    0x1F

enum {
    R_COMMAND,      /* a code and its complement */
    R_ADDRESS,      /* four bytes and their XOR */
    R_COUNT,        /* Read Memory: how many less one, and the complement */
    R_LENGTH,       /* Write Memory: how many less one */
    R_DATA,         /* ... the bytes and the XOR */
    R_SECTORS,      /* Erase: how many less one, in two bytes */
    R_ALL,          /* ... of everything: the XOR */
    R_LIST,         /* ... the sectors, two bytes each, and the XOR */
};

static void want(romsim_t *r, uint8_t state, uint16_t need)
{
    r->state = state;
    r->need = need;
    r->have = 0;
}

void romsim_restart(romsim_t *r)
{
    r->baud = 0;
    r->misled = r->deaf = false;
    r->spoiled = false;
    r->went = r->reset = false;
    r->out_len = r->out_at = 0;
    r->ready_at = 0;
    want(r, R_COMMAND, 2);
}

void romsim_init(romsim_t *r, uint8_t *mem)
{
    static const uint8_t id[5] = { 0x32, 0x40, 0x70, 0x05, 0x13 };  /* AT32F405RCT7 */

    memset(r, 0, sizeof *r);
    r->mem = mem;
    memcpy(r->id, id, sizeof id);
    r->corrupt = ROMSIM_NEVER;
    r->skip_erase = ROMSIM_NEVER;
    romsim_restart(r);
}

/* ------------------------------------------------------------------ answers --- */

static void say(romsim_t *r, const uint8_t *data, size_t n, uint32_t after, uint32_t now)
{
    if (r->out_at == r->out_len)
        r->out_at = r->out_len = 0;
    if (n > sizeof r->out - r->out_len)
        n = sizeof r->out - r->out_len;
    memcpy(r->out + r->out_len, data, n);
    r->out_len = (uint16_t)(r->out_len + n);
    r->ready_at = now + after;
}

static void say1(romsim_t *r, uint8_t b, uint32_t after, uint32_t now)
{
    say(r, &b, 1, after, now);
}

/* The command is over: the answer, and the next one may come. */
static void end(romsim_t *r, uint8_t answer, uint32_t after, uint32_t now)
{
    say1(r, answer, after, now);
    want(r, R_COMMAND, 2);
}

static uint8_t xor_of(const uint8_t *p, size_t n)
{
    uint8_t x = 0;

    while (n--)
        x ^= *p++;
    return x;
}

/* ----------------------------------------------------------------- commands --- */

static void on_command(romsim_t *r, uint32_t now)
{
    static const uint8_t version[] = { ACK, 0x10, 0x02, 0x07, ACK };
    uint8_t code = r->in[0];

    if ((code ^ r->in[1]) != 0xFF) {
        end(r, NACK, 1, now);
        return;
    }
    r->code = code;
    r->commands++;
    switch (code) {
    case 0x01:                                  /* Get Version */
        say(r, version, sizeof version, 1, now);
        want(r, R_COMMAND, 2);
        break;
    case 0x02:                                  /* Get Device ID */
        say1(r, ACK, 1, now);
        say1(r, (uint8_t)(sizeof r->id - 1u), 1, now);
        say(r, r->id, sizeof r->id, 1, now);
        end(r, ACK, 1, now);
        break;
    case 0x11:                                  /* Read Memory */
    case 0x31:                                  /* Write Memory */
    case 0x21:                                  /* Go */
        if (r->protect) {
            end(r, NACK, 1, now);
            break;
        }
        say1(r, ACK, 1, now);
        want(r, R_ADDRESS, 5);
        break;
    case 0x44:                                  /* Erase */
        if (r->protect) {
            end(r, NACK, 1, now);
            break;
        }
        say1(r, ACK, 1, now);
        want(r, R_SECTORS, 2);
        break;
    case 0xD4:                                  /* Reset Device */
        if (r->no_reset) {
            end(r, NACK, 1, now);
            break;
        }
        say1(r, ACK, 1, now);
        end(r, ACK, 1, now);
        r->reset = true;
        break;
    default:
        end(r, NACK, 1, now);
        break;
    }
}

static void on_address(romsim_t *r, uint32_t now)
{
    const uint8_t *in = r->in;
    uint32_t a = (uint32_t)in[0] << 24 | (uint32_t)in[1] << 16 | (uint32_t)in[2] << 8 | in[3];

    if (xor_of(in, 4) != in[4]) {
        end(r, NACK, 1, now);
    } else if (r->code == 0x21) {
        if (a != FW_FLASH_BASE) {
            end(r, NACK, 1, now);
        } else {
            end(r, ACK, 1, now);
            r->went = true;
        }
    } else if (a < FW_FLASH_BASE || a >= FW_FLASH_BASE + FLASHSIM_LEN) {
        end(r, NACK, 1, now);
    } else {
        r->addr = a - FW_FLASH_BASE;
        say1(r, ACK, 1, now);
        if (r->code == 0x11)
            want(r, R_COUNT, 2);
        else
            want(r, R_LENGTH, 1);
    }
}

static void on_data(romsim_t *r, uint32_t now)
{
    uint32_t n = r->count;

    if ((uint8_t)((n - 1u) ^ xor_of(r->in, n)) != r->in[n]) {
        end(r, NACK, 1, now);
        return;
    }
    for (uint32_t i = 0; i < n && r->addr + i < FLASHSIM_LEN; i++) {
        r->mem[r->addr + i] &= r->in[i];        /* flash only loses bits */
        if (r->addr + i == r->corrupt)
            r->mem[r->addr + i] ^= 0x10;
    }
    r->writes++;
    if (r->dies_after && r->writes >= r->dies_after) {
        r->deaf = true;
        return;
    }
    end(r, ACK, ROMSIM_WRITE_MS, now);
}

static void on_list(romsim_t *r, uint32_t now)
{
    uint32_t n = r->count;

    if ((uint8_t)(r->check ^ xor_of(r->in, 2u * n)) != r->in[2u * n]) {
        end(r, NACK, 1, now);
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (((uint32_t)r->in[2u * i] << 8 | r->in[2u * i + 1u]) >= FLASHSIM_LEN / FW_SECTOR) {
            end(r, NACK, 1, now);
            return;
        }
    }
    for (uint32_t i = 0; i < n; i++) {
        uint32_t sector = (uint32_t)r->in[2u * i] << 8 | r->in[2u * i + 1u];

        if (sector != r->skip_erase)
            memset(r->mem + sector * FW_SECTOR, 0xFF, FW_SECTOR);
        r->erases++;
    }
    end(r, ACK, ROMSIM_ERASE_MS * n, now);
}

/* in[0..need) is whole. */
static void whole(romsim_t *r, uint32_t now)
{
    const uint8_t *in = r->in;

    switch (r->state) {
    case R_COMMAND:
        on_command(r, now);
        break;
    case R_ADDRESS:
        on_address(r, now);
        break;
    case R_COUNT:
        if ((in[0] ^ in[1]) != 0xFF) {
            end(r, NACK, 1, now);
        } else {
            uint32_t n = in[0] + 1u;

            if (n > FLASHSIM_LEN - r->addr)
                n = FLASHSIM_LEN - r->addr;
            r->reads++;
            say1(r, ACK, 1, now);
            say(r, r->mem + r->addr, n, 1, now);
            want(r, R_COMMAND, 2);
        }
        break;
    case R_LENGTH:
        r->count = (uint16_t)(in[0] + 1u);
        want(r, R_DATA, (uint16_t)(r->count + 1u));
        break;
    case R_DATA:
        on_data(r, now);
        break;
    case R_SECTORS:
        r->count = (uint16_t)(in[0] << 8 | in[1]);
        r->check = in[0] ^ in[1];
        if (r->count >= 0xFFF0u) {              /* everything, or a bank */
            want(r, R_ALL, 1);
        } else if (r->count >= ROMSIM_ERASE_MAX) {
            end(r, NACK, 1, now);
        } else {
            r->count++;
            want(r, R_LIST, (uint16_t)(2u * r->count + 1u));
        }
        break;
    case R_ALL:
        if (in[0] != r->check) {
            end(r, NACK, 1, now);
        } else {
            memset(r->mem, 0xFF, FLASHSIM_LEN);
            r->mass_erased = true;
            end(r, ACK, 10, now);
        }
        break;
    default:
        on_list(r, now);
        break;
    }
}

/* One byte at the pin; `sound`: in the ROM's own shape, even parity. */
static void hear(romsim_t *r, uint8_t byte, bool sound, uint32_t baud, uint32_t now)
{
    if (r->deaf || r->went || r->reset)
        return;
    if (!r->baud) {
        /* The first byte is what it measures the speed by, and it asks
         * nothing of that byte. The ACK goes out at what it found. */
        if (sound && byte == 0x7F) {
            r->baud = baud;
        } else {
            r->baud = (baud / 2u) | 1u;         /* odd: no speed anybody sends at */
            r->misled = true;
            r->stray++;
        }
        say1(r, ACK, 1, now);
        return;
    }
    if (r->misled || !sound || baud != r->baud) {
        /* Its UART makes something of this, and not what was sent. */
        r->stray++;
        r->spoiled = true;
        r->have++;
    } else {
        r->in[r->have++] = byte;
    }
    if (r->have < r->need)
        return;
    if (r->spoiled) {
        r->spoiled = false;
        end(r, NACK, 1, now);
    } else {
        whole(r, now);
    }
}

void romsim_rx(romsim_t *r, const uint8_t *data, size_t n, uint32_t baud, uint32_t now)
{
    for (size_t i = 0; i < n; i++)
        hear(r, data[i], true, baud, now);
}

void romsim_noise(romsim_t *r, size_t n, uint32_t baud, uint32_t now)
{
    while (n--)
        hear(r, 0, false, baud, now);
}

size_t romsim_tx(romsim_t *r, uint8_t *out, size_t max, uint32_t now)
{
    size_t n = (size_t)(r->out_len - r->out_at);

    if (r->deaf || !reached(now, r->ready_at))
        return 0;
    if (n > max)
        n = max;
    memcpy(out, r->out + r->out_at, n);
    r->out_at = (uint16_t)(r->out_at + n);
    return n;
}
