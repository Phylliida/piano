# Firmware status

Work in progress. Little here has run on hardware: one hub has taken its
first program over USB and answers on its console (from 2026-12-17;
`../BRINGUP.md`, "What the boards have shown", keeps the list). Delete
this file once the "Missing" list is empty.

## Done and tested on a PC (`make test`, address + undefined sanitizers)

`make test` prints 18 programs, 329 tests, 9 083 757 checks, 0 failed.

| file | what | test |
|---|---|---|
| `core/proto.h` | frame types, sizes, times | |
| `core/util`, `core/frame` | byte order, ID hash, CRCs, COBS, frames, receiver | `tests/test_frame.c` |
| `core/link` | one port: silent until it is called or hears a frame, HELLO, swap search, up/down, neighbour, the cable's rate (1 or 4 Mbaud) | `tests/test_link.c` |
| `core/node` | beacon tree, who calls (and HOLD), forwarding, queues and their drop order, quiet, pause | `tests/test_node.c` |
| `core/keys`, `core/lut` | ADC values to notes, calibration, parameters, depth | `tests/test_keys.c` |
| `core/store`, `core/tile` | flash records; the tile program (NOTE, STATE, INFO, POS, RAW, commands) | `tests/test_tile.c` |
| `core/clone` | a tile gives the blank chip behind a port its own program and bootloader, through that chip's ROM bootloader | `tests/test_clone.c`, against `sim/romsim` |
| `core/notes` | lattice, tunings and their layouts, a pitch as note and pitch bend, velocity curve, pressure | `tests/test_notes.c` |
| `core/power`, `core/ch224` | the hub's power policy, and with it what the tiles may draw from each source; the PD chip's registers | `tests/test_power.c` |
| `core/hub`, `core/grid`, `core/console` | the tile table, the layout, MIDI on one channel or as MPE, command jobs, the console and its streams, the bridge | `tests/test_hub.c` |
| `core/fw` | firmware update: the two slots and their states, what the bootloader chooses, receiving an image, confirming it | `tests/test_fw.c` |
| `sim/` | whole keyboards on a PC: real tile and hub programs, simulated cables, keys, flash, time; each chip's program flash (`sim/flashsim`), the bootloader's choice at every start, the watchdog, the tiles' power through the hub and the hub's power policy; each chip's ROM bootloader (`sim/romsim`), which answers a wrong first byte as its manual says and counts every byte that is not its caller's, the tile's two gates that send its answer back by the port it was asked on, and the capacitor on its BOOT0; time in steps of 0.1 ms, cables at either rate, programs from before the two rates | `tests/test_sim.c` (42 scenarios) |
| `synth/` | not the keyboard's firmware: a synthesiser for a sound module that is still an idea. Sixteen voices with pressure for each key, of six-operator FM (every number of a DX7 voice) or of up to sixteen sines; readers for DX7 voice files (`synth/syx.c`) and Scala scale files (`synth/tuning.c`); and a tone of sines fitted to the tuning that is played in, its partials moved onto the tuning's pitches. Runs on a PC only. Four of its eight demo pieces have been listened to: liked, and no click heard. The fitted pieces were listened to as well (2026-12-01): liked, each tuning with a flavour of its own, the tone a little nasal. That a fitted chord is smoother is still a measurement only (`tests/test_fit.c`), and PLUCK, HOLLOW and BELL have been heard by nobody. Not compared with a DX7 or an emulation of one (`synth/README.md`) | `tests/test_synth.c` (42), `tests/test_syx.c` (10), `tests/test_tuning.c` (10), `tests/test_add.c` (19), `tests/test_synth_add.c` (13), `tests/test_fm_tuning.c` (7), `tests/test_fit.c` (7); deliberate mistakes put into the code one at a time, 761 in all: fifteen changed nothing that can be seen, the rest make a test fail |
| `tools/gen_lut.py`, `tools/fetch_deps.sh` | the table; the two libraries | ran |

`make test-tools` (Python 3.8) prints 38, 111, 30, 78, 48, 63, 77 and 32 tests, OK:

