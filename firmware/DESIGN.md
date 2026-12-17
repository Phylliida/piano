# Firmware design

Two programs for the same MCU (AT32F405RCT7): one for a tile, one for the
hub. This file says what they do and what they say to each other. Where the
code and this file disagree, one of them has a bug.

Little here has run on hardware yet: one hub has taken its first program
through its ROM and answers on its console (from 2026-12-17;
`../BRINGUP.md`, "What the boards have shown", keeps the list).

## Parts

```
core/    portable C11, no hardware access, no allocation. Everything below
         "Link", "Network", "Keys", "Hub", "Firmware update" lives here and
         runs on a PC too.
port/    AT32F405: clock, time, UARTs, flash, I2C, restarting.
boot/    the bootloader: the first 8 KB of a tile's flash and of the hub's.
         It chooses the program to start.
tile/    the tile program: its pins, the key scan, the main loop that joins
         core and port.
hub/     the hub program: its pins, measuring, USB (TinyUSB), the main loop.
sim/     a PC program: any arrangement of simulated tiles and a hub, wired
         by simulated cables (straight or reversed, lossy on request), each
         with its program flash.
tests/   unit tests of core/, scenario tests on sim/, tests of the tools.
tools/   fetch the two outside libraries; make the travel table; make
         program images; send new programs to every tile and the hub; put a
         tile's first program in through its ROM.
```

The core never calls the port. The port (or the simulator) calls the core:
"here are bytes from port 2", "here is a scan of 40 ADC values", "it is now
t", and the core answers with bytes to send and events.

`core/proto.h` holds every number of this file that both programs must agree
on.

## Link: one cable

- UART, 8N1, idle high, at 1 Mbaud or at 4 Mbaud ("How fast", below). Each
  side enables a pull-up on its receive pin.
- A frame on the wire is `COBS(body) 0x00`. `body = type, payload, crc`.
  The CRC is CRC-16/CCITT-FALSE (polynomial 0x1021, start 0xFFFF) over type
  and payload, low byte first. Payload is at most 60 bytes. A frame that
  fails COBS, length or CRC is dropped and counted.
- A frame is sent in one piece. Bytes of a frame that stopped half way and
  were followed by 3 ms of silence are thrown away, and so is a half frame
  when the port swaps its pins: they are the tail of something cut off.
- Multi-byte fields are little-endian.

### Which way round the cable is

A port's pins are `A` (pin 3) and `B` (pin 4). A port starts *straight*:
it sends on A and listens on B. A cable either crosses A and B, and then two
straight ports hear each other, or it does not, and then both send into each
other (harmless: 220 ohm on each side) and hear nothing.

So a port that speaks and hears no answer swaps its two pins (the USART's
`TRPSWAP` bit) and tries again. Not every port speaks first, though:

- A port is *up* while it has heard a valid frame in the last 350 ms. An up
  port sends `HELLO` every 100 ms, and does not swap.
