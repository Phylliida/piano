# Bring-up: the first boards

Nothing in this repository has run on hardware. This is an order in which
to try the first hub and the first tiles, so that each step leans only on
steps that have worked, and a step that fails says what was wrong. The
reasons and the details are in the three READMEs; this page points at them.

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
- A 9 V battery and a 1 kΩ resistor, or a bench supply set to 9 V and
  10 mA, for one check in step 1.
- A computer with `dfu-util`, Python 3.8 and `arm-none-eabi-gcc`.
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

## 1. The hub alone, nothing in its tile port

1. **Look.** The marks that `hub/README.md` lists for JLCPCB's picture,
   now on the board itself: the dots of U1 to U6 at their pin-1 marks, the
   bars of D1 and D2 at the silkscreen's bars, the flat of each LED's rim
   at the square pad. If the two LEDs and the two buttons were left out of
   the order, solder them in from the front. U5 and U6, the two eFuses,
   are 2 mm wide with their pads underneath: solder that joins two pads
   shows at the edge, if at all, and the meter says more.
2. **Meter, before any power.** No short from `+3V3` to ground (debug
   pads J1: pad 1 and pad 6), none from `VIN` to ground (tile port J4:
   `VIN, GND, A, B, GND, VIN`). And none between the three supplies, each
   pair of them: the computer's 5 V (R37, either end), the charger's (D1,
   the end with the bar) and `VIN`. A good board reads tens of kilohms or
   more there. A few ohms is solder across an eFuse, and would put the
   charger's 15 V on the computer's port.
3. **The ROM.** Hold BOOT and plug the socket marked USB into the
   powered hub, with the USB meter in the line, and that hub into the
   computer. Straight into the computer comes later, when steps 6 and 7
   have gone well. `dfu-util -l` should list the chip's ROM (2e3c:df11 on
   other AT32 chips; not known for this one). J1 pad 1 reads 3.3 V. If no device
   shows, SWD on J1 is the other way in, and `hub/README.md`, "The ROM
   bootloader's other listeners", says what else that ROM listens to.

   If J1 pad 1 reads nothing while both ends of R37 read 5 V, look at U2's
   pin 3: of the three pins in the row that faces C10, the end one, which
   no track leaves. It is the
   regulator's enable and is open on purpose: 0.3 µA from the chip hold it
   up. Flux or a whisker of solder from it to ground switches the regulator
   off, and a probe can do the same (a scope's 1 MΩ does), so clean first
   and measure the output, not the pin.
4. **The first program.**

   ```
   dfu-util -a 0 -d 2e3c:df11 -s 0x08000000:leave -D build/hub/hub_factory.bin
   ```

   Unplug, and plug in again without the button.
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
   `set pd 15` should each show there within a second or two. A tile
   takes 20 V at the most, so this step comes before any tile is plugged
   in. It settles I2C to the CH224A, that chip's registers, and the PD
   path's eFuse. (The hub's chip runs from the computer's USB only: on a
   charger alone the hub is off.)

   The firmware holds the tiles to the current the charger says it has,
   and leaves a charger whose number it can no longer read
   (`firmware/DESIGN.md`, "Power"). How the CH224A behaves there is
   known from its datasheet only, so look and write down:
   - `tiles may draw: ... mA from the charger` shows the charger's number
     at each voltage, as its label has it.
   - `power` several times in the two seconds after each `set pd`: for a
     second and a half the line may end in `(the least it said while the
     voltage changed)`. Whether the chip's `charger offers` goes to 0
     meanwhile, and for how long, is the thing to write down. If the
     state drops to `host` and the line says `(it said what it has, and
     says so no more)`, the chip was silent for over a second: the
     firmware is then too strict for this chip, and `PWR_PD_WORD_MS` is
     the number to raise.
   - `errors` stays at 0 over some minutes. A count that grows is I2C
     going wrong: when no read gets through for half a second the number
     counts as not said, and a second later the charger is left.
   - A 5 V supply that speaks no PD (a phone charger with a USB-A socket
     on an A-to-C cable): `state: host` and `tiles may draw: nothing from
     the charger (5 V, and no word of what it has: set plain), 450 mA
     from the computer`. After `set plain 1000` it is `state: pd`, and
     after `set plain 0` it is `host` again.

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
   again, without the button. Unplug and plug in to come back. `reboot
   hub` restarts it. The USER button is `panic`.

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

