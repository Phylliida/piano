# Bring-up: the first boards

Little in this repository has run on hardware yet. "What the boards have
shown", at the end of this page, keeps what has, with its date. This is an
order in which to try the first hub and the first tiles, so that each step
leans only on steps that have worked, and a step that fails says what was
wrong. The reasons and the details are in the three READMEs; this page
points at them.

The READMEs keep lists of what no board has shown yet
([`firmware/README.md`](firmware/README.md), "What is untested";
[`firmware/STATUS.md`](firmware/STATUS.md), "Missing";
[`pcb/README.md`](pcb/README.md), "First flash, untested";
[`hub/README.md`](hub/README.md), "Before ordering: not yet verified").
Each step below names what it settles. Change the entry there when a board
has shown it, either way.

## What to have on the table

- A multimeter and a scope.
- A USB meter that goes between the computer and the hub and shows the
  current.
- A powered USB hub, one with a supply of its own, for a board's first
  minutes: a short then ends at that hub's port and not at the computer's.
- A plain 5 V USB charger, or a power bank that stays on at 50 mA, to
  stand in for the computer in the shorts of section 5: the hub's chip
  gets its power from the USB socket, and then nothing else hangs on it.
- A 9 V battery and a 1 kΩ resistor, or a bench supply set to 9 V and
  10 mA, for one check in step 1.
- Resistors of 5 W: 15 Ω, 12 Ω and 6.8 Ω, and a meter that reads the
  current through them, for section 5.
- A computer with `dfu-util`, Python 3.8 and `arm-none-eabi-gcc`. The
  boards need not hang on that one: any Linux PC with a 64-bit x86 chip
  will do for the bench, with `pianotool` on it and nothing else
  (section 0).
- A USB-C cable to the computer, a USB-C PD charger with its cable, and
  50 mm JST GH 6-pin cables.