- A port that is not up says nothing and leaves its pins as they are,
  unless it *calls*. Behind it may be a chip without a program, whose ROM
  bootloader would take a `HELLO` for the start of its own protocol ("A
  blank tile's first program").
- A port that calls sends `HELLO` every 100 ms. When it has heard no valid
  frame for its dwell time it swaps, says `HELLO` at once, and draws a new
  dwell time: random, 250 to 500 ms. The first dwell of a port that begins
  to call is 20 to 40 ms. The random source is seeded from the chip's
  unique ID, so two ports that call each other do not swap in step for
  long.
- A port that was not up and hears a valid frame says `HELLO` at once. So a
  caller has its answer within a millisecond or two if the pins are the
  right way round, and after its short first dwell if they were not.
- The port code swaps the pins only while the transmitter is idle.

Who calls: the hub's port; and every port of a tile that has a parent
("Network"). So the calls spread outward from the hub, one cable after the
other, and tiles that no hub reaches stay silent. While the hub's beacons
carry the HOLD flag, a port calls only if it was told to (`CMD` 15, CALL,
or the console's `call hub`); what a node was told, it forgets when it
restarts. That is for the first program of blank tiles.

### HELLO, type 0x01, never forwarded

| bytes | field |
|---|---|
| 1 | protocol version (1) |
| 1 | kind: 0 tile, 1 hub |
| 4 | sender's ID |
| 1 | sender's port: 0 W, 1 N, 2 E, 3 S; the hub's port is 0 |
| 1 | the cable's rate: see "How fast" |

A node's ID is the 32-bit FNV-1a hash of its 96-bit chip ID. 0 and
0xFFFFFFFF are not used as IDs.

From the HELLOs, each tile knows who is on each of its ports, and tells the
hub (`INFO`). Tiles know nothing about coordinates.

A program from before the two rates (firmware version 0001) sends the first
seven bytes and reads no more than those. A `HELLO` of seven bytes is read
as one whose last byte is 0.

### How fast

A cable runs at 1 Mbaud, the *base rate*, or at 4 Mbaud. Every port starts
at the base rate, and whoever is plugged in is found there. Two ports that
hear each other and both offer more go to the faster rate together. Each
cable does that by itself: a keyboard can have cables at both rates.

All of it is said in `HELLO`'s last byte:

| bits | name | meaning |
|---|---|---|
| 0-1 | can | the fastest rate the sender's port offers: 0 is 1 Mbaud, 1 is 4 Mbaud. In a GO: the rate gone to |
| 2-3 | now | the rate this `HELLO` is sent at |
| 5 | BACK | "I am at the base rate again and have not heard you here" |
| 6 | ASK | "answer this" |
| 7 | GO | "the last thing I say at this rate" |

A `HELLO` whose *now* is not the rate of the port that hears it waited in a
UART while the rate changed: what it says about rates is ignored. A rate
code this program does not know counts as the fastest it knows.

Of the two ends, the one with the lower ID asks. Call it L and the other F:

1. L's port is up, at the base rate, and has heard that F offers more, as L
   does. L sends a `HELLO` with ASK. From now on L sends nothing but
   `HELLO`s on this port: everything else waits in its queue.
2. F answers with a `HELLO` with GO, where *can* is the fastest rate both
   offer. It is the last frame F sends at the base rate: when its last bit
   is out, F's UART is at the new rate. There F listens and says nothing.
3. L hears the GO, sets its UART to the new rate, gives F 2 ms to be there,
   and *calls*: a `HELLO` with ASK, every 2 ms.
4. F hears a call. Now F knows that it hears L at this rate, and answers
   with a `HELLO` with ASK, every 2 ms.
5. L hears a `HELLO` at the new rate. F was silent until it heard a call,
   so L knows that F hears it, and that it hears F. L sends a plain `HELLO`
   and then its queue.
6. F hears a plain `HELLO`: L hears it. F sends its queue.

So neither end sends anything but `HELLO`s at a rate before it knows that
the other end hears it there, and no frame is lost to the change. Between
healthy ports all of this takes a few milliseconds. In the simulator a
3 x 3 keyboard has its thirteen cables at 4 Mbaud 0.93 s after its start,
without one bad frame: the hub's first beacon leaves after 0.75 s, and the
tiles call each other from then on.

What can go wrong, and what then:

- **No GO within 5 ms of the asking.** The asking was lost, or F's program
  stood still (below), or the GO was lost, and then F is at the faster rate
  and hears nothing said at this one. L stays at the base rate, keeps its
  queue held and says `HELLO` with BACK every 2 ms, until it hears a
  `HELLO` at the base rate or 150 ms have passed. This is no try that
  failed: it says nothing about the cable. L asks again 2 s later. (F,
  behind a GO that was lost, is not called, and counts a try that failed:
  it cannot tell the two apart.)
- **Not through step 5 or 6 within 100 ms of the change.** A try that
  failed. The end goes back to the base rate and does as above: `HELLO`
  with BACK every 2 ms, its queue held, until the other end is heard there
  or 150 ms have passed, which is longer than the other end's 100 ms. An
  end at the base rate that hears BACK answers with a `HELLO` at once.
- **The link goes down at the faster rate** (nothing good heard for
  350 ms): back to the base rate, and a whole dwell of listening there
  before the pins are swapped. If the faster rate had lasted less than a
  second, this counts as a try that failed too.
- **After a try that failed** the next comes 2 s later. After four in a row
  with the same neighbour the port offers the base rate and nothing else,
  until its node restarts or another neighbour is on the cable. A faster
  rate that lasts a second clears the count.

F answers an asking with GO only if its program is running freely: its last
two rounds of the main loop were less than 3 ms apart. A program that stood
still, for a flash erase, may be reading an asking from a while ago, and L
does not wait for ever. A GO that came when L had stopped waiting would
find it sending frames at the base rate again, and they would be lost. So
there is none, and L asks again in 2 s. (A GO that is late by less, because
F stood still behind reading the asking, finds L still holding its queue,
and L follows it.)

What this costs. While a try fails, what wants through that cable waits for
about 100 ms, the keys' notes too; nothing is dropped unless a queue fills.
That happens at most four times, 2 s apart, with one neighbour. A lost
asking costs 5 to 11 ms, a lost GO about 100 ms.

What it does not do:

- It does not watch a cable that works at 4 Mbaud but badly. Such a cable
  shows in the bad-frame counters (`stats`, `info <tile>`), and stays at
  4 Mbaud as long as the link stays up. The remedy is `RATE_MAX` in
  `core/proto.h`: a program built with `RATE_1M` there offers no more, and
  goes in through the hub like any other.
- A node that restarts says nothing first. Its neighbours' ports hear
  rubbish at 4 Mbaud until their links go down, up to 350 ms, and count it
  as bad frames.
- A program from before the two rates never asks and is never asked: its
  `HELLO`s offer the base rate. The newer neighbour says so in `INFO`.

The hub's one port does the same. When the hub lends its cable to
`bridge`, the link starts afresh at the base rate afterwards.

The port code reads the link's rate and sets the UART to it only while the
transmitter is idle, before it asks for the next frame: so a GO leaves at
the old rate, whole, and what follows it leaves at the new one. Bytes that
were received and not yet read stay: they came at the old rate. A program
that stands still right behind its GO sets its UART late, and hears the
first calls as rubbish; that is what the calls go on for.

## Network: many tiles, one hub

Tiles on a grid form loops, so frames are not flooded freely. The hub grows
a tree instead.

### BEACON, type 0x10, hub to everyone

| bytes | field |
|---|---|
| 4 | hub's ID |
| 2 | sequence number, +1 per beacon |
| 1 | hops: 0 from the hub, +1 per tile |
| 1 | flags. Bit 0, HOLD: only ports that were told to call do ("Which way round the cable is") |

The hub sends one every 50 ms; its first one 750 ms after it started, when
every tile has forgotten the hub that was there before. A tile keeps one
*parent* port:

- A beacon from the parent port with a newer sequence number than the last
  one forwarded: forward it on every other port that is up or calls, with
  hops + 1 and the flags as they came.
- A beacon from another port, newer than the last one forwarded, and either
  the tile has no parent or the beacon's hops are lower than the parent's:
  that port becomes the parent; forward as above.
- Anything else: remember the port's hops, do not forward. A beacon with
  255 hops is never forwarded.
- No beacon from the parent for 200 ms: the tile has no parent. After
  500 ms without a parent it forgets the hub and the last sequence number,
  so a restarted hub is accepted.
- Sequence numbers compare as signed 16-bit differences.

"Newer than the last one forwarded" is what keeps the tree free of loops: a
tile's own descendants can only offer it sequence numbers it has already
sent them.

A tile follows the hub it found first and ignores beacons with another hub
ID until it has no parent. Two hubs on one keyboard are not supported, but
must not break anything.

### Upstream, types 0x20 to 0x2F, tile to hub

A tile sends its own upstream frames out of the parent port. An upstream
frame that arrives on any other port is forwarded out of the parent port
unchanged. One that arrives on the parent port, or while there is no parent,
or that carries the tile's own ID, is dropped. Every upstream payload starts
with the 4-byte ID of the tile that wrote it.

Each port has a send queue of 24 frames. On a port, a `HELLO` that is due
goes first, then the newest `BEACON` (an older one that has not left is
replaced), then the queue in order. When the queue is full, the oldest of
the least important frames in it makes room, unless the new frame is less
important still, and then that one is dropped. From least to most important:
`RAW` and `LOG`; `POS`; `INFO` and `STATE`; `NOTE` and `REPLY`; `CMD`. Both
kinds of drop are counted.

When the parent changes, the upstream frames still queued move to the new
parent's queue. When the parent is lost, they are dropped.

| type | name | payload after the ID | when |
|---|---|---|---|
| 0x20 | NOTE | event counter (1), key (1: bit 7 = on, bits 0-5 = key index), speed (2) | a key goes on or off |
| 0x21 | POS | up to 28 x [key index (1), depth (1)] | every `pos interval` ms while `pos mode` is not 0: the keys whose depth is news (see "Depth"), and once a second every key |
| 0x22 | STATE | event counter (1), bitmap of keys that are on (5, key 0 = bit 0 of byte 0) | every 100 ms |
| 0x23 | INFO | see below | every second, and at once when a port's neighbour or the parent changes |
| 0x24 | RAW | scan counter (1), first key (1), count (1), count x ADC value (2) | while raw mode is on: every `raw interval` ms one scan, as two frames of 20 keys |
| 0x25 | REPLY | command counter (1), status (1), data | answer to a CMD |
| 0x26 | LOG | text | debugging |

The key index is `5 * column + row`: column 0 is the west one, row 0 the
south one (`pcb/README.md`).

The event counter goes up by one with every note a tile makes, also when
the `NOTE` could not be sent. More than 28 changed depths go out in turn,
over several `POS` frames. A `POS` can be lost on its way (a full queue
drops it early), and a key that lies still afterwards would never be put
right: so once a second a tile says the depth of every key again, changed
or not, as a frame of 28 keys and one of 12. That round repeats what the
tile last said of each key; it is not a new measurement. Each tile starts
its `STATE`, `INFO` and once-a-second `POS` timers at a random moment, so
that the tiles of a keyboard do not all send at once.

`INFO`, 35 bytes: firmware version (2), flags (1: bit 0 = every key's bottom
has been measured, bit 1 = calibrating now, bit 2 = raw mode, bit 3 = the
program runs from slot B, bit 4 = it is on trial, bit 5 = a new program
waits for the next restart; see Firmware update), columns (1),
rows (1), parent port (1, 0xFF = none), hops (1, 0xFF = none), then for each
port W, N, E, S: the neighbour's ID (4, 0 = nobody) and the neighbour's port
(1); then seconds since start (2, stops at 65535), frames dropped for a bad
CRC (2), frames dropped from a full queue (2); then the ports' rates (1: two
bits a port, W in bits 0-1, with the rate's code from "How fast") and why a
port is not faster (1: two bits a port; 0 = it is, or nobody is there, or
the asking is still to come, 1 = the neighbour offers no more, 2 = a try
failed and the next is to come, 3 = four tries failed). A program from
before the two rates sends 33 bytes, and the hub takes that as every port
at 1 Mbaud with nothing to say about it. The firmware version is 0002 from
the two rates on.

`STATE` is what makes lost frames harmless: the hub compares each bitmap
with what it believes. A key the hub holds on that two bitmaps in a row
show off is released; a key it holds off that two in a row show on is
started, at a middle velocity. A `STATE` whose event counter is older than
the last `NOTE` heard was overtaken on the way and is ignored; two such in a
row mean the tile started again, and its counter is taken over. A `NOTE`
whose counter is not newer than the last is ignored and counted; a gap in
the counters is counted as notes lost.

A tile not heard for 500 ms has all its keys released. One not heard for
3 s is dropped from the hub's table.

### Downstream, type 0x11 CMD, hub to tiles

| bytes | field |
|---|---|
| 4 | target ID, 0xFFFFFFFF = every tile |
| 1 | command counter |
| 1 | operation |
| ... | arguments |

A tile accepts a CMD only from its parent port and forwards it on every
other up port, so each tile gets it once.

- **To one tile.** The tile runs it if the counter differs from the last
  targeted command it ran, and answers with `REPLY`. A repeated counter gets
  the same reply again, without running twice. The hub repeats the command
  up to five times, 100 ms apart, until the reply comes; then it says the
  tile does not answer.
- **To every tile.** Nobody answers, so the hub sends it three times, 5 ms
  apart, with the same counter; a tile runs it once. Tiles remember the
  last counter of each kind separately.
- A tile forgets both counters when it forgets the hub. The hub starts its
  counter at a random value and never gives a tile the counter it gave it
  last.

`REPLY` status: 0 ok, 1 no such operation or parameter, 2 bad argument,
3 failed, 4 busy.

| op | name | arguments | does |
|---|---|---|---|
| 1 | PING | | reply |
| 2 | GET | parameter (1) | reply with its value (4) |
| 3 | SET | parameter (1), value (4) | set it, in RAM |
| 4 | SAVE | | write parameters and calibration to flash; the reply comes when that is done (ok or failed); a second SAVE meanwhile: busy |
| 5 | CAL | 0 stop, 1 start, 2 forget | see Keys; the reply to stop carries the number of keys measured (1) |
| 6 | RAW | 0 off, 1 on | stream ADC values |
| 7 | REBOOT | | restart, 250 ms later; busy from a program on trial in its first second |
| 8 | BOOTLOADER | | restart into the ROM bootloader, 250 ms later |
| 9 | QUIET | milliseconds (2) | from 20 ms after it arrives: send nothing on any port, and hear nothing, for that long |
| 10 | FW_INFO | | reply with what the tile runs and what its other slot holds (18) |
| 11 | FW_BEGIN | length (4) | a new program of that length is coming |
| 12 | FW_WRITE | offset (4), 4 to 48 bytes | the next piece of it; the reply carries the offset wanted next (4) |
| 13 | FW_COMMIT | | it is all there: check it, and start it at the next restart; the reply carries the offset (4) |
| 14 | FW_CONFIRM | | the program that runs is to stay |
| 15 | CALL | port (1) | that port calls from now on, HOLD or not ("Which way round the cable is"); busy while the tile clones through it |
| 16 | CLONE | port (1), or nothing | with a port: give the chip behind it this tile's program; without: reply with how far that has got (12) |

The 250 ms let the reply out, and let a repeat of the command still find
the tile there. The 20 ms let what is queued leave. When a quiet begins the
queues are emptied and the parent is forgotten; when it ends every link
starts again (pins the way round they were, `HELLO` at once).

Operations 10 to 14 and 16 are for one tile at a time: sent to every tile,
they are not run. Firmware update, below, says what 10 to 14 do, and "A
blank tile's first program" what 15 and 16 are for. A `REPLY` carries at
most 18 bytes of data.

## Keys (tile)

Scanning, in `tile/main.c`: a timer starts the ADC 16 000 times a second.
Each time, the ADC converts the five mux outputs in one sequence into memory
by DMA; the interrupt at the end files the five values under their keys and
sets the next select value, which has the rest of the step to settle. 8
steps make one scan: 2000 scans a second. The core gets each finished scan
as 40 values in key-index order, with the scan's number. A gap in the
numbers (scans are lost while flash is written) counts as that much time.

For every key, every scan, the core does:

1. **Filter:** `f = (f + raw) / 2`.
2. **Rest and swing.** `rest` is the value with the key up; `swing` is how
   far the value moves from there to the bottom. A sensor's output may rise
   or fall as the key goes down; the sign of the swing says which.
   - At start, `rest` is the mean of the first 64 scans. Afterwards it
     follows the filtered value, and only while the key is idle and the tile
     is not calibrating: slowly (a couple of seconds) while the value is
     within 1/32 of the swing, faster (an eighth of a second) when the value
     is beyond rest on the up side, which means rest was wrong.
   - The swing comes from flash. Without one, it is the `nominal swing`
     parameter and grows whenever a press goes further.
   - Calibration (`CAL start`) forgets the measured swings and records the
     furthest value of each key, either way, until `CAL stop`. A key that
     moved at least 64 ADC counts is then *measured*: its swing is fixed and
     its travel is clamped to it. `CAL forget` goes back to the nominal
     swing. `SAVE` keeps what was measured.
3. **Travel:** `s = (f - rest) / swing`, clamped to 0..1, then through a
   table that undoes the magnet's curve, giving travel `x` from 0 (up) to 1
   (down). `tools/gen_lut.py` makes the table from a model of the field; it
   has to be measured on a real switch before the numbers mean millimetres.
4. **Notes.** Four levels, all parameters, in travel: `lo` 0.15, `hi` 0.60,
   `release` 0.50, `retrigger` 0.10.

   ```
   IDLE  --x >= lo-->  DOWN      remember when x crossed lo
   DOWN  --x >= hi-->  HELD      NOTE on; speed from the time between lo and hi
   DOWN  --x < lo - 0.02-->  IDLE   (a little hysteresis; lo / 2 if lo <= 0.04)
   HELD  --x <  release-->  UP   remember when; follow the lowest x since
   UP    --x <  lo-->  IDLE      NOTE off; speed from the time between release and lo
   UP    --x >= hi-->  HELD      if x had come up to `retrigger` or more below
                                 `release`: NOTE off (speed from release to the
                                 turning point), NOTE on (from the turning point
                                 to hi); else nothing, the key is still held
   ```

   Crossing times are interpolated between the two scans either side, so the
   speed is finer than the scan rate. Speed is in hundredths of full travel
   per second, 1 to 65535 (never 0).
5. **Depth.** For `POS`: 0 to 255. With `pos mode` 1, the travel past `hi`
   of keys that are on (for aftertouch; a key on the floor says 255); with
   2, the whole travel of every key; with 0, nothing is sent.

   A sensor is never quite still, and near rest, where the magnet is far,
   one count of the ADC is almost two of the 255: forty keys that nobody
   touches would each have a new depth every few milliseconds and fill the
   cable. So a key's depth is news only when its sensor has moved
   `pos step` ADC counts from where it was when the last depth was told.
   The two ends are news however near: a key that comes to rest is told at
   0, one that reaches the floor at 255. The step is in ADC counts because
   that is what the noise is constant in. In depth, for a key whose sensor
   swings 600 counts and the default step, it is about 10 of the 255 near
   rest, 4 half way down and 1 near the floor. With `pos step` 0 every
   change of the depth is told.

   After a SET of any parameter and after a CAL the depths may mean
   something else for a key that does not move. The places the sensors were
   at are then forgotten (counted as rest), so a key that is held is told
   again at once, and the keys at rest, which are within a step of it, are
   not.

Tile parameters (GET / SET), all integers, with their defaults and ranges:

| | name | default | allowed |
|---|---|---|---|
| 1 | `lo` (thousandths of travel) | 150 | 10 to below `release` |
| 2 | `hi` | 600 | `release` to 990 |
| 3 | `release` | 500 | above `lo`, up to `hi` |
| 4 | `retrigger` | 100 | 0 to 1000 |
| 5 | `pos mode` | 0 | 0, 1, 2 |
| 6 | `pos interval` (ms) | 5 | 1 to 1000 |
| 7 | `raw interval` (ms) | 20 | 2 to 1000 |
| 8 | `nominal swing` (ADC counts) | 600 | 16 to 4095, or -16 to -4095 for a sensor whose output falls |
| 9 | `pos step` (ADC counts) | 6 | 0 to 255 |

`pos step` 6 is a guess: it wants to be about one and a half times the
largest error a single reading of a still sensor has, and no board has been
measured yet. On the PC, eighty still keys whose readings are up to 3
counts off either way send nothing at 5 and above, some forty depths a
second at 4 and over a thousand at 3.

Flash: the last 2 KB sector holds one record: magic (4), version (2), flags
(2, 0), the contents, CRC-32 (4). A tile's contents are the nine parameters
(4 each) and 40 x (rest, bottom) (2 each); the hub's are its settings. A
record with the wrong magic, version, length or CRC means defaults, and so
does a tile record with a parameter out of range (none is taken). Of each
(rest, bottom) pair only the difference is used: where rest is today is
measured at every start. `rest == bottom` means the key was never measured.
Writing takes about 18 ms, during which the chip stands still; if it fails,
the old record is gone too.

## Hub

### Tiles and where they are

The hub keeps a table of up to 32 tiles: ID, last heard, the `INFO`
contents, the keys that are on and the note each started. From the neighbour
lists it lays the tiles on a grid: the tile on the hub's cable is at (0, 0);
a tile on another's E port is one to the right, on its N port one up, W
left, S down. Then it shifts everything so the smallest `u` and `v` are 0:
a tile that joins to the west or the south of them all moves every other
tile, and the notes of its keys with it. A key that is down keeps the note
it began with, and each `ev` line of a key that goes down says the place
its tile had then, for a program that makes its own notes of the keys and
must not be a `tiles` behind.
Links that disagree with the grid (an E port cabled to an N port, two tiles
wanting the same place) are reported by `grid` and ignored for the layout.
A tile that cannot be reached from the root has no place and makes no notes.

### Notes

Tile `(u, v)`, key `(c, r)` is lattice point
`a = 8u + c`, `b = 5v + r - floor(a / 2)` (`tilegeom.axial`). One step in
`a` is the key up and to the right, one step in `b` the key straight up.

A key is `steps = a * step_a + b * step_b` steps of the tuning away from
the key at (0, 0). The tuning is `divisions` equal steps to `period` cents:
12 to 1200 as it comes, 31 to 1200 for 31 notes to the octave, 13 to 1902
for Bohlen-Pierce. A step is a cent or more (`divisions` cannot be above
`period`), and the two steps of a layout are 1200 at the most.

The layouts with a name are worked out from the tuning (`notes_layout`).
Each interval is the number of steps nearest to it, with the fifth as
701.955 cents and the major third as 386.314; the tone is two fifths less
an octave:

| | up-right (`stepa`) | up (`stepb`) | 12 | 19 | 31 | 53 |
|---|---|---|---|---|---|---|
| `harmonic` | major third | fifth | 4, 7 | 6, 11 | 10, 18 | 17, 31 |
| `janko` | three octaves less five fifths | tone | 1, 2 | 2, 3 | 3, 5 | 4, 9 |
| `wicki` | fifth | tone | 7, 2 | 11, 3 | 18, 5 | 31, 9 |
| `fifths` | fifth | octave | 7, 12 | 11, 19 | 18, 31 | 31, 53 |

`janko`'s first step is the small one of the tuning's diatonic scale, a
semitone in twelve; with other divisions it is the layout known as
Bosanquet's, and the console takes that name too. `layout custom <a> <b>`
is any two steps. When `divisions` or `period` changes, a layout that had
a name is worked out again for the new tuning, and one that had none stays
as it is.

What a key sends depends on `mpe`.

**`mpe 0`: one channel, and the synth has the tuning.** `note = base +
steps` on MIDI channel `channel`: a note number to every step. In twelve
divisions that is the ordinary keyboard. In any other the synth has to be
given the same tuning, as one that goes up a step with every note number
(a Scala file does that, in synths that read them). `tune` does nothing
here. Two keys can be the same note. The hub counts the keys held on each
note: a second key on a note that sounds sends note off and note on again;
the note off goes out when the last key lets go.

**`mpe 1` to `15`: MPE, and the hub has the tuning.** The key's pitch is
`100 * base + tune + steps * period / divisions` cents above MIDI note 0.
It goes out as the nearest of the twelve notes and the pitch bend that
makes up the rest, 50 cents either way at the most, on a channel the note
has to itself where that can be. The numbers are from the MPE
specification (MIDI Manufacturers Association, version 1.0):

- The lower zone: master channel 1, member channels 2 to `mpe + 1`.
  `channel` means nothing here.
- A note begins with three messages on its member channel: pitch bend,
  channel pressure 0, note on. It ends with note off, after channel
  pressure 0 if there was any.
- The pitch bend's full swing is `pitchbend` semitones, 48 as it comes,
  which is what a synth takes when it is told of a zone. A bend is then
  right to 0.3 cents. A smaller range is finer (0.01 cents at 2). The
  synth has to have the same range: the hub tells it, and a synth that
  does not follow has to be set by hand, or every note is off.
- Which channel (`voice_choose`), the best there is: a free one that
  played this very note last; else the one that has been free longest;
  else, with none free, one whose notes have the bend this note needs,
  the one with the fewest notes. A channel has one pitch bend, so notes
  with one bend can share it and stay in tune: in twelve divisions that is
  any two notes, in 31 only notes that are octaves apart.
- When every channel sounds a note with another bend, the new note takes
  the channel with the fewest and oldest notes, and those end at once: a
  note cut short is better than two out of tune. Their keys stay down and
  silent, as keys without a note. So `mpe` is the number of pitches that
  can sound together outside twelve divisions, and 15 is the most there
  is.
- Two keys that are the same note get a channel each while there are
  channels, and both sound. On one shared channel it is as without MPE:
  struck again, and one note off when the last key lets go.
- What tells a synth the zone (`hub_midi_listener`): on the master
  channel "reset all controllers" and the MPE configuration message
  (registered parameter 6 = `mpe`), then on every member channel the
  pitch bend sensitivity (registered parameter 0 = `pitchbend`) and "all
  notes off". It goes out when `mpe` changes, when `pitchbend` changes in
  MPE, after `panic`, when USB comes up, and when a program begins to
  take MIDI after nobody did. `set mpe 0` sends a zone of no channels,
  which is how MPE is switched off at the synth.
- Changing `mpe`, or `pitchbend` in MPE, ends every note first. The keys
  that are down stay silent until they are struck again.
- Left out: the third dimension (controller 74), which these keys do not
  have, and pitch bend while a note sounds. The upper zone is never used
  and never touched.

A key ends the note it started, on the channel it started it on, whatever
the settings say by then.

Speed becomes MIDI velocity through a curve with three numbers: the speeds
that give velocity 1 and 127, and a bend. Between them the velocity follows
the logarithm of the speed.

`POS` becomes aftertouch for keys that are on, when the hub's `aftertouch`
setting is 1. The tiles send `POS` only when their `pos mode` is 1 or 2,
so both have to be set. The pressure is 0 up to the depth `atfrom` and
grows evenly to 127 at depth 255. With `pos mode` 1 a depth is the travel
past the `hi` level, and `atfrom` 0 is right. With `pos mode` 2, the whole
travel, `atfrom` is the depth at which pressure is to begin (153 is `hi`
as it comes). Without MPE it is polyphonic key pressure. In MPE it is the
channel pressure of the note's channel, sent when it changes; on a shared
channel it is that of the key struck last, and when that key lets go the
channel's pressure goes to 0 and stays there.

The hub also keeps the depth each key was last said to have, and `depth on`
prints the depths on the console as they change, for a program that wants
the keys' travel itself and not MIDI:

```
depth <tile> <key> <depth> [<key> <depth>]...
```

It is made so that a program that reads slowly gets a late picture and
never a wrong one. Changes are not queued. The hub marks the keys whose
depth the computer has yet to be told, and each pass it writes, a tile
after another, one line with that tile's marked keys as they are by then: a
key that moved three times since its tile's last line is in the next line
once. A line goes out whole or not at all, and only while it leaves half of
the console's 4096 characters free for answers to commands and for key
events, which are queued and can still be cut short when that half fills
up. Marks that find no room wait: that tile's next line begins with the key
that had to wait, and the tiles take turns at going first.

When the stream is switched on, the keys that are not at 0 are told first,
so that every key the lines have not mentioned is at 0. The keys of a tile
that is no longer heard go to 0, and so do those of a tile that has sent no
`POS` for three seconds: its `pos mode` was set to 0, or it started again
and came up with another. (Three of its once-a-second rounds would have to
be lost in a row for that to be wrong, and then the next round puts it
right.) During a bridge nothing is printed and the marks wait.

### USB

One device, two functions (TinyUSB, port 0 = the full-speed port on PA11 and
PA12), IDs 0x1209:0x0001 (a test ID, see the README). The chip's VBUS pin is
not wired; the controller is told not to wait for it.

- **MIDI:** note on, note off, polyphonic aftertouch; in MPE pitch bend,
  channel pressure and the control changes that set up the zone. If no
  program takes the messages for a quarter of a second they are dropped
  and counted instead of piling up; when one takes them again it first
  gets "all notes off", and in MPE the zone. Nothing the computer sends
  over MIDI is read.
- **Serial port (CDC):** a console of text lines. Each command answers with
  lines and then `ok` or `error: ...`, and the console says nothing unasked.
  It lists tiles and their grid, shows and sets the hub's settings and the
  tiles' parameters, starts and stops calibration, saves, shows the power
  state, and switches on streams of lines: every key event with its tile,
  key, speed, note, velocity and the tile's place (`events on`), how far
  down the keys are (`depth on`), or one tile's ADC values
  (`adc <tile> on`).
  `firmware/README.md` lists the commands.
- `bridge <baud> [n|e|o] [straight|swapped]` turns the serial port into a
  plain UART on the hub's cable, for talking to a tile's ROM bootloader.
  All notes are let go and the hub says nothing on the cable meanwhile. The
  bridge ends when the program on the computer closes the serial port (lets
  go of DTR) after at least one byte went through, or with the USER button.
- `bootloader <tile> [ms]` sends that tile into its ROM and then tells every
  other tile, and the hub itself, to keep quiet for that long (20 s unless
  told), so that nothing but the bridge speaks on the cables. A bridge that
  begins inside such a quiet does not end it: when the bridge is over and
  the quiet is not, the hub keeps silent until the quiet's time is up.
- `hold on|off`, `call hub`, `call <tile> <port>`, `clone <tile> [port]`
  and `power cycle [ms]` are what a keyboard of blank tiles gets its
  programs with: "A blank tile's first program".
- `fw <tile|hub> ...` shows what a node runs and gives it a new program, 48
  bytes to the line. For a tile each line is one `CMD`; for the hub the
  console calls the same code. See Firmware update.

### Power

The hub board has two inputs and one output, `VIN`, to the tiles:

- The PD port: a CH224A asks the charger for a voltage. The hub tells it
  which over I2C (about 10 kHz, and only while the charger's voltage is
  there: the chip is powered from it) and reads back what was agreed.
- The USB port to the computer: 5 V. Its CC pins say how much the computer
  offers (0.5, 1.5 or 3 A).
- Each input reaches `VIN` through an eFuse (TPS259470A) that the firmware
  switches. They limit the current, block reverse current, and report
  faults. The hub measures `VIN`, both inputs, both currents and both CC
  pins, a thousand times a second.

The policy is one state machine in the core (`core/power.h`), fed with
millivolts, milliamps and pin states, answering with the two enables, the
current limit select and the voltage to ask for:

- The hub asks for the `pd` setting: 15 V unless set to 12, 9 or 5. If the
  charger does not settle on it within 1.5 s the hub asks one step lower
  (15, 12, 9), and after 9 it takes what there is.
- PD input ready, at most 17 V, and known for what it has: PD path on,
  host path off. Ready means within an eighth of the voltage asked for and
  steady for 50 ms, or about 5 V when 5 V is what was asked for or all
  that is left. Known means a number of the charger's that stands, or the
  settings' word for a supply that gives none (`plain`), both below; a
  supply with neither is not used. The hub gives the charger time to say
  its number: 1 s at a raised voltage, 1.5 s at 5 V. 20 V is never asked
  for and never switched through.
- Only the computer's 5 V: host path on; off while the bus is suspended,
  and off until the computer has configured the device. The CC pins say
  what the computer offers, and are believed once they have said the same
  thing for 12 ms: a computer that speaks USB PD sends its messages on one
  of them, and a reading taken during a message means nothing. After that
  less counts at once, more after another 100 ms. The eFuse's limit is
  0.5 A, and 1.43 A while the offer is 1.5 A or more.
- Tiles that are off wait for a charger that is still being asked, though
  the computer is there: what they draw is known only once they are on,
  and the computer need not be the one to find out. With a supply on PWR
  that follows no ask and gives no number, that is 4.5 s (three asks)
  before the computer gets them; `power` says `pd wait` meanwhile.
- Going from one input to the other, both paths are on for 20 ms so the
  tiles do not lose power: an eFuse that is on and blocking takes over
  within 50 us of the other's going, where one that has to start ramps up
  over milliseconds (TPS25947 datasheet, 8.2.5). Only an input that may
  feed the tiles at that moment stays on like that: not a computer that
  is suspended or has not configured the device, not a charger that was
  pulled out, gives more than 17 V, or has lost its number. That one is
  off at once.
- An input takes the tiles over only if it has what they draw: the most
  they drew in the last 100 to 200 ms, as watts, against its budget
  (below). If it has not, they stay where they are, as long as that input
  may go on feeding them (`power` says so: `the tiles stay on the
  computer: the charger has less than they draw`); if it may not, they go
  off and stay off, as tiles do that drew too much.
- A fault (the eFuse's flag for 20 ms with `VIN` below 95 % of the source,
  or `VIN` below 80 % of the source for 10 ms once the path has been on for
  100 ms): off, wait a second, try again; after three faults in a row, stay
  off until a source is unplugged or the console says `power retry`. Ten
  seconds without a fault clear the count.

An eFuse's limit is set by a resistor: 1.67 A on the charger's path, 0.5 or
1.43 A on the computer's. It protects the board. It knows nothing of what
the source can give, so the policy also keeps a budget for each path:

- The computer: its offer less 50 mA for the hub itself. 450 mA from a
  port that says nothing, 1450 mA from one that says 1.5 A, 2950 mA from
  one that says 3 A. The offer is the one that was taken, or what the pins
  say at this moment if that is less: the 12 ms it takes to believe them
  are part of the time the tiles may be over a smaller offer, not time
  before it.
- A charger: the current it says it has at the voltage it gives (the
  CH224A's register 0x50, read every 200 ms). The rules for that number
  are the next section.
- A supply on the charger's socket that never gives a number may be
  anything, a phone charger or a computer's port, at 5 V or (a charger
  that raises its voltage by other means than USB PD: the CH224A speaks
  several) at more, and the hub cannot find out what it has. It is not
  used, and the computer goes on feeding the tiles as if it were not
  there, until the `plain` setting says what it may be asked for: mA at
  5 V, up to 5000, and the same watts at a higher voltage (`plain` 3000
  is 1000 mA at 15 V). 0, which is how the hub comes, says nothing. `plain`
  speaks only for a supply that gives no number at all: one that gave a
  number and lost it is not used until it gives one again.

#### A charger's number

A number is one voltage's: 3 A at 5 V says nothing about 15 V, nor the
other way round. The policy holds the charger to a number only while it is
sure which voltage the number belongs to.

- The hub knows how old the number is (when the chip was last asked and
  gave it). One counts only if the chip was asked for it after `V_PD` had
  been at rest for 50 ms, and with `V_PD` at that voltage now.
- The voltage the number belongs to is the one `V_PD` came to rest at.
  Somewhere else is more than an eighth away, and at least 1 V, for 10 ms:
  15 V that sags to 13.2 V under the tiles is 15 V still, a spike is not a
  move.
- The number is taken back, and the charger not used, the moment `V_PD`
  has gone somewhere else like that; or the CH224A's PG pin has been gone
  for 10 ms, having been there once the charger was done changing over
  (1.5 s after the last ask; a chip that never raises PG is not held to
  it); or the chip says that there is no number (no USB PD agreement). The
  charger has agreed to something else, and what it has there, nobody
  knows yet. A number counts again when the chip was asked for it 50 ms
  after that; 500 ms if the tiles were on the charger, since a charger
  that changes its terms may do it in more steps than one.
- A chip that does not answer leaves the last number standing until it is
  500 ms old, no longer. 20 ms before that the tiles go over to the
  computer, if it is there and has what they draw, while the charger may
  still feed them for the overlap.
- For 1.5 s after a voltage was asked for or a number was taken back, the
  chip may still say the number from before: then the lowest it has said
  since holds, never more than either.
- When the hub itself asks for another voltage (`set pd` with a charger
  there) the tiles are off the charger first, until it has settled at the
  new voltage and said what it has there: 60 ms after the voltage arrives,
  and the time to the chip's next answer. So `set pd` with the tiles on
  the charger restarts them. With the computer there and enough for them
  it feeds them meanwhile, but there is no overlap on the way out (the
  charger is no input that may feed them any more), only on the way back.
  Asking for the voltage that is already set does nothing.

Tiles that were on a charger whose number was taken back have had their
source give way under them, as much as on one that went away and came
back: that is counted (below), and three in a row lock the tiles off.

How the CH224A's register and its PG pin behave while a charger changes
over is not known from its datasheet, and these rules lean on both. So
`power` counts every time a number was taken back since the hub started,
with the reason of the last (`charger's number: taken back ...`). One or
two more with each `set pd` belong to it. A count that grows with a
charger left alone is a rule that takes the chip's noise for a change.

#### Over the budget

The current is the one the eFuse reports, which may be 15 % short of the
truth. If 115 % of the reading is above the budget for 40 ms, the path
goes off and stays off (`locked`), with no second try: it would find the
same tiles. Time over the budget adds up and time under it takes as much
away, so tiles that fall over at a limit and start again, over and under
by turns, end the same way. (Type-C gives a sink 60 ms to follow an offer
that became smaller, and the 40 ms count from the first reading of the
pins that shows it. The eFuse's own limit follows once the pins are
believed, after 12 ms.) The count runs from the moment a path is switched
on, and each path's count is its own. What the tiles take to start is over
long before: the eFuse brings the output up at 2 V/ms, which charges ten
tiles' capacitors with 0.2 A. So tiles that are too many from the start are
off 40 ms after switch-on, and until then the eFuse's resistor is the only
limit: 0.5 A (0.575 A at most) on a port that says nothing, beside the
hub's own 50 mA.

The policy looks once a millisecond, and the 40 ms hold when it cannot. A
look that finds the tiles over the budget counts all the time since the
look before, however long that was: they may have been over all along. One
that finds them under takes off 5 ms at most. On the board the look does
not wait for the PD chip (an I2C transfer takes 4 ms, 20 ms when the chip
hangs: the look goes on from inside the wait), and the chip does not start
erasing flash (16 ms a sector at most, during which nothing runs) while a
count is running: it waits for the count to end, one way or the other, and
looks again right after the erase.

In tiles of 1.2 W (0.24 A at 5 V):

| source | budget | tiles |
|---|---|---|
| a computer's port that says nothing | 450 mA | 1 |
| one that says 1.5 A | 1450 mA | 5, close to the eFuse's 1.43 A (1.25 A at its lowest) |
| one that says 3 A | 2950 mA | 5: the eFuse's 1.43 A |
| a supply on PWR that says nothing | none | not used |
| the same at 5 V, `plain` 500 | 500 mA | 1 |
| the same at 5 V, `plain` 2000 | 2000 mA | 6: the eFuse's 1.67 A (1.45 A at its lowest) |
| the same at 12 V, `plain` 3000 | 1250 mA | 10 |
| a charger with 1 A at 15 V | 1000 mA | 10 |
| a charger with 3 A at 15 V | 3000 mA | 18 to 20: the eFuse again |

Tiles beyond an eFuse's own limit do not get that far. The eFuse holds the
current at its limit, `VIN` falls, and that is a fault of the first kind,
with its three tries: three tiles on a port that says nothing, say. A
short looks the same from here, so the console's line for such a fault
says what the path carried and what the source had for the tiles (`eFuse
flag on the computer path, 3 in a row, at 500 mA (the computer has 450 mA
for the tiles)`), and the rest is for the one who reads it.

The lock lifts by itself when the source it was about has enough for what
the tiles drew: the same watts at the voltage it gives now, against the
budget it has now. A port that begins to offer more does that, `set
plain`, and a charger at another voltage once its number has settled. A
charger that becomes usable (ready, and known for what it has) lifts a
lock that came from the computer's path: at once and with three tries of
its own if the fault was a short or the like, since it may have what the
computer had not; and if the fault was what the tiles drew, when it has
that much. `power retry` lifts every lock.

Unplugging a source lifts a lock too, with one exception. Tiles that are
off for what they drew are still there, whichever plug is pulled. If the
source they were too many for is pulled and the other input is there, the
lock is that one's now, at its voltage, and lifts when it has enough for
them; if the other input is pulled, the lock stays. With nothing left
plugged in, it is a new start.

A supply that has less than it says, or says nothing while `plain` is set
too high, gives way under the tiles: its voltage goes, the tiles go off
with it, and it comes back. An input that feeds the tiles, disappears and
is back within 3 s is counted, and so is a charger whose number was taken
back while it fed them. Three in a row, without ten good seconds between
them, and the tiles stay off (`locked`) until a source is unplugged or
`power retry`; while the charger is the one that gave way, the computer
does not feed them either. A plug that stays out for 3 s clears the count,
and a computer that comes back while the charger feeds the tiles is not
counted.

What this does not see, and what it costs:

- a charger that says a number and has less: the chip reports what the
  charger said, and nobody measures what it can do. It gives way, above;
- a charger that says a smaller number at the same voltage: the chip is
  asked every 200 ms, so the old number holds for up to that long, and
  then the 40 ms;
- a chip that does not answer while `V_PD` and PG stay as they were: its
  last number stands for 500 ms;
- the 10 ms it takes a move of `V_PD` to count, during which the old
  number still stands;
- a supply that sags and stays above 4 V;
- one that gives up only after more than ten seconds, each time;
- on the computer's path, a dip that takes the hub down with it: the hub
  lives on that 5 V, and starts again knowing nothing. A computer that
  cuts its port before the 40 ms are over does that, and finds the same
  tiles the next time;
- currents below 0.5 A exactly: the eFuse's monitor is specified from
  0.5 A up, and the 15 % are its limit's tolerance at that current. A
  meter on the first board settles it (`BRINGUP.md`);
- what a PD message on a CC pin reads as. The pins reach the ADC through
  10 k and nothing else, and 12 ms is the time the Type-C specification
  gives a sink for this (tPDDebounce, 10 to 20 ms). No board has been
  measured;
- how the CH224A's PG pin and its register behave while a charger changes
  its voltage: the datasheet says little, and no board has been measured.
  The rules above take the careful reading (PG gone, or no number, means
  no agreement), and the price of a chip that says such things in passing
  would be tiles that restart, half a second or more each time, and lock
  off after three. `power` says which rule it was;
- a charger and a computer, tiles that are too many for the charger and
  would fit the computer: they go on the charger, since nobody knows what
  they draw before they are on, and lock off there. Unplug the charger.

### LEDs and buttons

- POWER: lit while the tiles are fed, blinking fast while the hub waits to
  try again after a fault, slowly once it has given up, else dark.
- STATUS: lit with at least one tile on the cable, blinking slowly with
  none, flickering during a bridge, dark while the computer has not set USB
  up.
- USER button: every note off (`panic`); during a bridge, ends the bridge.
- BOOT button, held while the hub gets power: the ROM's USB DFU.

## Firmware update

Every tile and the hub take a new program through the hub's USB: a tile
over the cables, wherever among the tiles it is, and the hub from its own
console. `core/fw.h` and `core/fw.c` are the code, the same in both programs
and in the bootloader. `tools/update.py` is the program on the computer.

### What is in the flash

256 KB in 2 KB sectors, a tile's and the hub's alike:

| address | size | holds |
|---|---|---|
| 0x08000000 | 8 KB | the bootloader (`boot/`) |
| 0x08002000 | 122 KB | slot A |
| 0x08020800 | 122 KB | slot B |
| 0x0803F000 | 2 KB | nothing |
| 0x0803F800 | 2 KB | the settings record (Keys, "Flash") |

A slot holds one program image and, in its last 16 bytes, a *trailer*. The
program is linked twice, once for each slot's address, and a node is sent
the image for the slot it does not run from. Nothing is ever copied from
slot to slot, and the program that runs is never the one being written.

An image is the program's binary. 0x200 bytes in, behind the vector table,
is its header: magic "PIMG" (4), kind (1: 0 tile, 1 hub), 0 (1), version
(2), the address it was linked for (4), its length (4). Its last four bytes
are the CRC-32 of everything before them. An image is *whole* when the
header fits the slot it is in, the checksum is right, its first word is a
stack pointer in RAM and its second a start address inside the image.
`tools/mkimage.py` fills in the length and the checksum after the link.

The trailer is four words: magic "PTRL", sequence number, tried, ok. A word
of flash can be written once after an erase, so a trailer only ever gains
words, and the words it has say how far its image got:

| state | trailer | means |
|---|---|---|
| NONE | erased | the image was put there from outside (ROM, SWD) |
| PARTIAL | sequence number, no magic | being received, or that was cut short |
| NEW | and the magic | received and checked, never started |
| TRIED | and tried | the bootloader started it once |
| GOOD | and ok | it ran and was confirmed |

The sequence number is the running image's plus one: of two images, the
higher is the newer. A word that is not erased counts as written whatever
it reads, since the power may have gone while it was written.

### The bootloader

The chip starts in the bootloader after every reset. It looks which slots
hold a whole image and starts the first of these:

1. A NEW image, the newer of two, after writing its `tried` word. That
   start is the image's *trial*, and the bootloader starts the watchdog
   (about 4 s) before it: a program that hangs is restarted. If the word
   cannot be written, the image is not started.
2. A GOOD image, the newer of two.
3. An image without a trailer.
4. A TRIED image: nobody confirmed it, but it is better than no program.
   (It still counts itself on trial, and restarts every minute until it is
   confirmed. The network cannot bring a chip here; a programmer can.)
5. The chip's ROM bootloader.

A PARTIAL slot is never started, whatever is in it. So a new program gets
one start before somebody confirms it: any restart during its trial, be it
its own, its watchdog's or the power's, ends in the program that ran before.

The bootloader has no clock but the 8 MHz the chip starts with, and one
pin: BOOT0, which it reads and then holds low on a chip that holds a tile's
program ("A blank tile's first program"). That one word is all it writes.
It is not replaced through the hub.

### Receiving a program

The running program writes the other slot. For a tile these are the `CMD`
operations 10 to 14; for the hub the console calls the same functions.

- **Begin**, with the image's length. Erases the other slot's first sector
  and its last, and writes the new sequence number into the trailer: from
  here on the slot is PARTIAL. A program on trial answers busy: the other
  slot is then the only program known to work.
- **Write**, with an offset and 4 to 48 bytes, a multiple of 4. The offset
  has to be the one the node wants next, and every reply says which that
  is, so a sender that missed a reply knows where to go on. The slot's
  other sectors are erased as the writes reach them. What was written is
  read back. After an erase that failed the same write may be tried again;
  after a write that failed the image is closed (the next offset is 0) and
  has to be begun again.
- **Commit.** The image is checked as a whole, and its kind and length
  with it. Then the trailer's magic is written, the last word of all: the
  image is NEW, and the bootloader starts it at the next restart. A commit
  said twice answers ok.
- **Confirm.** A running program that is on trial becomes GOOD. Any other
  answers ok and changes nothing.
- **Info**, 18 bytes: the running slot (1: 0 A, 1 B), its state (1: 0 NONE,
  1 NEW, 2 TRIED, 3 GOOD, 4 PARTIAL), the other slot's state (1), flags (1:
  bit 0 = the other slot holds a whole image, bit 1 = receiving, bit 2 = an
  image was committed since this program started), the running image's
  version (2) and CRC (4), the other image's CRC (4, 0 without a whole
  image), and while receiving the offset wanted next (4).