| file | what | test |
|---|---|---|
| `tools/mkimage.py` | fills in an image's length and checksum; puts the factory file together; shows what a file is | `tests/test_mkimage.py` (38), with `tests/fwcheck.c`: `core/fw.c` reads what the script wrote |
| `tools/update.py` | new programs to every tile and the hub, through the hub's console | `tests/test_update.py` (78) |
| `tools/flash_tile.py` | the tile on the hub's cable: `bootloader`, `bridge`, then the ROM bootloader's UART protocol (Artery's PM0005) | `tests/test_flash_tile.py` (111) |
| `tools/flash_tile.py --blank` | a keyboard of blank tiles: `hold`, `power cycle`, the file into the hub's tile, then `clone` and `call` from tile to tile | `tests/test_first_flash.py` (30) |
| `tools/monitor.py`, `tools/monitor.html` | the keyboard on a page in the browser: every key's depth, the notes, the cables' rates and counters, read from the hub's console | `tests/test_monitor.py` (48), the page's script by `tests/monitor_page.js` in `node` (10 of the 48; skipped without it) |
| `tests/synthsim.c`, `tools/synth_demo.py`, `tools/synth_bank.py` | `synth/` on a PC: a score (text) played into a WAV file, with our patches or a DX7 voice file's, in equal steps or a Scala scale file's tuning; eight scores to listen to, and one for any tuning that is asked for; every voice of a voice file played into a file of its own; and `synthsim -p`, which plays lines as they come into a pipe | `tests/test_synthsim.py` (63); 139, 88 and 37 deliberate mistakes in the three, one of which changed nothing that can be seen |
| `tools/play.py` (`make play`) | the keyboard played through `synth/` and the PC's sound as the keys move: the hub's console read as `monitor.py` reads it, the notes the hub's or those of equal steps or a Scala scale file chosen there, each key's place on the grid taken from the hub's line of it, the layout worked out for the tuning and the sound fitted to it, every key's depth as pressure, and all of it changed by typing while it plays | `tests/test_play.py` (77), against `hubsim` and the real synthsim; 369 deliberate mistakes, four of which changed nothing that can be seen. No sound player is run |
| `tests/hubsim.c` | the hub's program and its tiles in the simulator, behind a pipe, for those tests; the test says which tiles are blank, which cables cross, and when cables, power and flash fail | |

`pianotool` (`make pianotool`; `README.md`, "One program for the PC") is
those scripts once more as one program for a Linux PC, in Rust, with the
programs for the chips inside it and the hub's first program over USB.
Its tests print 462, 154, 17 and 30 tests, OK:

| file | what | test |
|---|---|---|
| `pianotool/src/flash.rs`, `update.rs`, `hub.rs`, `image.rs` | `flash_tile.py` and `update.py` | `make test-pianotool` (462 with the two rows below): the scripts' own scenarios, with the program in the scripts' place |
| `pianotool/src/model.rs`, `monitor.rs`, `http.rs`, `desk.rs`, `page.html` | `monitor.py`, and a page that also runs the jobs, has the hub's console, takes a Scala scale file for the sound, and shows all the scales the program has (the row below) to look through, hear and use | `monitor.py`'s scenarios; the script's model and the program's given the same calls and compared after each; the page's requests as a browser makes them; `make test-page` (17): the page in Firefox, with no window; 119 deliberate mistakes in the page's part for the scales, three of which change nothing that Firefox shows in a window of a usual size |
| `pianotool/src/voice.rs`, `scale.rs`, `library.rs`, `tools/scales_pack.py`, `pianotool/sound/`, `pianotool/sound.js` | what each key plays, as `play.py` works it out, in the hub's notes, equal steps or a Scala scale file's (`scale.rs` reads those as `synth/tuning.c` does); the scale files to choose from, which are the Scala archive's (one file in this repository, `pianotool/scales.pack`, with a line that says whose they are; every build has it inside, and `make scales` makes it again of the archive as it is then) or a directory's; and `synth/` as WebAssembly in the browser's audio thread | the script's voice and the program's given the same calls and compared; scale files, 6000 of them made up, read by `scale.rs` and by `synthsim -t`, which have to agree, and 400 of those played by both voices; packs that are made up, whole, cut short and spoilt, and the one in this repository, which has to be what the script writes of its own files (`tests/test_scales_pack.py`, 32); `make test-sound` (30): the browser's build of the instrument in `node` beside `synthsim`, sample for sample, and the script's other end, the page's worker, between a page and a pianotool that are made up; 26 deliberate mistakes in that end |
| `pianotool/src/dfu.rs`, `posix.rs` | the hub's first program through the ROM's USB DFU, by Linux's usbfs | `make test-dfu` (154): an imitation of the ROM, written from the DFU specification and ST's AN3156; the numbers of the system's calls against its header |

`update.py`'s tests run the script against the tiles' and the hub's own
programs, with images that `mkimage.py` made. They were checked once by
breaking the script in 87 places, one at a time: the tests noticed 82. The
five they did not notice were looked at and left: a second way out of a
loop that has another, a comparison that cannot differ where it stands, a
refusal the console never gives, the length of a wait, and a clock that
starts a moment earlier.

The images that `make tile hub` builds went through the simulator once as
well: `update.py` sent them to one tile and the hub, and to four tiles and
the hub, and every node ran the new program afterwards. That is not part of
`make test-tools`, which needs no ARM compiler.

`monitor.py`'s tests are of four kinds: what it makes of the console's
lines, written out by hand; its server (the page, `/state`, `/events`, and
nothing for a page from elsewhere); the page's script in `node` against a
document that keeps what is put into it and draws nothing; and the program
against `hubsim` with three tiles, where keys move, tiles come, start again
and go, and the hub goes and comes back. In the last kind the page is asked
for the note of every key in five tunings, and the answers are compared
with what the hub gave the computer as MIDI. What a browser makes of the
page is not in any test: Firefox drew it once, from the program's own
server with the simulator behind it, and it was looked at.

`flash_tile.py`'s one-tile scenarios run against the hub's own program
(`hubsim`) and against an imitation of the hub; the tile's ROM bootloader
and flash are an imitation both times, written from the manual. Running it
against the real hub program found four faults in the script, which are
mended: it gave up on a hub that had only just got its power; it took a
hub that was still inside an earlier `quiet` for a hub without a tile; it
did not wait for the 20 ms the hub goes on speaking after `quiet`; and it
took what the hub remembered of the tile from before the flashing for the
tile having come back.
`--blank`'s scenarios (`tests/test_first_flash.py`) run against `hubsim`
alone, with nothing imitated in Python: the simulator's own ROM bootloaders
(`sim/romsim`), BOOT0 capacitors and power, and the tiles' real
`core/clone` doing the copying. They take keyboards of up to two rows of
four, the hub's cable in every port around a keyboard, cables of both
kinds among the tiles, tiles that already hold a program, copies that
fail, a cut that does not reach a tile, and Ctrl-C. Where nothing is made
to fail, one round does it and no ROM has heard a byte that was not its
caller's. With the file that `make tile` builds, eight blank tiles took
73 s in the simulator, wherever the hub's cable was.
The bytes of each ROM command the script sends (sync, Get Version, Get
Device ID, Read Memory, Write Memory, Erase, Jump, Reset Device) were
compared once more with PM0005 V2.0.4 on 2026-11-13 and agree with it. That
is the script against the manual, not against a chip.
`hubsim.c` holds copies of two loops of `hub/main.c` (`console_in`,
`bridge_run`); when those change, the copies must follow by hand.

The cables' two rates (`DESIGN.md`, "How fast") were tried in the simulator
with: nine tiles and a hub starting together (thirteen cables at 4 Mbaud
after 0.4 s, no bad frame); a cable that carries 1 Mbaud and nothing faster
(four tries, then 1 Mbaud for good, no note lost); a tile with the program
from before the two rates between new ones; an asking and a GO that are
lost; an asked tile that stands still for 40 ms; `bootloader <tile>` and
`bridge` in between; a keyboard of old programs that takes the new ones
through `update.py` and old ones again (`tests/test_sim.c`,
`tests/test_update.py`). The unit tests of `core/link` run two ends
against each other and lose each `HELLO` of the exchange in turn.

`DESIGN.md` describes this code as it is. `README.md` says how to build,
test and flash, and lists what is untested.

## Written, compiles and links, never run

`make boot CROSS=<prefix>` builds `build/boot/boot.{elf,bin,map}`:
text 2576, data 0, bss 4096 bytes, of the 8 KB it may take.

`make tile CROSS=<prefix>` builds `build/tile/tile_a` and `tile_b`
(`.elf`, `.bin`, `.map`, `.img`) and `tile_factory.bin`:
text 21088, data 4, bss 80004 bytes; an image is 21 096 bytes. Of the
bss, 64 KB are the four ports' receive rings; about 24 KB of the 102 KB of
RAM are left for the stack.

`make hub CROSS=<prefix>` builds the same for the hub:
text 47724, data 40, bss 40568 bytes; an image is 47 768 bytes.

A slot takes an image of up to 122 880 bytes (120 KB; the slot's last
sector is kept for what the bootloader remembers of it). A factory file is
258 048 bytes.

(arm-none-eabi-gcc 14.3, Artery library v2.1.5, TinyUSB 0.21.0.)

| file | what |
|---|---|
| `port/at32f405/port` | clock (216 MHz from 12 MHz), ms time, pins, chip ID, reboot, the watchdog, the word that asks the bootloader for the ROM |
| `port/at32f405/uart` | a UART with DMA both ways, the pin swap and the change of speed |
| `port/at32f405/flash` | the record in the last 2 KB sector; erasing and writing the slot that is not running |
| `port/at32f405/i2c` | I2C1 at 10 kHz for the CH224A (`i2c1_start`, `i2c1_xfer`) |
| `port/at32f405/sections.ld`, `slot_a.ld`, `slot_b.ld`, `boot.ld` | where things are linked: one program for each slot, and the bootloader |
| `boot/main.c` | the bootloader: on a chip with a tile's program, empties the capacitor on BOOT0 and restarts if the ROM started it; chooses a slot with `core/fw.c`, starts the watchdog for a program on trial, jumps to the program or to the ROM |
| `tile/board.h`, `tile/main.c` | the tile's pins (copy of `tile_circuit.py`), BOOT0 held low and the ROM's TX pin high, scan, four ports and the plain UART a port becomes while the tile copies its program, main loop |
| `hub/board.h` | the hub's pins and constants (copy of `hub_circuit.py`) |
| `hub/tusb_config.h`, `hub/usb.c` | TinyUSB as one serial port and one MIDI port, 0x1209:0x0001 |
| `hub/main.c` | measuring, the power pins, the cable, console, MIDI, bridge, LEDs, button |
| `Makefile` | `make test`, `make test-tools`, `make boot`, `make tile`, `make hub`, `make clean` |

What exactly is unproven in these is listed in `README.md`, "What is
untested".

## Missing

- **Nearly everything on hardware.** The first hub runs its program and
  no tile has had power yet (`../BRINGUP.md`, "What the boards have
  shown"); the boards will show which of the register-level guesses were
  wrong.
- **4 Mbaud on a cable.** The agreement is tested on a PC; the UART at
  4 Mbaud, the change of its speed between two frames and the cable itself
  are not. `DESIGN.md`, "What is left for later", lists what to look at on
  the first boards. If 4 Mbaud turns out badly, `RATE_MAX` in
  `core/proto.h` set to `RATE_1M` gives programs that stay at 1 Mbaud, and
  they go in through the hub.
- **An update through the hub, on hardware.** `tools/update.py`, the
  bootloader and `core/fw.c` are tested as far as a PC goes. Not known
  until a hub and some tiles exist: whether a tile's bootloader starts a
  program at all (one hub's has, once, after its first program went in
  over USB); whether the watchdog's four seconds are four; how long an update
  takes and what the erases do to the cables and to USB meanwhile; whether
  every restart of the hub takes the tiles' power away (the script handles
  both, the simulator has both). The script's Windows path (pyserial) has
  never run at all, and the hub's USB and UART code is not part of the
  test.
- **A tile's first program through the hub, on hardware.**
  `tools/flash_tile.py`, with `--blank` and without, has never met a real
  hub, a real tile or a real ROM bootloader, and the parts on the tile
  that `--blank` leans on (the capacitor on BOOT0, the tap that brings the
  ROM's USART1 to the N and E ports, the two gates that send its answer
  back by the one it was asked on) have never been built. Not known
  until they have: whether a blank chip sits still while the capacitor
  fills, and comes
  back in its ROM after the hub's 300 ms cut; whether that cut restarts
  every tile; whether the ROM answers through the tap, by the port it
  was asked on and by no other; whether the ROM's jump lands in our
  bootloader and the short watchdog restarts the chip from there; whether
  the jump from a running program into the ROM works; the order of the
  chip ID's bytes in Get Device ID (the script takes either); whether the
  ROM, once it has heard one port, ignores its others as PM0007 says; and
  every time, which are guesses. Until it has worked once, count on
  giving tiles their first program over SWD.
- **What each source has for the tiles** (`DESIGN.md`, "Power"). The
  policy is tested on a PC with currents that the test makes up. Not known
  until a hub exists: how true the eFuses' report of the current is below
  0.5 A, where one or two tiles are; what the CH224A says in its register
  0x50 for a charger, and for a supply that speaks no PD (one that gives
  no number needs `set plain`, at any voltage); what the register and the
  chip's PG pin do while the charger changes its voltage, which the
  policy reads carefully: a number is taken back when the voltage moves,
  PG goes or the register says nothing, and a chip that does such things
  in passing would have the tiles restart, and lock off at the third
  time (`power` counts the numbers taken back, with the last reason);
  whether the hub ever fails to read the register (a number that cannot
  be read again stands for half a second: `power` shows why a charger is
  not used, and counts the transfers that failed); whether the tiles'
  start is short enough for a count that runs from the moment they are
  switched on; how a real
  supply behaves that is asked for too much (it may sag instead of going
  away, and that the hub does not see); whether a tile plugged into a
  live cable reads as more than the source has for 40 ms; what too many
  tiles look like at an eFuse's limit (its flag, a low output, or current
  over the budget on and off: each ends with the tiles off, by another
  road); and what the CC pins read while a computer sends PD messages on
  them, which the policy sits out for 12 ms. `hub/main.c`, which runs the
  policy's look from the loop that also waits for I2C and holds flash
  erases back while a count runs, has been compiled and never run.
