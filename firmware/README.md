# Firmware

Two programs for the AT32F405RCT7: one for a tile (40 keys, four ports) and
one for the hub (USB MIDI and a serial console, the tiles' power).
`DESIGN.md` says what they do and what they say to each other.

**Little here has run on hardware.** The first hub has been on the bench
since 2026-12-17: it took its first program ("The first program", below)
and answers on its console. Since 2026-12-19 one tile on its cable has
taken its first program through it, and its keys play. `../BRINGUP.md`,
"What the boards have shown", keeps the list of what a board has done.
The portable part (`core/`) is tested on a PC, alone and as whole
simulated keyboards. Of the part that touches the chip (`port/`,
`boot/`, `tile/main.c`, `hub/main.c`, `hub/usb.c`) no more than is on
that list has been seen to work. "What is untested" below lists what
that leaves open.

Every tile and the hub get their new programs through the hub's USB
(`tools/update.py`), and a keyboard of new tiles its first ones
(`tools/flash_tile.py --blank`); "Flash" below.

`pianotool` is the PC's side of all of it as one file that needs nothing
installed: what the scripts in `tools/` do, the hub's first program over
USB, the programs for the chips, which are inside it, and a page in the
browser that shows the keyboard, flashes it and plays it ("One program for
the PC" below).

```
core/    portable C11: frames, links, the tree, keys, notes, power, console,
         firmware update
port/    the chip: clock, time, UARTs, flash, I2C, restarting
boot/    the bootloader: 8 KB at the start of every chip
tile/    the tile's pins, key scan and main loop
hub/     the hub's pins, measuring, USB and main loop
sim/     tiles, a hub, cables and each chip's program flash on a PC
synth/   a synthesiser for a sound module that is still an idea: FM, and
         sines that can be fitted to a tuning. It runs on a PC only and
         is in neither program ("Instrument" below)
tests/   unit tests and scenario tests
tools/   fetch_deps.sh, gen_lut.py, mkimage.py, update.py, flash_tile.py,
         monitor.py, play.py, synth_demo.py, synth_bank.py
pianotool/
         tools/ once more as one program for a Linux PC, in Rust, with
         a page for the browser ("One program for the PC" below)
```

## Test

Needs a C compiler with the address and undefined-behaviour sanitizers (gcc
or clang) and GNU make. Nothing else, no downloads.

```
make test
```

builds `core/`, `sim/` and `synth/` for the PC and runs the eighteen test programs. Each
prints one line; the last line is `all tests passed` or `TESTS FAILED`.

```
make test-tools
```

tests the scripts in `tools/` and needs Python 3.8 as well (about
three minutes). `make` alone does not run this.

- `mkimage.py`: the images it makes are checked by the firmware's own code
  (`tests/fwcheck.c`, which is `core/fw.c` behind a pipe).
- `update.py` runs against `tests/hubsim.c`: the hub's and the tiles' own
  programs behind a pipe, each node with its program flash and the
  bootloader's choice at every start, the tiles' power through the hub or
  not. The tests cut cables and power, make flash fail, stop the script
  half way, and send programs that hang or hear nothing.
- `flash_tile.py`, one tile: its scenarios run twice, against `hubsim` with
  one tile and against an imitation of the hub written in Python, which
  can also stage what the real program never does. The tile's chip, its
  flash, its ROM bootloader and the capacitor on BOOT0, is an imitation
  both times, written from Artery's manuals.
- `flash_tile.py --blank` (`tests/test_first_flash.py`) runs against
  `hubsim` alone: keyboards of blank tiles, up to two rows of four, with
  the simulator's own ROM bootloaders, capacitors and power, and the
  tiles' real code doing the copying. The tests put the hub's cable in
  every port around a keyboard, with cables of both kinds among the
  tiles, and want no ROM to have heard a byte that was not its caller's;
  they mix in tiles that have a program, make copies fail, and stop the
  script half way.
- `monitor.py` runs against `hubsim` too: keys that move, tiles that come,
  start again and go, a hub that goes and comes back. The page's script is
  run by `node` where there is one (`tests/monitor_page.js`), without a
  browser, and for 600 keys in five tunings the note it names is the one
  the hub played. Without `node` those tests are skipped, and the test
  says so.
- `synth_demo.py`, `synth_bank.py` and `tests/synthsim.c`, which plays
  their scores: scores, DX7 voice files and Scala scale files that are
  right and that are wrong, and the WAV files that come out; and
  synthsim playing lines as they come, into a pipe that is read fast,
  slowly or not at all.
- `play.py` runs against `hubsim` and the real synthsim, with small
  programs in place of a sound player: every key of three tiles in six
  tunings against what the hub gave as MIDI, a key played into a WAV file
  and its pitch measured there, a synth or a hub that goes away, and
  every word that can be typed. No sound is made.

`make test-pianotool`, `make test-dfu`, `make test-page` and `make
test-sound` test `pianotool`: "One program for the PC" says what they need
and what they do. `make` alone runs none of them.

## Build

The ARM builds need two outside libraries, which are not kept in this
repository:

```
bash tools/fetch_deps.sh
```

downloads one tarball each of Artery's AT32F402_405 firmware library
(v2.1.5) and TinyUSB (0.21.0) at pinned commits, checks them against the
sha256 sums recorded in the script, and unpacks only the directories the
build reads into `deps/` (git-ignored). Nothing in `deps/` is ever run: our
Makefile compiles their C files by path.

Then, with `arm-none-eabi-gcc` (tried with 14.3) and Python 3.8:

```
make tile CROSS=/path/to/bin/arm-none-eabi-     # build/tile/tile_a.img tile_b.img tile_factory.bin
make hub  CROSS=/path/to/bin/arm-none-eabi-     # build/hub/hub_a.img hub_b.img hub_factory.bin
make boot CROSS=/path/to/bin/arm-none-eabi-     # build/boot/boot.bin; tile and hub build it too
```

`CROSS` can be left out when the tools are on the PATH. `make` alone does
the tests and both builds; `make clean` removes `build/`.

A chip's flash holds the bootloader (0x08000000, 8 KB), two slots for the
program (A at 0x08002000, B at 0x08020800, 122 KB each) and in its last
2 KB (0x0803F800) settings and calibration. A program runs only at the
address it was linked for, so each is linked twice:

- `_a.img` and `_b.img` are the program for slot A and for slot B, each with
  its length and checksum filled in by `tools/mkimage.py`. These are what
  `tools/update.py` sends through the hub.
- `_factory.bin` is a whole chip for its first flashing: the bootloader, the
  program in slot A, slot B empty.
- `_a.elf` and `_b.elf` beside them are for a debugger.

Nothing that flashes a program touches the last 2 KB. A mass erase clears
them.

`tools/gen_lut.py` makes `core/lut_table.c`, the table from sensor reading
to key travel. The file is committed, so the build does not run the script.
Its numbers are guesses until a real switch is measured (the script says
how).

## Flash

None of this has been tried on a chip.

Every chip, a tile's and the hub's, holds the bootloader and two slots for
its program. A chip gets all of that once, as a factory file through its
ROM ("The first program", below). From then on new programs go through the
hub's USB: to every tile, wherever among the tiles it is, and to the hub
itself.

### New programs, through the hub

```
python3 tools/update.py                what `make tile hub` built, to every tile and the hub
python3 tools/update.py --check        only looks: who runs what, who would get what
python3 tools/update.py --only tiles   (or: --only hub)
python3 tools/update.py --help         the other options
```

Plug the hub into the computer, with the tiles on it as they are played. The
script needs what `flash_tile.py` needs (below). What it does:

1. Asks the hub for its tiles, and every tile and the hub what it runs
   (`fw <tile>`, `fw hub` on the console).
2. Sends each node the image for the slot it does not run from, 48 bytes to
   a console line; the hub passes a tile's lines on over the cables. The
   node checks the image's checksum before it takes it for a program. A node
   that runs this build already gets nothing. Up to here nothing has
   changed in what runs.
3. Restarts. If the hub got a program, that is one command, `reboot hub`:
   the tiles have their power through the hub, so every tile restarts with
   it. If only tiles got one, the hub tells each of those tiles to restart
   by ID. Each bootloader starts the new program once, on trial.
4. Asks every node again. If each runs its new program and every tile is
   back, it confirms them, and the new programs stay.

If something is wrong after the restart, nothing is confirmed, and that is
the way back. A program on trial that hears no confirm for a minute
restarts, one that hangs is restarted by its watchdog after about four
seconds, and the bootloader does not start it a second time. A hub that
goes back takes the tiles' power away as it restarts, so every tile on
trial goes back with it. A new program that does not talk on the cable, or
a hub's whose console does not work, is gone a minute later without anybody
doing anything. Unplugging the hub during that minute does the same.

A run that was cut off, wherever, is taken up by the next one: what a node
holds whole is not sent again, and a node that is trying this build is
confirmed.

Things to know:

- A tile's program is 20 KB, about 435 console lines, and eleven sectors to
  erase; while a sector is erased (18 ms) that tile's key scan stops. In the
  simulator, where the computer answers at once, a tile takes about 2 s and
  the hub about 3 s. Nobody has measured the real thing.
- The hub's restart switches the tiles off and on. That is how the boards
  are built (the hub's eFuses are off while its chip starts), and the
  script is built around it. A tile that kept its power after all is told
  to restart.
- A node that was flashed without the bootloader takes nothing this way.
  The script says which nodes those are, updates the others, and ends with
  an error.
- The bootloader itself is not replaced through the hub.

`DESIGN.md`, "Firmware update", has the flash layout, what the bootloader
chooses and why the restarts come in that order.

### The first program

A chip without the bootloader gets a *factory file*: the bootloader, the
program in slot A, and erased flash from there to the settings
(`build/hub/hub_factory.bin`, `build/tile/tile_factory.bin`; 252 KB, most of
it blank). Writing it empties slot B and what both slots remember, so a
program that was there before cannot be started in place of the new one.
The last 2 KB of flash, settings and calibration, are not in it.

**The hub, over USB (DFU).** Hold the BOOT button while plugging the hub's
USB socket into the computer. BOOT0 is then high at reset and the chip
starts its ROM bootloader, which is a USB DFU device on the same socket.
A hub whose BOOT button is not soldered in yet (it is one of the four
parts that go in by hand) takes a wire in its place for that moment: the
four holes of SW1 are two rows 4.5 mm apart, one row 3.3 V and the other
BOOT0, and the wire joins a hole of each.
With the hub's firmware already running, `bootloader hub` on the console
does the same without the button. Then `pianotool` ("One program for the
PC", below; it has the factory file inside it):

```
sudo ./pianotool hub --check    only looks: the file, the ROM, this computer's USB
sudo ./pianotool hub            the hub gets its factory file
sudo ./pianotool hub other.bin
sudo ./pianotool hub --help     the other options
```

It takes for the ROM a USB device of Artery's (vendor 2e3c) whose
interface says that it takes programs, and asks it how its flash is laid
out. A ROM that does not say, or says it in a way the program cannot
read, is left alone: nothing is erased on a guess, and `--check` stops at
the same place. `--assume-layout` is your word that the chip is the hub's
AT32F405RC, 128 sectors of 2048 bytes. A ROM that does say is taken at
its word with or without it, and a file that does not fit what it says is
refused.

It erases the 126 sectors the file covers, writes the file in pieces
as large as the ROM takes, reads all of it back and compares, and has the
ROM start the program. Then it waits for the hub's serial port and says
`the hub runs its program`. If the ROM does not start the program, it
says so: unplug and plug in again without the button. It never touches
the last 2 KB of flash or the chip's protection settings, and it takes no
file that is not a factory file of the hub's.

A run that is cut off between the first erase and the last write leaves
a hub with no whole program, and says so. The ROM is not in the flash:
BOOT and the plug again, and the same command once more.

**It has met the chip's ROM once:** one hub, on 2026-12-17, and all of
the above went as it is written. The ROM is USB device 2e3c:df11 and calls
itself `DFU in FS Mode`. Its flash, in its own words, is `@Internal Flash
/0x08000000/128*002Kg`: the 128 sectors of 2048 bytes that
`--assume-layout` stands for, so that option was not needed. It takes 2048
bytes at a time and lets the flash be read back. Erasing the 126 sectors
took 3.9 s, writing the file 3.8 s and reading it back 0.4 s; then the ROM
started the program, and the hub's serial port was there. One board on
one PC is all that has been seen. The tests run against an imitation
written from the DFU specification and ST's notes on their form of it
(`make test-dfu`); `-v` shows every request and its answer. The other ways
are Artery's ICP/ISP programmer, and dfu-util:

```
dfu-util -a 0 -d 2e3c:df11 -s 0x08000000:leave -D build/hub/hub_factory.bin
```

(Nobody here has tried that line. `dfu-util -l` and `pianotool hub
--check` show what is there.) After dfu-util, unplug and plug in again
without the button.

**Either board, over SWD.** Both have a row of six pads on the back: 3.3 V,
BOOT0, SWCLK, reset, SWDIO, ground. Any probe and program that knows the
AT32F405 will do: Artery's AT-Link with their ICP programmer, or their
OpenOCD fork. Load the factory file at 0x08000000, all of it. The `.elf`
files are for a debugger to read names from: each is the program for one
slot, without the bootloader and without the checksum the bootloader looks
for. On a tile, bridge the BOOT pad to ground meanwhile (pad 2 to pad 6):
under a chip that is blank, halted or held in reset the capacitor on BOOT0
fills, and the reset after the flashing would start the ROM bootloader
instead of the new program (`pcb/README.md`).

**Tiles, through the hub.** A tile has no USB socket. Its ROM bootloader
takes a program over a UART, on any of the tile's four ports, and
`tools/flash_tile.py` gives it one through the hub:

```
python3 tools/flash_tile.py --blank    a keyboard of tiles with no program yet
python3 tools/flash_tile.py            the tile on the hub's cable gets
                                       build/tile/tile_factory.bin
python3 tools/flash_tile.py other.bin  another factory file
python3 tools/flash_tile.py --check    only looks: the hub, the tile, the file
python3 tools/flash_tile.py --rom      for a tile you put into its ROM by hand
python3 tools/flash_tile.py --help     the other options
```

It needs Python 3.8 and nothing else on Linux and macOS; on Windows it
needs pyserial, and that path has never run. On Linux it finds the hub by
its USB ID; elsewhere it does so only with pyserial installed, and
`--port` names the serial port otherwise.

**The script itself has never met a real hub, a real tile or a real
ROM**; see `make test-tools` above for what it has met. Its port to Rust
has: `pianotool flash --blank` gave one real tile its first program on
2026-12-19, in its first round (`../BRINGUP.md`, "What the boards have
shown"). That was one tile, on the hub's cable. A second one, which gets
its program from the first, is still to come.

#### New tiles: `--blank`

Put the keyboard together as it is to be played, every cable in, with a hub
that has its program, and plug the hub into the computer. The tiles need
their power from the hub. Then `python3 tools/flash_tile.py --blank`, once.
What it types on the console, and what that does:

```
hold on                 tiles speak on a port only when told to (`call`), so
                        nobody talks into a ROM bootloader
power cycle             the tiles' power goes off for 300 ms: every tile
                        without a program comes back in its ROM bootloader
bridge 115200 e ...     the tile on the hub's cable gets the factory file,
                        if its ROM answers (as under "One tile" below)
call hub                the hub looks for that tile
clone <tile> <port>     the tile looks for a ROM bootloader behind that port
                        and, if one answers, writes its own program and
                        bootloader into that chip, reads them back and
                        starts them
call <tile> <port>      the tile behind the port joins; its ports are next
hold off
```

So the keyboard grows outwards from the hub's tile, a tile at a time, and
at the end the script prints the hub's `grid` to compare with what is on
the table. What makes a blank tile come back in its ROM is a capacitor on
its BOOT0 pin, which fills on a chip that runs no program of ours and is
kept empty by every program that is (`pcb/README.md`).

Things to know:

- In the simulator, with the real program, the first tile takes about
  21 s and every further one about 7.5 s: eight tiles 73 s. Nobody has
  measured the real thing.
- The hub's cable can be in any port of any tile, and the cables between
  the tiles either way round: one round does it. A chip in its ROM
  answers on the port it was asked on and on no other, which on its N
  and E ports is the work of two gates on the tile (`pcb/README.md`), so
  no blank tile hears a neighbour being programmed.
- Press no key while it runs. A chip in its ROM also listens for a
  program on SPI, I2C and CAN. Its SPI pins are four of the tile's five
  mux outputs, which stand still as long as no key moves; the I2C and
  CAN pins are connected to nothing (`pcb/README.md`, "First flash,
  untested").
- A tile that has a program keeps it, so new tiles can be added to a
  keyboard this way. What a tile gives its neighbour is the program it runs
  itself, not the file: only if the tile on the hub's cable was blank does
  the whole keyboard get the file's. The script says so when the versions
  differ, and `tools/update.py` brings them level.
- When a copy fails, the script goes another round, and ends by saying
  which port the tile is behind that got no program, and what can help.
  A tile that was half written is blank or as good as blank: it comes back
  in its ROM with the next round, or the next run.
- Ctrl-C does no harm. The script still types `hold off`, a tile that is
  copying finishes its copy, and the next run goes on from what is there.
- `--cut-ms` makes the power cut longer or shorter (50 to 5000). Too
  short and a tile does not restart; much over a second and the
  capacitors run empty.
- The hub's program has to know these commands (version 0003 on). An older
  hub gets a new one with `tools/update.py` first.
- `DESIGN.md`, "A blank tile's first program", has the whole of it, the
  order of the ports included.

#### One tile

Without `--blank` the script flashes the tile that the hub's cable is
plugged into, by whichever of the tile's four ports. That tile has to run
our program, which the console can send into the ROM. It is for writing a
whole chip again, the bootloader included, which `update.py` never
touches. On the console it types

```
bootloader <tile> <ms>       the tile restarts into its ROM; every other
                             tile and the hub keep off the cables that long
bridge 115200 e straight     the console becomes a plain UART on the hub's
                             cable (even parity); `swapped` if nothing
                             answers
```

and then speaks the ROM's UART protocol (Artery's PM0005) through the
bridge: it erases the 126 sectors the factory file covers, writes the parts
of it that are not blank, reads those back and compares, looks at both ends
of every blank sector, and has the ROM jump to the start of flash. There
the tile's bootloader empties the capacitor, restarts the chip and starts
the program. The script ends the bridge by letting go of DTR, waits until
the hub hears the tile again, and asks the tile what it runs. For the
factory file the script's own guess is 18 s of flashing at 115200 baud, and
it asks for 27 s of quiet; the tile is back when those are over.

It never erases or writes the last 2 KB of flash (settings and
calibration), never erases the chip as a whole, and leaves the chip's
protection settings alone. It takes a tile's factory file, all 258048
bytes of it, and refuses everything else: the hub's files, an image for
one slot (`tile_a.img`, `tile_b.img`: those are `update.py`'s), and a
factory file whose end is missing. The beginning of a factory file is the
bootloader, a program for the start of flash, so a file that was cut off
on its way to another computer would otherwise pass for a small program
and leave a tile with a bootloader and half of what it starts.

`--raw` says that the file is no factory file but a plain program for
0x08000000, and only with it is such a file taken. A tile with such a
program takes nothing through the hub afterwards, and the script says so.
(Unless such a program holds BOOT0, PF11, low as ours do, the capacitor
fills under it and the tile's next restart ends in the ROM bootloader.)
A file with a slot's program where a factory file has it is refused with
`--raw` too, and `--blank` takes no plain program.

`--rom` is for a tile that neither way reaches: one whose program runs and
does not hear the console. The script makes the cables quiet and then asks
you to restart the tile with its BOOT0 pad bridged to the 3.3 V pad beside
it (the row of six pads on the tile's back). The order matters: the ROM
measures the speed by the first byte it hears.

Things to know:

- **A tile in its ROM bootloader stays there**, through a restart and
  through a short power cut: nothing holds BOOT0 low any more, so the
  capacitor is full. It leaves when it has been flashed and the ROM jumps
  into the new program, or when its power has been off for about fifteen
  seconds: unplug its cable, or `power off` on the console and `power
  auto` fifteen seconds later. That goes for a tile sent there with
  `bootloader <tile>` and then not flashed, too.
- It flashes one tile, the one on the hub's cable. The bridge reaches no
  further. Every later program comes with `update.py`.
- Which of `straight` and `swapped` is right depends on the cable. The
  script tries `straight` first; `--orientation` says which.
- Artery's FAQ0122 says the ROM picks the first of its interfaces that sees
  a signal, and that floating receive pins can make it pick wrongly. The
  tile's board has a pull-up on each of the ROM's three receive lines.
- If the flashing is cut off between erasing and the last write, the tile
  has no complete program and sits in its ROM. The script says so, and what
  to type next: the same again with `--blank`.
- What only hardware can tell: whether the jump into the ROM works; the
  order of the bytes of the chip ID (the script takes either); whether the
  ROM's jump lands in our bootloader as it should; and the times, which
  are generous guesses.

## Console

The hub's serial port (any terminal program; the speed does not matter).
Lines end with CR or LF. Every command answers with lines and then `ok` or
`error: ...`.

```
help                              this list
version                           "piano hub, firmware 0003, protocol 1, id ..."
tiles | grid | info <tile>        what is plugged in, and where
get [name] | set <name> <n>       hub settings: base stepa stepb divisions
                                  period tune channel mpe pitchbend vel1
                                  vel127 bend aftertouch atfrom pd
layout [harmonic|janko|wicki|fifths|custom <a> <b>]
tget <tile|all> <name> | tset <tile|all> <name> <n>
                                  tile parameters: lo hi release retrigger
                                  posmode posinterval rawinterval swing
                                  posstep
cal start|stop|forget [tile|all]  measure how far the keys go down
save [hub|all|<tile>]             keep settings and calibration in flash
ping [tile|all] | stats
events on|off                     print every key event and tile log line
depth on|off                      print how far down the keys are, as it changes
adc <tile> on|off | adc off       print one tile's ADC values
power [auto|off|retry]            show the power state, or change it
power cycle [ms]                  the tiles lose their power for a moment
hold [on|off]                     on: only ports told to `call` look for a
                                  neighbour
call hub | call <tile> <w|n|e|s>
clone <tile> <w|n|e|s>            the tile programs the blank tile on that port
clone <tile>                      how far it has got
panic                             all notes off
quiet <ms>                        the tiles stop sending for a while
reboot hub|all|<tile>
bootloader hub|<tile> [quiet ms]
bridge <baud> [n|e|o] [straight|swapped]
fw <tile|all|hub>                 the program it runs, and what its other slot holds
fw <tile|hub> begin <length> | write <offset> <hex> | commit
fw <tile|all|hub> confirm         a new program, as tools/update.py sends it
```

A tile is its number in `tiles`, its place `u,v`, or its 8-digit hex ID.

A cable runs at 4 Mbaud when both its ends offer that, and at 1 Mbaud until
they have agreed, or if they cannot (`DESIGN.md`, "How fast"). `grid` ends
with a line for every cable that stays slow, and why:

```
slow: tile 0 port W to tile 1 port E, 1 Mbaud: 4 tries at more failed
slow: tile 2 port N to tile 3 port S, 1 Mbaud: a try at more failed, the next is to come
slow: the hub to tile 5 port E, 1 Mbaud: tile 5 offers no more
```

`tiles` marks such a port (`W at 1 Mbaud`), `info <tile>` gives each port's
rate, and `stats` the hub's own cable. A tile whose program is from before
the two rates (`fw 0001` in `tiles`) offers no more than 1 Mbaud, and its
`info` shows no rates.

Settings, with what they are at first:

| | | |
|---|---|---|
| `base` | -500..500 | 48: the MIDI note of the south-west key |
| `stepa`, `stepb` | -1200..1200 | 4, 7: steps of the tuning to the key up-right and to the key straight up; `layout` sets both |
| `divisions`, `period` | 1..1200, 100..4800 | 12, 1200: the tuning is so many equal steps to so many cents |
| `tune` | -100..100 | 0: the whole keyboard so many cents up (MPE only) |
| `channel` | 1..16 | 1: the MIDI channel (not in MPE) |
| `mpe` | 0..15 | 0: one channel. 1 to 15: MPE with so many member channels |
| `pitchbend` | 1..96 | 48: the member channels' pitch bend range in semitones (MPE only) |
| `vel1`, `vel127` | 1..65535 | 100, 12000: the key speeds that give velocity 1 and 127 |
| `bend` | -100..100 | 0: the bend of the velocity curve between them |
| `aftertouch` | 0, 1 | 0: no aftertouch |
| `atfrom` | 0..254 | 0: the depth at which aftertouch begins |
| `pd` | 5, 9, 12, 15 | 15: the voltage asked of the charger. Changing it restarts tiles that are on the charger |
| `plain` | 0..5000 | 0: the mA at 5 V (the same watts at more) the tiles may draw from a supply on PWR that does not say what it has; 0: no such supply is used |

`save hub` keeps them. Tile parameters and their ranges are in
`DESIGN.md`, "Keys".

### Tunings and MPE

A tuning is `divisions` equal steps to `period` cents, and a layout says
how many steps it is to the next key up-right and to the next key straight
up. The layouts with a name follow the tuning:

```
> set divisions 31
harmonic 10 18
ok
> layout wicki
ok
> layout
wicki 18 5
ok
```

`harmonic` is major thirds and fifths, `janko` (or `bosanquet`) semitones
and tones, `wicki` fifths and tones, `fifths` fifths and octaves, each as
near as the tuning has them; `custom <a> <b>` is any two steps.
`DESIGN.md`, "Notes", has the table.

There are two ways to get the pitches to a synth.

- **The synth has the tuning** (`mpe 0`). Every step is the next MIDI note
  number, on one channel: load the same tuning into the synth, as one that
  goes up a step per note. With 31 divisions the 128 notes are four
  octaves, and `base` says where they lie.
- **The hub has the tuning** (`set mpe 15`). Every note goes out as the
  nearest ordinary note with a pitch bend, on a channel of its own:
  MPE's lower zone, master channel 1, member channels 2 to 16. Set the
  synth to MPE, lower zone, pitch bend range 48 semitones; one that
  follows MPE's messages sets itself, when the hub is plugged in, when the
  synth's program opens the port (on Linux), at `set mpe` and at `panic`
  or the USER button. If the notes are out of tune, the synth's bend range
  is not the hub's: set it to 48 there, or `set pitchbend` here to what
  the synth has.

  `mpe` is the number of member channels. A channel has one pitch bend,
  so with 31 divisions it is also how many pitches can sound at once
  (octaves of one pitch count once): one more ends the oldest. Give a
  synth that takes fewer channels a smaller `mpe`. `tune` moves
  everything by cents, to meet another instrument.

Aftertouch (`set aftertouch 1` and `tset all posmode 1`) is polyphonic key
pressure without MPE and channel pressure in MPE.

### The keys themselves, for a program

Two streams of lines give a program on the computer the keys without MIDI
in between. Both are off when the hub starts.

`events on` prints a line when a key goes on or off, with how fast it went
(hundredths of full travel per second), and the note and velocity the hub
made of it (-1 for a key without a note):

```
ev <tile> <key> on <speed> <note> <velocity> at <u>,<v>
ev <tile> <key> on <speed> <note> <velocity> <channel> <pitch bend> at <u>,<v>
ev <tile> <key> off <speed> <note>
```

The second form is a note in MPE: its channel, 2 to 16, and that channel's
pitch bend, 0 to 16383 with 8192 for none. The note's pitch is `<note>`
and `(<pitch bend> - 8192) / 8192 * pitchbend` semitones.

`at <u>,<v>` is where the key's tile is on the grid as the key goes down,
which is what the hub made the note of. A tile that has no place has no
`at` in its lines, and its keys have no note. A program that makes notes of
its own from the keys takes the place from here, and not from `tiles`: the
hub counts places from the lowest there is, so a tile that joins in the
west or the south moves all the others, and what `tiles` said a moment ago
is then the old place.

`depth on` prints how far down the keys are, 0 (up) to 255 (on the floor),
whenever that changes:

```
depth <tile> <key> <depth> [<key> <depth>]...
```

The tiles send depths only when told to: `tset all posmode 2` for the whole
travel of every key, `save all` to keep it that way. (`posmode 1` is the
travel past the `hi` level of keys that are on, which is what aftertouch
uses.) `<tile>` is the tile's number in `tiles`, `<key>` is
`5 * column + row`, column 0 the west one and row 0 the south one; `info
<tile>` says where the tile is on the grid.

How to read it:

- A key that no line has mentioned since `depth on` is at 0: the keys that
  are down at that moment are told right after the `ok`.
- A line holds the keys of one tile that changed since that tile's last
  line, each once, at the depth it has by then. If the program reads slower
  than the keys move it gets fewer lines, not older ones, and none is cut
  short.
- A tile that is unplugged has its keys told at 0, and so has one that
  stops sending depths.
- Lines of other kinds come in between: `ev` and `log` lines, the answers
  to commands. A program can tell them apart by the first word.
- A depth is not a time. The tiles look at the keys 2000 times a second and
  work out a note's speed from that; a depth is told every `posinterval`
  (5 ms) at best, and a little later over many cables.
- A depth is not told for every count either. A tile tells a key's depth
  when its sensor has moved `posstep` ADC counts (6) since the last one it
  told, and when the key reaches 0 or 255. Near rest that is a step of
  about 10 in the depth, half way down about 4, near the floor about 1.
  A key that lies still keeps the depth it was last told at.

`posstep` is there because a sensor's reading is never quite still, and
without it every key that nobody touches would be told over and over. The 6
is a guess until a real board is measured. To set it for your keyboard:
`tset all posmode 2`, `depth on`, hands off, then lower it
(`tset all posstep 4`, `3`, ...) until lines appear by themselves, go two
up from there, and `save all`. `tset all posstep 0` tells every change, for
looking at the noise itself.

Things that are easy to trip over:

- Aftertouch needs both `set aftertouch 1` and `tset all posmode 1`. With
  `posmode 2` the tiles send the whole travel instead, and aftertouch is
  then counted from where the key is up, not from where its note begins,
  unless `atfrom` says where: `set atfrom 153` is the `hi` level as it
  comes.
- In MPE a key can be down and silent: its channel went to a newer note
  with another pitch. Its `ev ... off` line has note -1.
- To calibrate: `cal start`, press every key to the floor, `cal stop`,
  `save all`.
- `save` stops the key scan of a tile for about 18 ms, and if the write
  fails the old record is gone as well.
- `adc <tile> on` fills that tile's way to the hub; it is for looking at
  one tile, not for playing meanwhile.
- A tile forwards a command as soon as it arrives, so `ping` shows `0 ms`
  for tiles a hop or two away.
- The bridge ends when the program on the computer lets go of DTR after at
  least one byte went through. A terminal that toggles DTR in mid-session
  ends it.
- `reboot hub` switches the tiles off and on too, and a tile that holds a
  new program (`staged` in `tiles`) starts it then, on trial. A program on
  trial (`trial` in `tiles`) that nobody confirms within a minute goes
  back to the one before.
- A tile sent into its ROM (`bootloader <tile>`) and not flashed stays
  there through `reboot` and `power cycle`: `power off`, fifteen
  seconds, `power auto` brings it back ("The first program", above).
- `hold on` lasts until `hold off` or the hub's restart. Meanwhile a tile
  that is plugged in is found only when its neighbour is told to `call`
  on that port.

Buttons and lights: USER is "all notes off" (and ends a bridge); BOOT is
for the ROM bootloader, above. POWER is lit while the tiles are fed, blinks
fast while the hub waits to try again after a fault and slowly once it has
given up. STATUS is lit with a tile on the cable, blinks slowly with none,
flickers during a bridge, and is dark until the computer has set USB up.

## Monitor

```
python3 tools/monitor.py
```

and the address it prints, `http://127.0.0.1:8137/`, in a browser. The page
draws every tile where the hub has placed it, with the hub on its port, and
every key as far down as it is; a key whose note sounds has a ring. Next to
the drawing: each cable's rate, the cables that stay slow and why, every
tile's bad frames and full queues as they are counted, the last keys and
notes, the hub's own counters (`stats`) and its power (`power`). A key under
the pointer says its tile, its number, its note and its depth. It is for
the first boards and for looking at a keyboard; MIDI goes its own way
meanwhile, and the page can send the hub nothing.

The program is one more user of the console, and does there what a person
would type:

- every second `tiles`, `grid`, `info <tile>` (eight tiles a second on a
  large keyboard), `tget all posmode` and `stats`, and every five seconds
  `get`, `layout` and `power`: that is how new tiles, new counts and new
  settings reach the page;
- `tset <tile> posmode 2` for every tile that sends less than the whole
  travel of its keys, then `events on` and `depth on`. A tile that is
  plugged in later, or starts again, is asked a second after;
- on Ctrl-C `depth off`, `events off` and every tile's `posmode` as it was.
  It never types `save`, so a tile that loses power has its own `posmode`
  again anyway.

What follows from that:

- With `set aftertouch 1`, aftertouch is counted from where a key is up
  while the monitor runs, as always with `posmode 2`, unless `atfrom` says
  where (`set atfrom 153`, above). `--keep-posmode` leaves `posmode` alone;
  the page then shows what the tiles send by themselves, which is nothing
  with `posmode 0`.
- One user of the console at a time: a terminal on the same port gets in
  its way, and so do `update.py` and `flash_tile.py`. End it first.
- If the hub goes away (unplugged, restarted) it says so, waits, and goes
  on when the hub is back. If it is ended while the hub is away it says
  what it could not put back.
- A second Ctrl-C ends it where it stands, with the streams and `posmode`
  as they are.

`--port` names the hub's serial port, `--http-port` another port for the
page (it is served to this computer only), `-v` shows every console line.
The page is `tools/monitor.html`, one file with nothing fetched from
elsewhere; `http://127.0.0.1:8137/state` is what it shows, as JSON.

## Instrument

`synth/` is a synthesiser for the keyboard: sixteen voices with every
key's own pressure, either of six-operator FM in the DX7's terms or of
sines added up, and it reads the DX7's voice files and Scala's scale
files. A tone of sines can be fitted to the tuning that is played in: its
partials are moved onto pitches of that tuning, so that chords in five or
thirteen steps to the octave grate less (by measurement: the pieces have
been listened to and liked, and nothing was said of which half grates
less). It is for a sound module that does not exist yet, runs on a PC
only, and is in neither the tile's nor the hub's program.

```
make synth-demo
pw-play build/synth/tine.wav         (or aplay, or any player)
```

writes eight pieces as WAV files; three of them are chords and a tune in
5, 7 and 13 equal steps, each as the tone is and then fitted.

```
make synth-tuning TUNING="19 path/to/scale.scl"
```

writes that piece for any tuning: so many equal steps, or a Scala scale
file, of which there are thousands to be had. And

```
make synth-bank BANK=path/to/voices.syx
```

plays every voice of a DX7 voice file into a file of its own. No voice
file and no scale file comes with the repository.

```
make play
make play ARGS="--patch PIPES --equal 13"
python3 tools/play.py --scale path/to/scale.scl --wav take.wav
```

plays the keyboard through it and the computer's sound, as the keys
move, with no sound module: `tools/play.py` reads the hub's console as
the monitor does (and changes on the keyboard what the monitor changes,
above), and tells the instrument which keys go down, how hard, and how
far down they are held. The notes are the hub's, or those of a tuning
chosen there: so many equal steps, or a Scala scale file with steps of
any sizes, which the hub itself cannot do yet. Where a key lies on the
grid is the hub's word with every key that goes down, so the two do not
part when a tile joins and the hub counts the places anew. The layout is
worked out for that tuning and the sound fitted to it, and all of it can
be changed by typing while it plays. `--wav` writes what is played to a
file, and `--page` serves the monitor's page as well. It has met the
simulator only, and its sound is later than a sound module's would be
("What is untested").

`synth/README.md` says what the pieces are, where scale files are to be
had, how the keyboard is played through it, what the instrument does and
leaves out, what in it is unchecked, how much smoother a fitted chord was
measured to be, and what a voice costs a chip (`make synth-bench`, `make
synth-bench-arm`).

## One program for the PC

`pianotool` is `update.py`, `flash_tile.py`, `monitor.py`, `play.py` and a
console once more, and the hub's first program over USB, as one file for
Linux on a 64-bit x86 PC. It is just under 4 MB, links to no library,
and has inside it the programs for the chips, its page, the instrument
and the Scala archive's scales (below). The computer it is copied to
needs a browser and nothing else: no Python, no dfu-util, no sound
player. It is written in Rust (`pianotool/`), with the standard library
only.

```
make pianotool      build/pianotool/x86_64-unknown-linux-musl/release/pianotool
```

needs what `make tile hub` needs, since their output goes into it, and
`cargo` with Rust's library for `x86_64-unknown-linux-musl`, `clang` and
Rust's library for `wasm32-unknown-unknown` (the instrument for the
browser), and a C compiler for the PC. It uses no crates, so nothing more
is downloaded.

The scales that its page shows and plays are in this repository as one
file, `pianotool/scales.pack`: the Scala scale archive's, some 5 400 of
them, under a line that says whose they are. Every pianotool is built
with that file inside, so nothing is fetched for them and the program is
still one file. With `--scales DIR` the page has a directory's scale
files in their place. `make scales` is for when the archive has a newer
version: it fetches the archive, a zip of 2 MB, to `deps/` and makes
`pianotool/scales.pack` of it again, for git to show what changed.
`synth/README.md` and "Licences" below say more about the archive.

```
sudo ./pianotool                the page: http://127.0.0.1:8137/
sudo ./pianotool hub            a new hub's first program, over USB
sudo ./pianotool flash --blank  new tiles' first programs, through the hub
sudo ./pianotool flash          the one tile on the hub's cable
sudo ./pianotool update         new programs for every tile and the hub
sudo ./pianotool console        the hub's console in this terminal
./pianotool COMMAND --help      what each one takes
```

`sudo`, because the hub's serial port is root's or a group's (`dialout`),
and a USB device, which `hub` opens, is root's. `flash` and `update` are
the scripts of those names under "Flash", option for option, and say what
the scripts say; with no file named they send the programs inside. `hub`
is under "The first program".

With no command it serves a page to this computer and no other, and
prints its address. The page has five tabs:

- **Keyboard** is the monitor's page ("Monitor", above), and pianotool is
  on the hub's console as `monitor.py` is. **Show Sound scale degrees**
  labels the keys with the Sound tab's tuning. Degree 0 is highlighted.
  Hover over a key to outline every key that plays that pitch.
- **Sound** plays the keys, as `play.py` does, through the browser: the
  instrument of `synth/` runs in the page, and pianotool tells it which
  keys go down, how hard, and how far down they are held. The browser
  makes no sound before `Turn the sound on` has been clicked. The sound,
  its volume, how far it is fitted to the tuning, the tuning in equal
  steps, the layout and the first key's note are set there, or in
  `play.py`'s words on the line below them. The layout is one of the
  four with a name, or two steps of your own, in the two boxes with an
  arrow: how many steps of the tuning it is to the next key up and to
  the right, and to the one straight up. `Choose a file` takes a
  Scala scale file from this computer: its notes play, the layout is
  worked out for them and the sound is fitted to them, as with `play.py
  --scale`. The file goes to pianotool and no further, and what is no
  scale is refused with the line that is wrong. `--wav` is `play.py`'s
  alone so far.
  The **Practice** panel in Sound has a metronome and one loop slot.
  Set a tempo in quarter-note BPM, a time signature, and a whole number of
  bars, then press **Record loop**. In 7/8 the click counts seven eighth
  notes per bar and accents the first one. Enter `2+2+3` in **Beat groups**
  to add accents on beats 3 and 5. The recording buffer sets the maximum
  number of bars at the chosen settings. After one audible bar of
  count-in, it records the live instrument and starts repeating the take
  when the last bar ends. You can change the live patch or tuning and
  play over the original sound.
  **Overdub** records one pass starting at the next loop boundary.
  **Undo overdub** restores the take before the last pass. **Stop** leaves
  a completed take ready to play again. **Click during loop** controls the
  click while recording or playing. The take stays in this page until it
  is cleared or the page is reloaded.
  The **KICK**, **TOM**, **SNARE** and **HI-HAT** patches are one-shot
  sounds. Their pitched components follow the keyboard's tuning.
- **Scales** has every scale that pianotool has, to look through: the
  ones inside it, or a directory's (`--scales DIR`). Each is drawn as a
  ring: one turn is the scale's period and every note is a spoke, so
  equal steps are a star, and every other scale is lopsided in its own
  way. The bars pick them by how many notes they have, the lists by
  where they are from, how their notes are written and what their period
  is, and the search by a word of the name or of what the file says it
  is. Every bar and every line of a list says how many scales it would
  show. A click shows one large, with its notes in cents. `Hear it`
  plays them one after another with the sound as it is, fitted to that
  scale, and changes nothing of what the keys play. `Use it` makes it
  what the keys play, as a file that is chosen in the Sound tab is.
  `Surprise me` shows one of those that are found, whichever. This is
  the tuning explorer of the synth in `self-hosted-creature-collect`,
  brought over.
- **Programs** has a button for each of `update --check`, `update`, `hub`,
  `flash --blank` and `flash`, and a line for any other of their command
  lines. What the job says is shown as it comes, its questions are
  answered there, and `Stop` is its Ctrl-C. While a job runs it has the
  hub, and the other tabs wait.
- **Console** sends the hub a line and shows the answer, between two of
  the monitor's own questions. The tiles have `posmode 2` from the
  monitor all the while, and a line about their `posmode` means their
  own: for a `tget` or a `tset` of `posmode`, and for a `save` of tiles
  (`save all`, `save <tile>`), every tile gets its own `posmode` back,
  the line is sent, and the monitor asks for the whole travel again. So
  `save all` after a calibration keeps the `posmode` the tiles had and
  not the monitor's 2, `tget` shows it, and what `tset` sets is what they
  have when pianotool ends. If a tile does not take its own back, the
  line is not sent and the page says so: type it again. On shutdown, if
  the hub is reachable and a tile's `posmode` could not be restored,
  pianotool reports the tile ID and its original value and exits with an
  error. With `--keep-posmode` the monitor has changed nothing, and every line goes
  as it is.

Ctrl-C ends it as it ends `monitor.py`; during a job the first one lets
the job finish.

Its tests:

```
make test-pianotool    about five minutes
make test-dfu
make test-page         needs Firefox; no window opens
make test-sound        needs clang, Rust's wasm32 library and node
```

- `test-pianotool` runs the scripts' own scenarios (`make test-tools`)
  with the program in the scripts' place, against the same `hubsim` and
  the same imitations. Where a part has no scenario of the scripts', the
  script and the program get the same calls, one after the other, and
  have to answer the same: the monitor's model, and what each key plays.
  Scale files, some thousands of them made up, are read by the program
  and by `synthsim`, which have to take the same ones and find the same
  notes in them. The page's jobs, its console, its sound and its scale
  files are asked for as a browser asks, and the program is also started
  as a person starts it, on a serial port that is a pipe to `hubsim`.
- `test-dfu` is `pianotool hub` against an imitation of the ROM's DFU:
  ROMs that describe their flash in other ways, that refuse, answer
  wrongly or are pulled out half way, other devices beside them. One test
  holds the numbers of Linux's USB calls against the system's own header.
- `test-page` clicks through the page in Firefox: the tabs, a job and its
  question, the console, a scale file that is chosen, the scales to look
  through, with one of them heard and used, and the sound, where a
  harder press has to come out louder.
- `test-sound` plays scores through the browser's build of the instrument
  (in `node`) and through `synthsim`; the samples have to be the same. It
  also runs the end of `sound.js` that hands pianotool's lines on to the
  instrument, with a scale that the page tries among them.

What none of that shows is under "What is untested".

## USB ID

The hub reports 0x1209:0x0001. That is pid.codes' test ID, meant for the
bench only and shared with everybody else's unfinished devices. Before a
hub leaves the bench, a real product ID has to be requested (pid.codes
gives them to open hardware) and put into `hub/usb.c`.

## What is untested

On hardware: everything. In particular these were taken from Artery's
headers, the reference manual, the datasheet or TinyUSB's board files and
never seen working:

- the clock setup (216 MHz from 12 MHz, USB's 48 MHz from the same PLL);
- USB on PA11/PA12 with no pin setup and with the VBUS pin ignored, and
  whether that setting survives TinyUSB's reset of the controller;
- the UARTs: DMA request routing, receiving into a ring while flash is
  erased, swapping TX and RX (`TRPSWAP`) between frames, changing the speed
  between frames;
- 4 Mbaud on a real cable: the edges behind 220 ohm at each end, and whether
  the main loops keep up with four ports full (`DESIGN.md`, "What is left
  for later", says what to look at);
- the key scan: mux settling time, ADC sample times, the timer trigger,
  and the ADC's clock: 27 MHz if it is divided from the system clock, as
  Artery's header and the manual's clock tree say (one sentence of the
  manual says the internal oscillator: measure the scan rate);
- the hub's ADC through 10 k series resistors, PC13 as an input;
- I2C to the CH224A at about 10 kHz with only that chip's pull-ups: it
  answers on the one hub that has had a supply in PWR, with no errors
  (`../BRINGUP.md`, "What the boards have shown"). The CH224A's registers
  (from its datasheet) have only been read with a supply that speaks no
  PD, where they say nothing;
- flash: sector size, write and erase, what USB and the cables do during
  the 18 ms the chip stands still;
- the bootloader: starting a program that is not at the start of flash,
  writing a word of flash on the 8 MHz the chip starts with, the watchdog
  (4 s by the datasheet's 40 kHz, which may be off by a third), the marks
  of the last reset (how it tells the watchdog's reset and a power-on
  apart), on the hub its one more reset after every power-on (erratum
  ES0011 1.5.1, for PC13), and that the ROM's interrupts are off for good
  after its jump here;
- BOOT0 as a pin (PF11): the datasheet allows it as a push-pull output
  with a pull-down of 3.3 k or less. A tile has a capacitor behind 330 ohm
  there instead, which every program keeps empty, and the bootloader reads
  the pin once as an input;
- the jump into the ROM bootloader (address 0x1FFFA400 from the datasheet,
  method from Artery's AN0008, written for another chip of the family);
- the ROM's DFU on the hub's USB socket, on any hub but the one it has
  been seen on ("The first program" has what that one said: its USB ID,
  how it describes its flash, how large a piece it takes, its times, and
  that it lets flash be read back; `pianotool hub` takes each of these
  from the ROM where the ROM says it);
- a blank tile's first program, beyond the one tile that has taken it
  (2026-12-19, alone on the hub's cable, in the first round:
  `../BRINGUP.md`, "What the boards have shown"). That tile showed a
  blank chip in its ROM after the hub's 300 ms cut, the ROM on USART1
  behind the tap's diodes, gates and resistors, and the way from the ROM
  into our program. Not shown: the cut with more tiles on the cable, that
  the ROM's answer leaves by the port it was asked on alone, a tile that
  gives its program to a blank neighbour, and how much room every time in
  it has;
- an update through the hub from its first console line to its last: how
  long it takes, what the erases do meanwhile to the tiles behind the one
  that erases and to the hub's USB, and whether the tiles really lose
  power at every restart of the hub (the simulator plays it both ways);
- the travel table: its magnet model is a guess.

Known weak spots, by design or by omission:

- The hub holds the tiles to what each source says it has (`DESIGN.md`,
  "Power"), by the eFuses' own report of the current, which is specified
  from 0.5 A up and has not been compared with a meter below that. A
  supply that says nothing true is found out only when it gives way
  three times; one that sags without giving way is not found out at all.
- When the hub restarts (`reboot hub`, `bootloader hub`, a reset) its
  eFuses switch off and the tiles lose power. An update counts on that
  (`DESIGN.md`, "The power, and the order of restarts").
- The hub does not go to a low-power mode when USB is suspended; it only
  switches the tiles off.
- If no program reads the MIDI port, messages are dropped after a quarter
  of a second; how the computer's own driver buffers them differs between
  systems and has not been looked at.
- MPE is written from the specification and tested against what it says;
  no synth has heard it. What a synth will show: whether it follows the
  zone and pitch bend range it is sent, and whether it gets them at all
  when it is started after the hub (on a system whose driver takes MIDI
  all the time it does not: `panic` sends them again).
- `tools/monitor.py` has met the simulator only, and its page one
  browser (Firefox). It asks the console a handful of questions a second;
  what that does to a real hub with many tiles and many keys moving has
  not been seen. If notes come late while it runs, that is the first
  thing to end.
- `tools/play.py` has met the simulator only, and nobody has heard a key
  through it. It asks the console what the monitor asks, so the same
  goes for it; and how late its sound is has not been measured. At most
  21 ms of sound wait between the synth and the program that plays it;
  what that program and the computer's sound server hold comes on top,
  and is not known. `pw-cat` and `aplay` took its command lines once, by
  hand; the tests run neither.
- `pianotool` has met what the scripts have met and no more: the
  simulator, imitations, and one browser (Firefox, with no window). What
  is said of `monitor.py` and `play.py` here goes for its page too. On
  top of that: nobody has heard its sound, and how late a browser makes
  it has not been measured. `pianotool hub` has met the chip's ROM
  once, on one hub and one PC (2026-12-17, "The first program"), and
  the tests cannot open a USB device: what its USB calls do on another
  system, or with a ROM that answers in another way, has not been
  seen. And the serial port of the tests has no DTR line, so the
  call that lets go of DTR at the end of a bridge has never been made
  on a port that has one.
- A tile's first program comes through the hub and the other tiles
  (`tools/flash_tile.py --blank`) in the simulator only, and leans on
  parts no board has shown working: the capacitor on BOOT0, the hub's
  short power cut, the ROM on all four ports, and the two gates that
  send its answer back by the port it was asked on ("The first program").
- A tile in its ROM bootloader stays there until it is flashed or has been
  without power for about fifteen seconds. That is the price of the
  capacitor.
- The bootloader cannot be replaced through the hub, and a mistake in it
  needs the ROM or SWD on every chip.
- An old and a new program have to understand each other for as long as an
  update takes: the old hub sends the tiles their new program, and the new
  hub confirms them. A change to the protocol that breaks this needs more
  than `update.py`. (Versions 0001 and 0002 do: between them a cable stays
  at 1 Mbaud. Version 0003 was not made to: its tiles do not take the
  shorter beacon of a hub at 0002. No board has run any of the three.)
- A cable that carries 4 Mbaud badly is not sent back to 1 Mbaud while its
  link stays up. It shows as bad frames in `stats` and `info <tile>`; the
  way out is a build with `RATE_MAX` set to `RATE_1M` in `core/proto.h`.

## Licences

The project's own code is MIT (the repository's licence). The two
downloaded libraries keep their own: Artery's AT32F402_405 firmware library
is BSD-3-Clause, TinyUSB is MIT; `tools/fetch_deps.sh` unpacks each
`LICENSE` beside the code. A binary built from this tree contains both.

`synth/fm.c` has five small tables of numbers from Google's
music-synthesizer-for-android (Copyright 2012 Google Inc., Apache License
2.0) and follows its arithmetic for the envelope, and `synth/syx.c` reads
a voice file the way it does; the licence is
`synth/LICENSE-Apache-2.0.txt`, and `synth/README.md` says more. No program
for the chips has any of it.

`pianotool` is the project's own code. The file that is built holds the
programs for the chips, and with them both libraries, and the instrument,
and with it what is Google's. `pianotool/src/dfu.rs` was written from the
USB DFU specification and ST's application note on their form of it
(AN3156), and has nothing of dfu-util's.

`pianotool/scales.pack` is not the project's own, and the repository's
licence is not for it. It is the scale files of the
[Scala scale archive](https://www.huygens-fokker.org/scala/), one after
another and unchanged, and its second line says whose they are: "Scala
scale archive © Manuel Op de Coul, huygens-fokker.org/scala". The
archive's pages give it freely to download and to use for analysis and
for making music; they do not say on what terms it may be passed on.
`pianotool` holds that file too, and its page says the same line wherever
it shows the scales.