While flash is erased (18 ms a sector) or written the chip stands still, as
it does for the settings record. A tile's program is nine sectors, and the
trailer's sector makes ten.

A program on trial says so in `INFO` (bit 4), reloads the watchdog every
round of its main loop, and restarts when it has run for 60 s without a
confirm. In its first second it answers `REBOOT` with busy: the hub says a
command up to five times, and that `REBOOT` is the one that started the
trial, said again. Obeyed, it would end the trial at once.

A program that the bootloader did not start from a slot (one from before
there was a bootloader) answers operations 10 to 14 with "no such
operation".

### The power, and the order of restarts

The tiles have their power through the hub's two eFuses, and those are off
while the hub's chip starts: their enables have pull-downs, and the program
switches them on once it has looked at its inputs. So every restart of the
hub is a power cut for every tile, and a tile that gets power starts in its
bootloader:

- a tile that holds a NEW image starts it, on trial;
- a tile on trial is back in the program before;
- a tile that was receiving has a PARTIAL slot, and runs what it ran.

The update is built around this. First every node gets its image, and
nothing restarts. Then, if the hub got one, the hub restarts, once, and
every tile with it: all the trials begin together. Only when the hub got
none are the tiles told to restart. A node on trial is never restarted on
purpose.

The same cut is the way back for the whole keyboard. A hub program that
nobody confirms restarts after a minute (after 4 s, if it hangs) into the
old one, and that restart ends every tile's trial too.