- **A new bootloader through the hub.** There is no way. It is 2.5 KB of
  code and is meant to stay as it is.
- **The hub's first program over USB** has gone in once: `pianotool
  hub`, one hub, one PC, 2026-12-17. The README, "The first program", has
  what the ROM said of itself and how long it took. The program was
  written against an imitation of the ROM's DFU and has met no second
  board, no other system and no ROM that answers differently. The
  `dfu-util` line in the README has not been tried.
- **A real USB product ID** (0x1209:0x0001 is pid.codes' test ID).
- **The travel table** (`tools/gen_lut.py`): its numbers are guesses until
  a switch is measured.
- **MPE with a synth.** Tunings and MPE (`DESIGN.md`, "Notes") are tested
  against the specification's text, on a PC. No synth has heard them.
- **The keyboard played through the PC** (`make play`): `tools/play.py`
  has met the simulator only. Nobody has heard a key through it, and how
  late its sound is cannot be measured before there is a key to strike.
  The same goes for `pianotool`'s page, whose sound comes out of a
  browser and has been made in Firefox with no window only.
- From `DESIGN.md`, "What is left for later": more than one hub on one
  keyboard, tunings with unequal steps.

## For whoever continues

- The hub's pin map and constants live in `hub_circuit.py`.
  `firmware/hub/board.h` must be a copy of them (checked line by line on
  2026-11-13).
- `refs/libhmk` is GPL-3.0: do not copy from it. The two libraries in
  `deps/` are untrusted downloads: compile their C by path, run nothing.
- The flash layout is in `core/fw.h` and again in `boot.ld`, `slot_a.ld`,
  `slot_b.ld` and `tools/mkimage.py`. `tests/test_mkimage.py` compares all
  of them with `fw.h`.
- An update is the old hub sending and the new hub confirming. A change to
  the frames or to the `fw` console lines has to keep that working across
  one version, or say in its notes how to get across. Version 0002 (the
  two rates) kept it: `HELLO` and `INFO` grew at their ends, and 0001 reads
  what it knows of them. Version 0003 (ports wait to be called) did not
  try to, as no board had run anything yet: the beacon grew by its flags,
  and a tile at 0003 does not take the shorter one. From the first board
  on, the rule holds again.
- The ROM bootloader's protocol is written twice: in `tools/flash_tile.py`
  for the tile on the hub's cable, and in `core/clone.c` for a tile's
  neighbour. `sim/romsim.c` is the ROM that the second and `--blank` are
  tested against; all three are from the manual and none has met a chip.
- `tests/test_update.py` makes its builds at versions 0102 and 0103, away
  from `FW_VERSION`, so the next change of that number does not meet them.