- Something to bridge two neighbouring debug pads with.
- An SWD probe that knows the AT32F405 (Artery's AT-Link), as the way out
  if a first program does not go in the way it is meant to.

## 0. On the PC

```
cd firmware
bash tools/fetch_deps.sh
make test
make test-tools
make tile hub CROSS=/path/to/bin/arm-none-eabi-
```

`build/hub/hub_factory.bin` and `build/tile/tile_factory.bin` are what a
chip gets first.

```
make pianotool
```

puts both, and all that the steps below ask of a PC, into one file,
`build/pianotool/x86_64-unknown-linux-musl/release/pianotool`
(`firmware/README.md`, "One program for the PC"). Copy it to the computer
on the bench, `chmod +x pianotool` there, and before any board is plugged
in:

```
sudo ./pianotool hub --check
```

It names the hub's program inside it (`version 0003`), then says `this
computer's USB answers this program`, and ends with `error: no hub in its
ROM is on USB`, which is right with no hub there. The middle line is its
USB code asking a device of this computer what it is. One PC has given
that line; if another says something else, `dfu-util` is the way for
step 4.

Where a step below says `python3 tools/flash_tile.py`, `tools/update.py`
or `tools/monitor.py`, `sudo ./pianotool flash`, `sudo ./pianotool update`
and `sudo ./pianotool` with its page do the same, with the same options.
Neither the scripts nor the program have met a board. Where one fails
and the other works, write down which.

## 1. The hub alone, nothing in its tile port

1. **Look.** The marks that `hub/README.md` lists for JLCPCB's picture,
   now on the board itself: the dots of U1 to U6 at their pin-1 marks, the
   bars of D1 and D2 at the silkscreen's bars, the flat of each LED's rim
   at the square pad. If the two LEDs and the two buttons were left out of
   the order, solder them in from the front. On the back, R32 lies
   between the two buttons' legs, and its 3.3 V end is half a millimetre
   from a leg of USER (SW2): keep the solder on the leg. U5 and U6, the
   two eFuses, are 2 mm wide with their pads underneath: solder that
   joins two pads shows at the edge, if at all, and the meter says more.
2. **Meter, before any power.** No short from `+3V3` to ground (debug
   pads J1: pad 1 and pad 6), with USER held down as with it let go: solder
   from that leg to R32 shows only while the button is down. None from
   `VIN` to ground (tile port J4: `VIN, GND, A, B, GND, VIN`). And none
   between the three supplies, each pair of them: the computer's 5 V
   (R37, either end), the charger's (D1, the end with the bar) and `VIN`.
   A good board reads tens of kilohms or more there. A few ohms is solder
   across an eFuse, and would put the charger's 15 V on the computer's
   port.
3. **The ROM.** Hold BOOT and plug the socket marked USB into the
   powered hub, with the USB meter in the line, and that hub into the
   computer. Straight into the computer comes later, when steps 6 and 7
   have gone well. `sudo ./pianotool hub --check` should find the chip's
   ROM, and `dfu-util -l` list it (2e3c:df11). The check prints the ROM's
   own words for its flash, how many bytes it takes at a time, and its
   state. The first hub's were `@Internal Flash /0x08000000/128*002Kg`,
   pieces of 2048 bytes, and `dfuIDLE, OK: no error`; if a board says
   something else, write it down. J1 pad 1 reads 3.3 V. If
   no device shows, SWD on J1 is the other way in, and `hub/README.md`,
   "The ROM bootloader's other listeners", says what else that ROM
   listens to.

   On a hub whose BOOT button is not soldered in yet, a wire does the
   button's work while the plug goes in: SW1's four holes are two rows
   4.5 mm apart, one row 3.3 V and the other BOOT0, and the wire joins a
   hole of each (it is the pair of holes that are close together, not
   the pair 6.5 mm apart). About 1 mA flows in it.

   If the check ends with `it does not say how its flash is laid out`,
   or with words of the ROM's that it cannot read, write those down too.
   The program erases nothing on a guess. `--assume-layout`, with
   `--check` and in step 4, is your word that the chip on this board is
   the AT32F405RC it was ordered with.

   If J1 pad 1 reads nothing while both ends of R37 read 5 V, look at U2's
   pin 3: of the three pins in the row that faces C10, the end one, which
   no track leaves. It is the
   regulator's enable and is open on purpose: 0.3 µA from the chip hold it
   up. Flux or a whisker of solder from it to ground switches the regulator
   off, and a probe can do the same (a scope's 1 MΩ does), so clean first
   and measure the output, not the pin.
4. **The first program.**

   ```
   sudo ./pianotool hub
   ```

   or the button `First program, the hub` on its page. It erases, writes,
   reads back and has the ROM start the program, and ends with `the hub
   runs its program`. On the first hub it took about eight seconds: 3.9 s
   to erase, 3.8 s to write, 0.4 s to read back (`firmware/README.md`,
   "The first program").
   If it stops with an error, run it once more with `-v` and keep what
   it prints; a hub that was erased and not written is still in its ROM
   after BOOT and the plug. The other way is

   ```
   dfu-util -a 0 -d 2e3c:df11 -s 0x08000000:leave -D build/hub/hub_factory.bin
   ```

   and after it, unplug, and plug in again without the button.
5. **It runs.** The computer shows one serial port and one MIDI port,
   0x1209:0x0001. STATUS is dark until the computer has set USB up and
   then blinks slowly: no tile. On the serial port (any terminal program,
   any speed) `version` answers `piano hub, firmware 0003, protocol 1,
   id ...`. This settles the clock from the 12 MHz crystal, USB on
   PA11/PA12, and that the bootloader starts a program at all.
6. **The computer's 5 V.** `power` prints the state, `tiles: ... mV`, a
   line for the charger, one for the PD chip (`not found`: it is powered
   by the charger), one for the computer with both CC pins and the limit
   (`0.5 A` or `1.43 A`), what the tiles may draw (`450 mA from the
   computer` on a port that says nothing), and one for USB. It should say
   `state: host` and `tiles:` at about 5000 mV, the meter on J4's outer
   pins the same, and POWER is lit. This settles the ADC through its
   dividers and the USB path's eFuse. D1's bar reads 0 V meanwhile: the
   charger's eFuse lets nothing back into the PWR socket.
7. **The charger, still with no tile on the cable.** Plug it into PWR.
   `power` should show `state: pd`, `charger:` at about 15000 mV with
   `asked for 15 V, agreed`, the PD chip's address and `0 errors`, and
   `tiles:` at the same voltage. `set pd 12`, `set pd 9` and back to
   `set pd 15` should each show there within a second or two: the state
   is `host` while the charger changes over, and `pd` again once it has
   said what it has at the new voltage. A tile takes 20 V at the most,
   so this step comes before any tile is plugged in. It settles I2C to
   the CH224A, that chip's registers, and the PD path's eFuse. (The
   hub's chip runs from the computer's USB only: on a charger alone the
   hub is off.)

   The firmware holds the tiles to the current the charger says it has
   at the voltage it gives, and takes them off a charger whose number no
   longer stands (`firmware/DESIGN.md`, "A charger's number"). A number
   is taken back when the charger's voltage goes somewhere else for
   10 ms, when the chip's PG goes for as long (`agreed` in the
   `charger:` line), when `charger offers` reads 0, and when the chip
   has not answered for half a second. How the CH224A behaves in all of
   this is known from its datasheet only, and the firmware may turn out
   too strict for it or not strict enough. So look and write down:
   - `tiles may draw: ... mA from the charger` shows the charger's number
     at each voltage, as its label has it.
   - `power` several times in the two seconds after each `set pd`, and
     after plugging the charger in: what `status`, `charger offers` and
     `agreed` do while the voltage changes, and for how long. For a
     second and a half the `tiles may draw` line may end in `(the least
     it said since the change)`.
   - `charger's number: taken back ... times since the hub started, last
     because ...` is the count of all that. One or two more at each
     `set pd` and at plugging in are as it should be (`its voltage
     changed while it was asked for one`, or `it said so no more` if the
     chip read 0 in between). Then leave the charger alone for ten
     minutes at each voltage: the count should stay, and the state `pd`.
     One that grows by itself says which rule this chip or this charger
     trips. With tiles on, each of those would be a restart for them, or
     a moment on the computer, and three in a row end as `locked`.
   - `errors` stays at 0 over those minutes. A count that grows is I2C
     going wrong: when no read gets through for half a second, the
     number is taken back.
   - A 5 V supply that speaks no PD (a phone charger with a USB-A socket
     on an A-to-C cable): `state: host` and `tiles may draw: nothing from
     the charger (no word of what it has: set plain), 450 mA from the
     computer`. Five seconds after plugging it in, `set plain 1000`
     makes it `state: pd`, and `set plain 0` makes it `host` again.
   - A charger that raises its voltage and gives no number (a Quick
     Charge one may; the CH224A speaks that too) is the same at 9, 12 or
     15 V: `plain` is in mA at 5 V and stands for the same watts there.

   With a scope, on D1's bar and on the computer's 5 V at R37, while the
   charger is plugged in, while `set pd` steps up and down, and while the
   charger is pulled:
   - D1's bar stays under 24 V, where D1 begins to conduct; U5's input
     stands 28 V. A USB-C charger switches its 5 V on only once the plug
     is in and raises it slowly, so nothing much is expected here
     (`hub/README.md`, "Power").
   - The computer's 5 V does not move by more than a few tenths of a volt.
     U6 keeps the tiles' 15 V off it, and has a microsecond to notice.
8. **Nothing flows backwards.** Unplug the computer and leave the charger
   in. The hub is off: `VIN` and R37 read 0 V and J1 pad 1 no more than a
   few tenths of a volt, though D1's bar has the charger's voltage (the
   CH224A asks for 15 V by itself).
   Then with nothing in either socket: 9 V through 1 kΩ onto `VIN`, plus
   to an outer pin of J4 and minus to the pin next to it. `VIN` is at
   nearly 9 V; R37 and D1's bar read a fraction of a volt, the eFuses'
   leakage into the dividers there (0.2 V and 0.1 V for each microamp).
   Volts there mean an eFuse lets current back into a socket.
9. **Into the ROM and back.** `bootloader hub`: the DFU device is there
   again, without the button (`sudo ./pianotool hub --check` sees it).
   Unplug and plug in to come back. `reboot hub` restarts it. The USER
   button is `panic`.

## 2. One tile on the hub, on the computer's 5 V

The USB path's eFuse stops at 0.5 A, so a mistake on a tile ends as a
fault line in `power`. Leave the charger out for this step.

1. **Meter.** No short from `VIN` to ground at a port, none from `+3V3`
   to ground (the tile's J1: pad 1 and pad 6).

   And every cable by itself, before its first use: six wires, each from
   a contact at one end to one at the other, straight through or all six
   the other way round, and none to its neighbour. On the boards the two
   `VIN` contacts of a port are joined, and the two grounds, so once a
   cable is plugged in a broken wire hides behind its twin, and that one
   contact, rated 1 A, then carries all that the port does. A cable with
   its wires in any other order can put `VIN` on a data pin
   (`pcb/README.md`, "Not added").
2. **Power.** One cable from the hub to any port of the tile, either way
   round. `power`: `tiles:` at about 5000 mV, and `computer:` somewhere
   near 250 mA. That is a tile's 1.2 W, and most of it is the sensors',
   which draw it with or without a program. On the tile J1 pad 1 reads
   3.3 V. Pad 2, the capacitor behind BOOT0, rises to about 3 V within
   two seconds on a blank chip.

   Then the USB meter: what it shows with the tile, less what it showed
   with the hub alone, is what the tile draws, and `computer: ... mA` is
   what the eFuse reports of it. The firmware holds the tiles to what a
   source offers by that report, and allows it to be 15 % short. The
   eFuse's datasheet promises that from 0.5 A up, and one tile is half of
   that. If the report is short by more, write both numbers down: the
   allowance is `PWR_READING_PCT` in `firmware/core/power.h`.
3. **The first program.** `python3 tools/flash_tile.py --check` only
   looks. Then

   ```
   python3 tools/flash_tile.py --blank
   ```

   and press no key meanwhile. In the simulator the first tile takes
   about 21 s. If it does not go in, the ways down, each needing less of
   the board to work:
   - `--blank --cut-ms <ms>`: a longer or a shorter power cut.
   - `--rom`: the script makes the cable quiet and asks for a bridge from
     J1 pad 1 to pad 2 while the tile gets its power. That leaves out the
     capacitor and the cut; the ROM, the tap and the hub's bridge remain.
   - SWD, with pad 2 bridged to pad 6 meanwhile. That leaves out all of
     them.

   Whichever worked, write down which did not: `pcb/README.md`, "First
   flash, untested", is the list of what each can be.
4. **It runs.** STATUS on the hub is lit steadily. `tiles`, `grid`,
   `info 0` and `fw 0` show the tile, where it is and what it runs. J1
   pad 2 is at 0 V now: the program holds BOOT0 low. `info 0` gives each
   port's rate, and 4 Mbaud is where a good cable ends up; `grid` ends
   with a `slow:` line for a cable that stays at 1 Mbaud, and why.

## 3. The keys

- `adc 0 on` prints the tile's ADC values. A switch pressed, or a magnet
  held over a sensor, moves one of them: key `5 * column + row`, column 0
  the west one and row 0 the south one. All 40 in their places settle the
  mux table (`pcb/README.md`, "Pin map"). `adc off`.

  How far a value moves, from the key up to the key on the floor, is the
  first thing to write down. The sensor gives 1.0 mV per gauss and a
  count is 0.8 mV. Gateron's figures for a Magnetic Jade Silent, 125 G
  up and 700 G down over a 1.2 mm board, make that about 700 counts,
  and somewhat less over this board's 1.6 mm. Under 64 counts a key cannot
  be calibrated.
- `cal start`, every key to the floor, `cal stop`, `save all`.
- `events on` prints an `ev` line for every key on and off, and the MIDI
  port gives the notes.
- Or all of it at once: end the terminal, `python3 tools/monitor.py` and
  the page it names. It draws the tile and every key as far down as it
  is, so a key that sticks, reads the wrong way round or sits in another
  key's place shows at once (`firmware/README.md`, "Monitor"). The
  program has never met a real hub either: if it and the terminal
  disagree, believe the terminal.
- The noise: `firmware/README.md`, "The keys themselves, for a program",
  says how to find `posstep` for the real board. Its 6 is a guess.
- The noise on 5 V and on 15 V. By its datasheet's figures U2 leaves
  pulses out on the computer's 5 V and none on a charger's 15 V
  (`pcb/README.md`, "Power"). With `tset all posmode 2`, `tset all posstep
  0`, `depth on` and hands off, count the lines a still tile sends in ten
  seconds on the one and on the other, and look at how far one key's `adc`
  value wanders on each. Write both down. If 5 V is plainly the noisier,
  the keys want a higher `posstep` there, or an AP63201 on U2's pads once
  there are some.
- The scan rate, with a scope: the highest select line (S2, PC4) should
  be a 2 kHz square wave, one period to a scan. The manual is of two
  minds about the ADC's clock, and this shows which.
- The table from sensor reading to key travel is a guess as well;
  `firmware/tools/gen_lut.py` says how to measure a switch.

## 4. The first-flash parts, with a scope

On one tile that has its program. `bootloader 0 <ms>` sends it into its
ROM as often as needed; a flashing brings it back, and so do fifteen
seconds without power (`power off`, wait, `power auto`) or a bridge from
J1 pad 2 to pad 6.

Two channels on one screen for the first two: J1 pad 2, BOOT0 with its
capacitor, and J1 pad 1, the 3.3 V. Trigger on pad 1 falling, 100 ms a
division.

- **The capacitor keeps its charge with the power off.** Pad 2 during
  `power cycle`, with the tile in its ROM: it should hardly fall in the
  0.3 s. By the datasheet's numbers it stands at 2.6 to 2.8 V (the
  pin's own pull-down against the 10 kΩ) and loses a quarter of a volt,
  or half a volt if the capacitor has half its value at that voltage.
  What counts is the moment pad 1 is back at 3.3 V: the chip reads
  BOOT0 as high above 1.8 V there (0.31 × VDD + 0.8 V, datasheet
  table 36), and pad 2 should be well over 2 V. Write both down. A
  capacitor that empties with the supply (BOOT0 conducting into the
  dead 3.3 V rail) shows here as pad 2 following pad 1 down.
- **0.3 s is a reset.** Pad 1 during `power cycle`: the 3.3 V has to
  fall far enough for the chip to start anew. `power cycle <ms>` tries
  other times; `--cut-ms` gives the script the one that works. The
  longer the cut, the less is left on pad 2: the two have to fit into
  one number.
- **The tap answers on one port.** With the hub's cable in the tile's N
  port and nothing in its E port, both data pins of the E header (the
  middle two) stay at 3.3 V through a whole flashing (`python3
  tools/flash_tile.py`, without `--blank`). Then the other way round.

## 5. Two tiles, then all of them

- **A blank neighbour.** Snap a second, blank tile on, cable in, and
  `python3 tools/flash_tile.py --blank` again: the first tile gives it
  its program. Try the cable both ways round, and the hub's cable in
  other ports. The script ends with `grid`: compare it with the table.
- **4 Mbaud.** No `slow:` lines at the end of `grid`. With `tset all
  posmode 2` and every key moving, `stats` and `info <tile>` go on
  showing no bad frames. (`tools/monitor.py` does that by itself and
  shows the rates, the slow cables and the counts next to the drawing.) Both data lines on the scope, on a cable each
  way round and on the hub's. If it goes badly: a build with `RATE_MAX`
  set to `RATE_1M` in `firmware/core/proto.h`, which goes in through the
  hub (`firmware/DESIGN.md`, "What is left for later").
- **An update.** `python3 tools/update.py --check`, then `python3
  tools/update.py` with a build that differs from the one the boards
  run. How long it takes, and what the erases do meanwhile to the keys,
  the cables and USB.
- **Power.** A computer's port that says nothing carries one tile (450 mA
  for the tiles), one that says it has 1.5 A five at the most; for more,
  the charger. A second tile on a plain port should end within a moment
  as `state: locked` and `last fault: the tiles drew ... mA, give or take
  15 %, and the computer has 450 mA for them`, and plugging the charger
  in should bring both back: that is the budget of
  `firmware/DESIGN.md`, "Power", and nothing but a board can show that
  it bites where it should. A third tile is more than that eFuse lets
  through at all: three tries a second apart, then `locked` with `last
  fault: eFuse flag` or `output low`, `... at 500 mA (the computer has
  450 mA for the tiles)`. Which of the two it is, and whether the count
  of current gets there first, is worth writing down. The charger brings
  those back too. On a computer's USB-C port that speaks PD (a laptop's,
  mostly): `power` a few times in the first seconds after plugging in.
  `offers` may jump, since it is what the pins read in that moment;
  `limit` and `tiles may draw` should not. A scope on a CC pin (R3 or
  R4) shows the messages: bursts of a millisecond or two, for some
  seconds. With all tiles on: `power` shows the voltage,
  the current and no fault, and `power cycle` restarts every one of them
  (`hub/README.md` ends with that question).
- **Switching on, at the most a source allows.** The count of current
  runs from the moment the tiles are switched on, with 40 ms over the
  budget allowed. That the tiles' start fits into that is arithmetic
  (the eFuse's ramp of 2 V/ms, 10 µF a tile) until it is seen: one tile
  on a port that says nothing, five on one that offers 1.5 A, and as
  many on the charger as its number carries, `power cycle` ten times
  each. Every time the state should come back as it was, with no `last
  fault`. A `locked` here is a false alarm, and worth a scope on `VIN`
  and a current probe before `PWR_BUDGET_MS` is touched. With a charger
  in PWR, tiles that are off wait for it before they are switched on:
  `state: pd wait`, for a second or so with a charger that says what it
  has, and for four and a half with a supply that gives none of the
  voltages asked for. After that the computer has them, or that supply
  if `plain` speaks for it.
- **What the hub reads as current.** The budgets are held with the
  eFuses' own reading of the current, which TI specifies from 0.5 A up,
  and a plain port's 450 mA lie under that. With no tile, the computer's
  5 V through the powered hub, and a meter in series with the resistor:
  15 Ω across `VIN` (0.33 A), and `computer: ... mA` in `power` against
  the meter. Then 12 Ω (about 0.41 A; the count starts at a reading of
  391 mA): whether that ends as `locked`, and `the tiles drew ... mA`
  against the meter. A reading that is under the meter by more than
  15 % lets tiles draw more than the port offers, unseen:
  `PWR_READING_PCT` is the number to raise then. On the charger at
  `set pd 9`, 15 Ω (0.6 A, 5.4 W: for a few seconds) and `charger: ...
  mA` the same way.
- **From one input to the other.** With tiles on the charger, `power`
  now and then and the scope on `VIN`:
  - The charger plugged in while the computer feeds a tile: both eFuses
    are on for 20 ms, `VIN` goes from the one voltage to the other with
    no dip between, and the tile does not restart (`tiles` shows it).
  - `set pd 9` from 15 V. The tiles leave the charger at once and
    without the 20 ms, since what it has at 9 V it has not said yet. One
    tile on a plain port goes to the computer for as long as the
    charger takes: `VIN` dips while U6 starts, and whether the tile
    restarts there is to write down. More tiles than the computer
    has for go off, `locked` with `the tiles drew ...`, and come on
    again by themselves when the charger has said its number. Either
    way they end on the charger at 9 V, the same watts at more amps.
  - A plain 5 V supply and one tile on the computer: `set plain 1000`
    hands the tile to the supply, with the 20 ms and no dip. `set plain
    0` hands it back at once and without them, as `set pd` does.
- **At 5 V, the far end.** With as many tiles as the port carries, and
  the keyboard in a line so that the last tile is as far from the hub as
  it can be: a meter on the outer pins of a free port of that tile,
  against `tiles:` in `power`. A tile needs 3.8 V there
  (`pcb/README.md`, "At 5 V"). Write down both and the number of tiles:
  what 5 V carries, and how far, is arithmetic until then.
- **What goes wrong, on purpose.** Each eFuse has an input and an
  output, and both pins of both count in every one of these. The pins
  themselves lie under the packages, so the probes go on the nearest
  part on the same copper, with the ground spring and not the long
  lead, which rings by itself at these speeds:
  - `VIN`, the output of both: across C19 for U6 and across C20 for U5,
    each 6 mm from its pin (the meter says which end is ground). D2's
    bar is `VIN` as well, 6 mm from U6 and 14 mm from U5.
  - U5's input, `V_PD`: the ends of R15 and R16 that point away from U5.
    R15's is `V_PD` and R16's is ground, 1.1 mm apart (0402: a fine
    tip). That is 4 mm of track from the pin. C15 is easier to reach, on
    the same track 8 mm from the pin.
  - U6's input, the computer's 5 V: across C18, 3 mm from the pin.

  What the pins stand: an input 28 V; an output −0.3 V (−0.8 V for less
  than a microsecond), 28 V, and no more than 21 V above its own input.
  For U6 that last one is `VIN` under 26 V with the computer plugged in
  and under 21 V with it pulled out.
  - Too much, on the computer's 5 V through the powered hub and with no
    charger: a 6.8 Ω resistor of 5 W across `VIN` (0.74 A, where the path
    lets 0.5 A through). The tiles' voltage drops to what the limit
    leaves, 3.4 V, and `power` should show `output low` and, a try or
    two later, `locked`: with `eFuse flag`, with `output low`, or with
    `the tiles drew ...` if the count of current gets there first. Which
    one, is worth writing down.
  - A short: `VIN` to ground at the far end of a cable (a spare header,
    or a tile's free port: an outer pin to the one next to it). On the
    computer's 5 V first, through the powered hub. The eFuse cuts off
    within microseconds, and the cable's inductance pulls `VIN` under
    ground for a moment: D2 is there to hold that at half a volt. D2
    sits 14 mm from U5, so look at C20 and C19, not at D2.
  - The same short on the charger, at `set pd 9` and then at 15 V, each
    only when the one before looked clean. U6 is then all that stands
    between `VIN` and the computer's port, so the computer stays out of
    it at first: `set pd 9`, `save`, and the USB cable into the plain
    USB charger or the power bank. The hub starts, the tiles' port goes
    on the charger by itself (POWER is lit), and after a short it tries
    twice more and stays off until the charger is pulled and put back.
    There is no console then, and the scope is all there is to read: one
    probe on `VIN` at C20, one on U6's input at C18, which should not
    move at all. When that looked clean, once more with the computer
    behind the powered hub, for what `power` says.
  - The same shorts on the charger once more, with tiles on the port and
    drawing their current, and the second probe on U5's input. This is
    the one measurement that says whether U5's input stays inside the
    28 V it stands: D1 begins to conduct between 22.2 and 24.5 V and
    promises nothing under 28 V (`hub/README.md`, "Power").
    - Where: R15 and R16, as above. Trigger on `VIN` falling, 100 ns a
      division, then 1 µs, then 100 µs. The same at C15 once, to see
      what the 4 mm between them make.
    - What to expect: `V_PD` drops while the short draws on the
      capacitors at U5's input, and when U5 has cut off, the charger's
      cable fills them again and carries `V_PD` past the charger's
      voltage. Write down the lowest point and the highest, and how long
      U5 took: TI gives 500 ns as typical, for a current of three times
      the limit and more, and no upper limit.
    - What is not seen: the last 4 mm to the pin. For the nanoseconds in
      which U5 cuts the current off they add something at the pin that
      no probe point on this board shows: by an estimate (3 to 4 nH of
      track) some tenths of a volt, and a volt or two at the worst. So
      2 V come off every limit read here.
    - At `set pd 9` first: ten shorts each with the shortest and the
      longest charger cable there is. A peak above 13 V there: stop. At
      15 V the swing is about twice as large, since the capacitors hold
      less at the higher voltage, and that would be past 24 V.
    - Then the same at 15 V. The peak has to stay under 26 V, which is
      the 28 V less those 2 V, and should stay under 24 V. The numbers
      go into `hub/README.md` in place of the model's.
  - The charger pulled out while it feeds the tiles, and plugged in
    while the computer does: how far `VIN` dips, whether a tile restarts
    (`tiles` shows it), and that the computer's 5 V at C18 stays where
    it was.
  - The computer pulled out while the charger feeds the tiles at 15 V,
    with the probes on `VIN` at C19 and on C18. The hub's chip loses its
    supply and the tiles go off with it; until then U6 has all of `VIN`
    across it, and `VIN` has to stay under 21 V.
- **A tile plugged into a live cable.** `power off`, plug, `power auto`
  is the way that is kind to the contacts: a tile's 10 µF otherwise
  fills from its neighbours' in a microsecond, past the eFuse and its
  slow ramp. It will happen anyway, so look once, at 5 V and then at
  15 V, with the scope on the new tile's `VIN`: the peak should end at
  the tile's TVS, under 25 V (the buck stands 35 V), and `power` on the
  hub should show no fault, or say which.
- **Asleep.** With the computer suspended, the USB meter shows what the
  hub draws: tens of milliamps, where USB allows a suspended device
  2.5 mA. The firmware switches the tiles off and nothing else
  (`firmware/README.md`, the weak spots); this is the number for whoever
  writes the rest.

## 6. Before a hub leaves the bench

- A USB product ID of its own (`firmware/README.md`, "USB ID").
- The measured numbers into the READMEs in place of the guesses: the
  cut, the times of a flashing and an update, `posstep`, the travel table.

## What the boards have shown

Kept as it comes in. A step is here when a board has done it, and what
nobody looked at is said with it.

**2026-12-17, the first hub** (its chip's id is b3fe008f). The two LEDs
and the two buttons are not soldered in, so there is no light to see and
no button to press. The USB socket straight into a laptop, nothing in
PWR, nothing in the tile port.

- Section 1, steps 1 and 2 (look, meter): nothing reported.
- Step 3, the ROM. BOOT was a wire across SW1's holes. `sudo ./pianotool
  hub --check` found USB 2e3c:df11, `DFU in FS Mode`, with the flash as
  `@Internal Flash /0x08000000/128*002Kg`, pieces of 2048 bytes, and
  `dfuIDLE, OK: no error`.
- Step 4, the first program. `sudo ./pianotool hub` with the factory file
  inside it, 258048 bytes: erased in 3.9 s, written in 3.8 s, read back
  the same in 0.4 s. The ROM started the program and the serial port
  came.
- Step 5, it runs. `version` answered `piano hub, firmware 0003, protocol
  1, id b3fe008f`. Nobody looked for the MIDI port.
- Step 6, the computer's 5 V. `power` said

  ```
  state: host
  tiles: 5075 mV
  charger: 46 mV, 0 mA, asked for 15 V
  pd chip: not found (it is powered by the charger)
  computer: 5030 mV, 0 mA, offers 500 mA (cc 2 and 424 mV), limit 0.5 A
  tiles may draw: 450 mA from the computer
  usb: configured
  ```

  which is what the step expects. `tiles` reads 45 mV more than the 5 V
  it comes from: that is two dividers of 1 % resistors, not a voltage
  that rose. 424 mV on one CC pin is a port that names no current (56 k
  to its 5 V over the hub's 5.1 k is 420 mV). No meter was on J4.
- Steps 7 to 9 (the charger, nothing flows backwards, into the ROM and
  back): not yet.
- No tile has been on it. The tile boards are here; the cables that
  bring them power are not yet.

**2026-12-19, the first tile** (its chip's id is e148f587). One tile on
that hub's cable, the hub's USB socket in the laptop, nothing in PWR.

- Section 2, step 2, power, with the tile still blank. `power` said

  ```
  state: host
  tiles: 4983 mV
  charger: 38 mV, 0 mA, asked for 15 V
  pd chip: not found (it is powered by the charger)
  computer: 4966 mV, 221 mA, offers 500 mA (cc 419 and 0 mV), limit 0.5 A
  tiles may draw: 450 mA from the computer
  usb: configured
  ```

  which is what the step expects. 221 mA is the eFuse's own report, and
  no meter was in line to hold against it. The computer's 5 V stands
  64 mV lower than with the hub alone. Nobody measured J1's pads.
- Step 3, the first program. `sudo ./pianotool flash --check` said that
  the hub sees no tile on its cable, as it does of a tile with no
  program. `sudo ./pianotool flash --blank`, with the file inside that
  program, did it in its first round and with the 300 ms cut it starts
  with. None of the ways down was needed. It printed

  ```
  round 1: the tiles' power goes off and on; tiles without a program come back in their ROM bootloader
  the ROM bootloader answers (bridge swapped, 115200 baud): protocol 0x33, version 0x4e03
  chip: AT32F405RCT7 (0x70053240)
  erased 126 sectors, 0x08000000 to 0x0803efff (1.9 s)
  wrote 24064 bytes; the other 233984 are blank (3.0 s)
  read back 30240 bytes, what was written and both ends of every blank sector: the same (4.0 s)
  tile e148f587, on the hub's cable, has its program: the file's
  1 tile got a program; the hub sees 1:
  hub on tile 0
  1 x 1
  0
  ```

  So on this tile the capacitor on BOOT0 held through the cut and the
  blank chip came back in its ROM, the ROM answered on the cable through
  the tap and the hub's bridge (`swapped` was the way round for this
  cable; `straight` is tried first), and after the last write the tile
  came up in its program, where the hub found it. How long the whole run
  took was not written down; the three steps with a time make 9 s of it.
  The `grid` at the end has no `slow:` line.
- Step 4 and section 3: the keys make sound through the Sound tab of
  pianotool's page, in a browser on the same laptop. So the tile runs its
  program, the hub hears it over the cable, and its keys reach the page.
  It is also the first time that page has had a real hub behind it.
- Section 1, step 7, a part of it: a supply on PWR that gives 5 V and
  names no current, plugged in while the tile was on and running. What
  was at the cable's other end was not said. `power` said

  ```
  state: host
  tiles: 4998 mV
  charger: 5052 mV, 0 mA, asked for 9 V
  pd chip: at 0x22, status 0x00, charger offers 0 mA, 0 errors
  computer: 4998 mV, 212 mA, offers 500 mA (cc 420 and 0 mV), limit 0.5 A
  tiles may draw: nothing from the charger (no word of what it has: set plain), 450 mA from the computer
  usb: configured
  ```

  which is that step's line for a 5 V supply that speaks no PD. The hub
  asked for 15, 12 and 9 V, got none of them, and left the tile on the
  computer. It is the first time the CH224A answered on I2C, and the
  first reading through the charger's divider. 212 mA is the tile with
  its program running; blank it was 221 mA. No charger that speaks PD
  has been in PWR yet, so nothing above 5 V has been on the board, and
  U5 has not been switched on.
- Not reported yet: step 1 (the meter), `info 0` and the cable's rate,
  whether all 40 keys answer and in their places, calibration, the
  noise.

**2026-12-19, four tiles.** Later the same day four tiles were on that
hub, and they play: "it works with 4 tiles". No more than that was said.

- Section 5 in part: four tiles have programs and make sound together.
- Not reported yet: how they are arranged and what `grid` says of it;
  what feeds them and what `power` says (two tiles are more than a port
  that names no current has for them; the advice had been `set plain
  2400` for the wall plug in PWR, 5 V and 2.4 A a socket); how tiles two
  to four got their programs (`flash --blank` with all of them cabled,
  where a tile gives its program to its neighbour, or one at a time on
  the hub's cable); the cables' rates.