The simulator plays this when a test sets `hub_feeds`: a hub that restarts,
hangs or sits in its ROM takes every tile down, and they start afresh 300 ms
after its program does.

### tools/update.py

1. Asks the hub for its tiles, and every tile and the hub what it runs.
2. Reads the four images (tile and hub, slot A and slot B). A node gets the
   one for the slot it does not run from; a node that runs this build
   already gets nothing.
3. Confirms what an earlier run left on trial, and takes away a program of
   another build that waits in a slot for the next restart (by beginning a
   new one there). Then sends each image, 48 bytes to a console line, and
   checks that the node holds it as NEW.
4. Restarts: `reboot hub` if the hub got a program, and then waits for the
   hub's serial port and for every tile to be back. A tile that still runs
   its old program with the new one waiting is told to restart (`reboot
   all` when there are several and no tile is on trial, else by name), and
   up to twice again, by name.
5. If every node runs its new program, and every tile that was there
   before is there again, within 45 s of the restart: confirms each one.
   If not, it confirms nothing, and within a minute everything runs what it
   ran before.

A run that was cut off, wherever, is taken up by the next: an image that a
node holds whole is not sent again, and a node that is trying this build is
confirmed.

### What it cannot reach

A chip without the bootloader: a blank one, or one flashed with a plain
program. Its first program is a *factory file* (`mkimage.py factory`): the
bootloader, the image for slot A, and erased flash up to 0x0803F000, so
that slot B and both trailers are empty afterwards and the settings stay.
It goes in through the chip's ROM: the hub's over USB DFU, a tile's through
the cables. `tools/flash_tile.py` writes the file into the tile on the
hub's cable, by whichever of that tile's ports the cable is in, and with
`--blank` has every tile that holds a program give its blank neighbours
one: the next section.