- **The capacitor keeps its charge with the power off.** J1 pad 2 during
  `power cycle`, with the tile in its ROM: it should hardly fall in the
  0.3 s.
- **0.3 s is a reset.** J1 pad 1 during `power cycle`: the 3.3 V has to
  fall far enough for the chip to start anew. `power cycle <ms>` tries
  other times; `--cut-ms` gives the script the one that works.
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
  and a current probe before `PWR_BUDGET_MS` is touched.
- **From one input to the other.** With tiles on the charger, `power`
  now and then and the scope on `VIN`:
  - `set pd 9` from 15 V: the watts stay and the amps rise. With a
    charger that says 3 A at both voltages nothing should be seen at
    all. With one whose number at 15 V is under what the tiles draw at
    9 V, they go off for about a second and come on again by themselves:
    the known rough edge of asking for less under load.
  - A plain 5 V supply feeding one tile after `set plain 1000`, then
    `set plain 0`: the computer takes over, both eFuses are on for
    20 ms, `VIN` goes from the one voltage to the other with no dip
    between, and the tile does not restart (`tiles` shows it).
- **At 5 V, the far end.** With as many tiles as the port carries, and
  the keyboard in a line so that the last tile is as far from the hub as
  it can be: a meter on the outer pins of a free port of that tile,
  against `tiles:` in `power`. A tile needs 3.8 V there
  (`pcb/README.md`, "At 5 V"). Write down both and the number of tiles:
  what 5 V carries, and how far, is arithmetic until then.
- **What goes wrong, on purpose.** The scope on `VIN` at D2's bar.
  - Too much, on the computer's 5 V through the powered hub and with no
    charger: a 6.8 Ω resistor of 5 W across `VIN` (0.74 A, where the path
    lets 0.5 A through). The tiles' voltage drops to what the limit
    leaves, 3.4 V, and `power` should show `output low`, two more tries
    and then `locked`.
  - A short: `VIN` to ground at the far end of a cable (a spare header,
    or a tile's free port: an outer pin to the one next to it). On the
    computer's 5 V first, then on the charger at `set pd 9`, then at
    15 V, each only when the one before looked clean. The eFuse cuts off
    within microseconds, and the cable's inductance pulls `VIN` under
    ground for a moment: D2 is there to hold that at half a volt, and U5
    and U6 stand −0.3 V (−0.8 V for a microsecond). D2 sits 14 mm from
    U5, so look at U5's and U6's own pins too.
  - The same shorts on the charger once more, with tiles on the port and
    drawing their current, and a second probe on the charger's side of
    U5. This is the one measurement that says whether U5's input stays
    inside the 28 V it stands: D1 begins to conduct between 22.2 and
    24.5 V and promises nothing under 28 V (`hub/README.md`, "Power").
    - Where: C15, the 1206 capacitor across the wide track from D1 to
      U5. The probe's tip on its end on that track, the ground spring on
      its other end, by the board's east edge. The long ground lead rings
      by itself at these speeds. Trigger on `VIN` falling, 1 µs a
      division, then 100 µs.
    - What to expect: `V_PD` drops while the short draws on the
      capacitors at U5's input, and when U5 has cut off, the charger's
      cable fills them again and carries `V_PD` past the charger's
      voltage. Write down the lowest point and the highest.
    - At `set pd 9` first: ten shorts each with the shortest and the
      longest charger cable there is. A peak above 13 V there: stop. At
      15 V the swing is about twice as large, since the capacitors hold
      less at the higher voltage, and that would be past 24 V.
    - Then the same at 15 V. The peak has to stay under 28 V, and should
      stay under 24 V. The numbers go into `hub/README.md` in place of
      the model's.
  - The charger pulled out while it feeds the tiles, and plugged in
    while the computer does: how far `VIN` dips, whether a tile restarts
    (`tiles` shows it), and that the computer's 5 V at R37 stays where
    it was.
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
