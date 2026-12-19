# To do

## Cables at 4 Mbaud

Every cable runs its UART at 1 Mbaud today
(`firmware/port/at32f405/uart.c`, `line_setup(u, 1000000, ...)`;
`firmware/hub/main.c`, `CABLE_BAUD`). The cable from the hub to the first
tile carries the traffic of every tile, so that one rate is the keyboard's
limit: 100 000 bytes a second in all. Raise it to 4 Mbaud.

Nothing of this is done. Nothing of the numbers below has been measured:
no board exists yet.

### Why 4 Mbaud

- **It divides the clocks exactly.** The hub's cable (USART2) and a tile's
  W, S and E ports (USART2, USART3, UART8) run from APB1 at 108 MHz:
  108 / 4 = 27 clocks a bit. A tile's N port (USART6) runs from APB2 at
  216 MHz: 54 clocks. Both ends take their clock from a 12 MHz crystal, so
  the two rates differ only by the crystals' tolerance.
- **The receive rings still fit in RAM.** A ring has to hold what arrives
  while the chip stands still for flash: 36 ms at the start of a firmware
  update (`port/at32f405/uart.h`). At 4 Mbaud that is 14 400 bytes, so each
  ring grows from 8 KB to 16 KB. Four of them on a tile is 32 KB more: about
  78 KB used of the 102 KB, the rest for the stack. 6 Mbaud would need
  24 KB rings, 96 KB for four, which does not fit.
- **The wire is not the limit.** Each data line has 220 ohm at both ends
  and 50 mm of cable: it settles in 10 to 15 ns, and a bit at 4 Mbaud lasts
  250 ns.
- **It is well under the chip's ceiling.** Artery's `usart_init()` sets the
  divider to clock / rate. If the reference manual wants at least 16 (not
  checked), APB1 ports top out at 6.75 Mbaud. 27 is above that either way.
- **USB stays clear.** 400 000 bytes a second is under what the hub's
  full-speed USB carries (about 1 MB/s in practice).

### What it gives

Background traffic counted (STATE and INFO from every tile, HELLO on the
hub's cable). "Every key" means `pos mode` 2 with every key of every tile
moving all the time, the worst case; positions go at most once a
millisecond, so 1000 Hz is the cap.

| | 1 Mbaud | 4 Mbaud |
|---|---|---|
| bytes a second, one cable | 100 000 | 400 000 |
| one NOTE through one cable | 0.13 ms | 0.03 ms |
| notes a second, whole keyboard (25 tiles) | about 7 300 | about 30 000 |
| every key's depth, 8 tiles (320 keys) | 125 Hz | 508 Hz |
| every key's depth, 16 tiles (640 keys) | 62 Hz | 253 Hz |
| every key's depth, 25 tiles (1000 keys) | 39 Hz | 161 Hz |
| every key's depth, 32 tiles (1280 keys) | 30 Hz | 126 Hz |

A note from the far side of a 5 x 5 keyboard crosses 7 cables: about
0.7 ms sooner at 4 Mbaud.

Today the hub turns positions into aftertouch only. A USB stream of every
key's depth would be new hub firmware, and is a separate item.

### Start at 1 Mbaud, then agree on 4

Do not just change the constant. A tile that still runs a 1 Mbaud program
(a spare that was not plugged in during an update, a tile whose new program
failed its trial) would hear nothing from its neighbours, and the hub could
not reach it to update it. That breaks "every tile can be flashed through
the hub" (`firmware/DESIGN.md`, "Firmware update"). So, a proposal:

1. Every port starts at 1 Mbaud. The pin-swap search runs at 1 Mbaud as it
   does now.
2. HELLO gets one byte more: the fastest rate the sender's port can do
   (0 = 1 Mbaud, 1 = 4 Mbaud), and a flag "switching now". A HELLO without
   that byte means 1 Mbaud. Keep `PROTO_VERSION` at 1: `core/link.c` accepts
   a HELLO longer than 7 bytes and ignores the rest, but drops one with
   another version, so an old tile keeps hearing a new one.
3. On a port that is up, where both ends offer 4 Mbaud, the end with the
   lower ID leads: it sends a HELLO with "switching now", waits until its
   transmitter is idle, and switches. The other end switches when it hears
   that HELLO, once its own transmitter is idle.
4. After a switch, a port that hears no valid frame for its dwell time goes
   back to 1 Mbaud and does not offer 4 Mbaud to that neighbour again for a
   while (a minute? until a restart? to decide).
5. A port that goes down returns to 1 Mbaud before its swap search starts.
6. The hub does the same on its cable. After `bridge` it goes back to the
   start rate (today `hub/main.c` sets `CABLE_BAUD` again) and agrees anew.
7. INFO reports each port's rate: one byte more at the end. The hub accepts
   a longer INFO today (`core/hub.c`, `n >= INFO_LEN - UP_HEAD_LEN`). The
   console's `tiles` or `grid` shows a link stuck at 1 Mbaud.

Frames in flight while the two ends switch are lost. That happens once per
link, at start-up, before anyone plays; STATE repairs a note it costs.

A tile can have fast and slow links at once: frames are received whole
before they are passed on. Only the hub's cable has to be fast for the
whole keyboard to gain.

### Port

- `port/at32f405/uart.h`: `UART_RX_LEN` from 8192 to 16384, and the
  comment's arithmetic. The ring index and the DMA count register are
  16 bits, so 16 KB is fine.
- `port/at32f405/uart.c`: `uart_init()` keeps 1 Mbaud. A rate change goes
  through `uart_setup()` or a new `uart_rate()`, only while the transmitter
  is idle, like the pin swap. `uart_setup()` sets `rx_at` to the DMA's head
  and so throws away bytes not yet read: read the ring empty first.
- `tile/main.c`: apply the rate the core asks for, beside where it applies
  the swap (`uart_swap()`).
- `hub/main.c`: the same for the cable. `CABLE_BAUD` becomes the start rate.
- `flash_tile.py` and the ROM bootloader are not affected: the bridge sets
  its own rate.

### Simulator and tests

- `sim/sim.h`: `SIM_STEP_BYTES` is 10, one rate for every cable. Give each
  end of a cable its own rate; bytes between two ends at different rates
  arrive as garbage or not at all.
- Scenarios:
  - a keyboard of new tiles ends with every link at 4 Mbaud;
  - an old 1 Mbaud tile in the middle keeps its links at 1 Mbaud, works,
    and takes an update through the hub;
  - a link that fails at 4 Mbaud falls back and stays up;
  - a lost "switching now" HELLO costs one fallback, nothing more;
  - `bridge` and `bootloader <tile>` still work;
  - `update.py` from a hub that knows only 1 Mbaud to the new programs, and
    back again.
- `make test` and `make test-tools` pass.

### On hardware, before relying on it

- A and B on a scope at 4 Mbaud, on the real 50 mm cables, crossed and
  straight, and on the hub's cable.
- A keyboard left running at 4 Mbaud: the CRC drop counters in INFO stay
  at 0.
- The first tile's main loop with its parent cable full: how much of the
  216 MHz decoding and passing frames on takes. Estimated at a quarter or
  less, not measured.
- A flash erase during a full-rate stream loses nothing (the 16 KB rings).

### Docs

- `firmware/DESIGN.md`, "Link: one cable": the two rates, the agreement,
  HELLO's and INFO's new bytes.
- `firmware/core/proto.h`: the rate codes and the new lengths.
- This entry: remove it when done.