The bootloader itself: it is 2 KB of code that should never have to change,
and a network update of it could not be undone.

## A blank tile's first program

A new tile's chip is blank, and has to get the bootloader and a program
without anybody touching the tile: the keyboard is put together, the hub is
plugged into the computer, and `tools/flash_tile.py --blank` does the rest.
The tile's board has four things for this (`tile_circuit.py`, "boot";
`pcb/README.md`), and the firmware the rest. None of it has met hardware.

### What the board does

- **BOOT0 has a capacitor.** It fills from 3.3 V, far enough within half
  a second for the pin to read high and all the way within two, unless
  the pin is held low, and every program of ours holds it low. So it
  fills only on a chip that runs no program of ours: a blank one, or one
  in its ROM. When such a chip restarts, BOOT0 is high and the chip starts
  its ROM bootloader. Without power the capacitor empties through the
  pin's own pull-down, in seconds: it keeps its charge through a cut of a
  few hundred milliseconds, and has lost it after about fifteen seconds.
- **The ROM hears all four ports.** It listens on USART2 and USART3, which
  are the W and S ports, and on USART1, which the board taps onto the N
  and the E port: USART1's receive pin (PA10) hears both ports' receive
  lines through two diodes.
- **It answers on the port it was asked on, and on no other.** USART1's
  transmit pin (PA9) reaches the N and the E port's transmit line through
  4.7 k each, by way of two gates. A latch (U4) remembers which of the two
  ports' receive lines was low last; a decoder (U5) passes PA9 to that
  port's resistor and holds the other port's high. So the answer to a
  byte goes back where the byte came from, and the other port sees a
  pull-up. PA9 has a pull-up of its own, because a blank chip lets the
  pin float until its ROM has been called.
- **Pull-ups** on every receive line the ROM or the latch listens to, so
  that a port with no cable in it does not look like a byte.

The ROM listens the way a port starts, on pin B, and answers on pin A. It
measures the speed by the first byte it hears, which has to be 0x7F, on
whichever of its UARTs that byte comes; then it serves that UART alone. A
first byte that is anything else, a `HELLO` at 1 Mbaud for one, leaves it
with a wrong speed until the chip restarts, and not with its mouth shut:
the manual (PM0007) has it answer the byte it measured by, whatever that
was, and says nothing of what it does with the bytes after. So the rule
for everything below is that no byte reaches a ROM but its caller's.

A chip that is in its ROM stays there. Nothing holds BOOT0 low any more, so
every reset finds the pin high again: the ROM's own Reset Device, and a
short power cut. Two things lead out: the ROM's jump (Go) into a flash that
holds the bootloader and a tile's program, as below; and about fifteen
seconds without power, after which a chip with a program starts it, and a
blank one is where it was when it was new. That holds for a tile sent
there on purpose too (`bootloader <tile>` on the console).

### What the programs do

- **The bootloader** looks whether the chip holds a tile's program (either
  slot's header says so). If it does: BOOT0's pin, PF11, is read. High
  means that the ROM started the bootloader, by its Go command, with the
  capacitor still charged. The bootloader then drives the pin low, starts
  the watchdog at about 200 ms and waits for its reset: the capacitor is
  empty by then, and the chip starts as after any reset, with nothing left
  of what the ROM had set up. Low: it drives the pin low and goes on. On a
  hub, and on a chip without a program, it does not touch the pin: the
  hub's BOOT0 has a button to 3.3 V on it.
- **The tile's program** holds PF11 low for as long as it runs, and drives
  PA9 high. With PA9 high both of the decoder's outputs are high, whatever
  the latch says: the tap is a 4.7 k pull-up on the N and on the E port's
  transmit line, and no more. (The latch goes on following the two
  receive lines while the program runs. Nobody looks.)
- **Ports are silent until called** ("Which way round the cable is"), so a
  tile that runs says nothing into a blank neighbour's ROM. In normal use
  the calls spread from the hub by themselves. With `hold on` on the hub's
  console they do not: the hub's beacons carry the HOLD flag, and then the
  hub and every tile call only on the ports they are told to (`call`).
  What a node was told it forgets when it restarts.
- **`power cycle [ms]`** on the console: the hub takes the tiles' power
  away for that long (300 ms unless told; 50 to 5000) and gives it back.
  It first waits until the tiles have had power for 2.5 s, so that every
  capacitor that is going to charge has; it forgets its own call; and it
  says `ok` when the power has been back for 250 ms (the ROM wants 200 ms
  before its first byte). After it, every blank tile sits in its ROM, and
  every other tile runs and is silent.
- **A tile programs its neighbour**: `CMD` 16, CLONE, with a port. The tile
  turns that port into a UART at 115200 baud, 8 bits, even parity, and
  plays the computer to the ROM at the other end (`core/clone.c`):
  1. 0x7F, with the pins one way round and then the other, twice over; 50 ms
     for the answer each time. No answer: nobody is there (or a tile that
     runs, which hears noise and stays silent).
  2. Get ID, to see that the answers make sense before anything is erased.
  3. Erase, a sector at a time: the bootloader's four, the sectors the
     program covers in its slot, that slot's last sector, and the other
     slot's first and last. The settings' sector is left alone.
  4. Write the program: the tile's own, the image it runs, into the same
     slot. Then the bootloader, the tile's own, without its first 256
     bytes.
  5. Read all of that back and compare.
  6. Write the bootloader's first 256 bytes, with the vector table the chip
     starts from, and read them back. Until here a chip that got only part
     of it cannot start anything, and is in its ROM again after the next
     power cycle.
  7. Go, to the start of flash: the neighbour's bootloader runs, sees PF11
     high, and restarts into the program as said above.

  The tile goes on with everything else meanwhile. CLONE without a port
  asks how far it is: state (1: 0 never, 1 running, 2 done, 3 nobody
  answered, 4 failed), port (1), step (1: 1 the 0x7F, 2 Get ID, 3 erase,
  4 write, 5 read back, 6 the first 256 bytes, 7 Go), error (1: 1 no answer
  in time, 2 the ROM refused, 3 a byte that is no answer, 4 read back
  differs, 5 this tile's own program or bootloader is not fit to copy),
  bytes written and read back so far (4), and in all (4). A port that is up
  or calls, or a second CLONE while one runs, is refused with busy. A tile's
  program of 21 KB and its bootloader take about seven seconds.
- The hub holds no tile's program. The tile on the hub's cable gets the
  factory file from the computer, through the console's `bridge`, as
  before.

### tools/flash_tile.py --blank

`hold on`, then rounds, then `hold off`. One *round*:

1. `power cycle`; `--cut-ms` gives the cut another length than the hub's
   300 ms.
2. In the first round: `bridge`, and 0x7F on the hub's cable, both ways
   round. If a ROM answers, the tile there gets the factory file, as
   without `--blank`, and the ROM's Go. In every round: `call hub`, and
   the tile on the hub's cable appears in the hub's table. If none does,
   that is the end: there is nothing to start from.
3. For every tile the hub has placed, and every port of it but the one
   towards the hub where the hub knows no neighbour: `clone` there, asked
   five times a second how far it is. When it ends with done or with
   nobody, `call` there. After a done the script waits for the new tile,
   up to 4 s; after a nobody it goes on at once, and a neighbour that has
   had its program all along answers the call meanwhile. The table is read
   afresh before every port, so a new tile's ports are next. A port is
   asked once in a round. When no port is left, the round is over 1.5 s
   after the last call or the last new tile.

A tile with a program is never written: to it the 0x7F is noise, it stays
silent, and the clone ends with nobody. What a tile gives is its own
program, so the file's is what the whole keyboard gets only if the tile on
the hub's cable was blank; the script says so at the end if the versions
differ, and `tools/update.py` brings them level.

The order in step 3 does not matter, and the script takes the tiles as
the hub's table has them and each tile's ports as W, N, E, S. Every ROM is
spoken to by one caller on one port, and answers on that port alone: the
W and the S port have a UART each, and of the N and the E port the board's
two gates pick the one that was spoken to. A tile that runs says nothing
on a port it was not told to call on. So no byte reaches a ROM but its
caller's, whichever tile the hub's cable is on and whichever way round
each cable is, and one round is all there is unless something fails.

The simulator holds the script to that. Its ROM (`sim/romsim.h`) is the
manual's and no kinder: it answers a wrong first byte, and then refuses
everything it cannot read, at a speed of its own. It counts the bytes that
reach it and are not its caller's, and the tests want that count at nought
in every tile, with the hub's cable in each port around a keyboard in
turn and cables of both kinds among the tiles. Without the two gates,
where the answer left by the N and the E port at once, the same ROM and
the same keyboard came to one tile in five a round as soon as a cable
crossed its wires: a neighbour that overheard answered back, into the
copy that it had overheard.

What the gates do not cure is two callers at once on the N and the E port
of one blank tile: the latch follows whoever spoke last, the answers go
now here and now there, and the copy fails. The script asks one port at a
time. Two `clone` typed on the console can do it; the next power cycle
makes it good.

A round in which a copy failed is followed by another, whose power cycle
makes every ROM a fresh one. The script ends after a round in which
nothing failed, or after a second or later round that programmed nobody;
never after more than 32. Then it prints the hub's `grid`, and for a copy
that failed which port it was behind and what can help: running it again,
another cable to that tile, or the hub's cable on another tile, so that
the keyboard grows from there and reaches the tile from another side.

In the simulator, with the real factory file: one tile takes 21 s, and
every further tile about 7.5 s. Two rows of four take 73 s and three rows
of four 101 s, from whichever port the hub's cable is in.

Stopped half way (Ctrl-C), the script still says `hold off`. A tile that
was being written is blank or as good as blank, and the next run starts it
afresh.

## The chip

What `port/` and the two `main.c` do that the rest relies on. Every line of
it is untested.

- 216 MHz from the 12 MHz crystal; USB's 48 MHz from the same PLL.
- Time is a millisecond count from SysTick, put right from a free-running
  timer after the chip stood still (a flash write).
- UARTs send and receive by DMA: received bytes land in a ring that the main
  loop empties, so nothing is lost while an interrupt or a flash write holds
  the program up. A ring is 16 KB: at 4 Mbaud a cable brings 14 400 bytes
  in the 36 ms of two sector erases. A tile has four rings, 64 KB of its
  102 KB.
- A UART's rate is changed with the UART switched off for the moment, and
  only while its transmitter is idle; the receiving DMA and its place in
  the ring stay as they are. The dividers are whole numbers at both rates:
  108 MHz / 27 and 216 MHz / 54 for 4 Mbaud.
- A program starts at its slot's address, not at the start of the flash:
  the bootloader loads the stack pointer and the start address from the
  slot's first two words, and the program points the vector table register
  at its own table before it enables an interrupt.
- Restarting into the ROM bootloader: the program leaves a mark in RAM that
  no start-up code clears, and resets. The bootloader finds the mark and
  jumps to the boot memory (0x1FFFA400) before anything is switched on; it
  goes there too when neither slot holds a program. This follows Artery's
  note AN0008; the address is from the datasheet and has not been tried.
- The watchdog runs only once the bootloader has started it for a trial:
  the chip's slow oscillator, about 4 s, give or take a third. Nothing but
  a reset stops it, so both main loops reload it every round.
- Program flash is written through two functions that keep to the two
  slots, and the one that erases refuses the slot the program runs from.
- Before the hub restarts it unplugs itself from USB for 50 ms. The eFuses
  go off with the reset (their pull-downs): the tiles lose power too. See
  Firmware update, "The power, and the order of restarts".

## What is left for later

- All of Firmware update on real hardware. The bootloader, the slots,
  `tools/update.py` and `tools/flash_tile.py` have met the simulator only;
  `README.md`, "Flash", says what that leaves open.
- All of "A blank tile's first program" on real hardware. What only a
  board can say: that a blank chip sits still while the capacitor fills;
  that the hub's 300 ms cut restarts every tile and leaves the capacitors
  charged; the ROM on USART1 through the tap's diodes, gates and
  resistors, and that its answer leaves by the port it was asked on and
  by no other, with a cable each way round; the ROM's Go into our
  bootloader, and the watchdog reset from there; the times. What a ROM
  does with a first byte that is not 0x7F is worth a look too, though
  nothing leans on it any more.
- 4 Mbaud on real cables. The data lines have 220 ohm in series at each
  end and nothing else, and the dividers are exact, so on paper it works.
  To look at on the first boards: both data lines on a scope, on a cable
  each way round and on the hub's cable; that the bad-frame counters stay
  at 0 with every key moving and `pos` on; how long a round of the first
  tile's main loop takes with the hub's cable full; that nothing is lost
  while a tile erases flash under that load.
- Going back to 1 Mbaud by agreement when a cable at 4 Mbaud drops frames;
  a console command that caps a keyboard's rate; a word from a node that
  is about to restart, so that its neighbours need not find out.
- More than one hub.
- Tunings whose steps are not equal (a table of cents). The MIDI Tuning
  Standard, for synths that have neither MPE nor tuning files. MPE's upper
  zone. Reading what a synth sends back.
- MPE with a synth. It is written from the specification and tested
  against it; no synth has heard it.
