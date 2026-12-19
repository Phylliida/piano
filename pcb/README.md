# Tile PCB (8 x 5 keys)

Made by scripts, not drawn by hand, and fully routed: KiCad's DRC reports
0 errors and 0 unrouted connections.

- **Schematic:** regenerated from `tile_circuit.py` on every run. Don't edit
  `tile.kicad_sch` by hand: the next run overwrites it.
- **Board:** no longer regenerated. `gen_pcb.py` placed the parts once and
  now refuses to run, because it would throw the routing away. Change the
  board in KiCad, or with a script that edits it in place, as
  `place_ports.py`, `remove_leds.py`, `place_boot.py` and `route_board.py`
  do.

| file | made by | what |
|---|---|---|
| `../tile_circuit.py` | you | every part and connection, as data |
| `../tilegeom.py` | you | every position the board and the printed case share |
| `tile.kicad_sym`, `tile.pretty/` | `gen_lib.py` | the MCU and sensor symbols and the switch footprint (plus LED ones, unused since the LEDs were removed) |
| `tile.kicad_sch` | `gen_sch.py` | the schematic |
| `tile.kicad_pcb`, `tile.kicad_pro` | `gen_pcb.py`, then by hand, then `place_boot.py` and `route_board.py` | every part placed, ground planes, track widths per net (`gen_pcb.py`); each key's two stubs and the power block (by hand); the 20 parts that came later (`place_boot.py`); every other track and via (`route_board.py`) |
| `../place_boot.py` | you | where the first-flash parts stand, as a table |
| `../route_board.py`, `../pcbroute.py` | you | the routing as a script, and the small router it uses |
| `tile.kicad_dru` | you | one rule that KiCad's DRC does not have of itself: a via's hole stays 0.5 mm from an unplated hole |
| `fab/tile-bom.csv`, `fab/tile-cpl.csv`, `fab/tile-gerbers.zip` | `gen_fab.py` | what JLCPCB needs to make the board and fit its parts: see "Ordering from JLCPCB" |

After changing `tile_circuit.py`:

```
../kpython.sh ../gen_lib.py && ../kpython.sh ../gen_sch.py
```

To route again, after a change to `route_board.py` or to a pin in the
circuit, start from the board as it was routed by hand. That board is older
than the first-flash parts, so `place_boot.py` puts them on first. The
router refuses a board it has already routed:

```
git show 991aaaf:pcb/tile.kicad_pcb > tile.kicad_pcb
../kpython.sh ../place_boot.py
../kpython.sh ../route_board.py
```

`route_board.py` begins by widening the silkscreen lines of the footprints
placed before `silk.py` was written (see "Ordering from JLCPCB").
`place_boot.py` adds a footprint for each part in its table, linked to its
schematic symbol, and refuses a spot that touches another part's courtyard,
a peg hole or a cover post's circle. The router's `nets` stage gives the
pads the nets `tile_circuit.py` names. The later stages name pins and
coordinates, so a moved signal means adapting the stage that routes it, and
a new part has to be placed first.

`kpython.sh` and `kcli.sh` run KiCad's Python and `kicad-cli` on one core, at
low priority. Their paths are NixOS store paths, so edit them on another machine.

## What each run proves

- **Schematic:** KiCad exports its own netlist of the generated file, and it
  must equal `tile_circuit.nets()` net for net (89 nets). Any ERC error
  stops the run. Reruns keep every symbol's UUID, so a routed board stays
  linked to its schematic.
- **Pins:** every IC connection names the pin it expects (`("U2", "3", "IN")`),
  and generation stops if the symbol disagrees. This caught the TVS diode's
  pin names on the first run.
- **Board:** `route_board.py` checks every track and via against the
  net classes' clearances as it adds them, then runs DRC with schematic
  parity and the rule of `tile.kicad_dru` in a fresh process. Result: 0
  errors, 0 parity issues, 0 unrouted connections. The 73 silkscreen
  warnings (reference texts in tight spots) are not the routing's: 72
  were there before it, and one came with the wider outlines of `silk.py`.
- **Audit:** an independent review on 2026-10-11 checked every IC's
  pin-to-pad mapping against its datasheet (all correct), plus the circuit,
  part heights and the fit with the case. Its findings are fixed below,
  except the ones listed under "Before ordering".

## The board

- **2 layers** (cheaper). This works because every part sits on the back, so
  the front is almost entirely free. HE60 routes 67 keys on 2 layers.
  - **B.Cu (bottom):** every part, each sensor's track to its mux, the
    sensors' supply, and a ground fill around them.
  - **F.Cu (top, switch side):** no parts. It is the ground plane, cut only
    by what has to cross the back's tracks: the mux lines up the middle, VIN,
    `+3V3` to the MCU, the port data lines and eight short supply hops.
  - To switch back to 4 layers (solid inner ground and power planes, easier
    routing, higher cost), set `LAYERS = 4` in `gen_pcb.py`.
- **Under each key:** the sensor is centred under the switch stem. Its 100n
  (supply) and 4.7n (output) capacitors sit beside it. Every key is identical.
- **The sensor** is the MT9101ET: 1.0 mV per gauss at 3.3 V, and good for
  1350 G either way. The board was drawn for the MT9102ET that HE60 fits
  (1.6 mV per gauss, 850 G), and JLCPCB and LCSC had none of it on
  2026-12-10. The two share a datasheet, a package, their pins and their
  supply current, so either goes on these pads, and no copper differs. The
  MT9103ET, of which there was plenty, will not do: it is good for 630 G,
  and Gateron gives 700 G at the bottom of a Magnetic Jade Silent's travel.
  The firmware scales each key's own swing, so it is the same for either.
  What the smaller part costs is signal: a press moves the ADC by five
  eighths as many counts, against the same steps of the ADC and the same
  noise on the board. The sensor's own noise shrinks with its signal (1.46
  mV RMS against 2.44, the datasheet's figures at 3.3 V). How still a key
  reads is for the bench (`BRINGUP.md`, step 3).
- **Power:** VIN (7–20 V; 5 V with less to spare, see "At 5 V" below) →
  TVS → U2, an AP63200 buck set to 3.72 V →
  U3, a TLV75733 linear regulator → `+3V3` for the MCU → FB1, a ferrite →
  `+3.3VA` for VDDA, the sensors and the muxes.
  - The 40 sensors draw about 250 mA. Dropping that from 5 V in one linear
    regulator would cost about 0.45 W of heat next to them, so the buck
    takes most of the drop and U3 burns only about 0.15 W.
  - U2 is the AP63200. The board was drawn for the AP63201, which switches
    at a fixed 500 kHz at every load, and JLCPCB and LCSC had none of it on
    2026-12-10. The two share a datasheet, their pins and every part around
    them. The difference: the AP63200 does not take its coil's peak current
    below 450 mA, and leaves pulses out when the load asks for less. A
    tile's 0.3 A or so asks for about 0.58 A of peak from 15 V and about 0.4
    A from 5 V. So from about 6.5 V up it runs as the AP63201 would, and on
    a computer's 5 V it leaves out a pulse now and then, which puts slower
    ripple on the 3.72 V. U3 and the ferrite stand between that and the
    sensors. These are sums from the datasheet's figures; what reaches the
    keys is for the bench (`BRINGUP.md`, step 3). An AP63201 goes on the
    same pads.
  - VDD and VDDA come from the same regulator, as the datasheet requires,
    within 30 mV of each other: the ferrite has 0.1 Ω at the most, and
    the datasheet allows 50 mV.
- **No LEDs** (removed 2026-10-20, `remove_leds.py` took them off the routed
  board). A tile draws about 1.2 W, so a 400-key build (10 tiles) needs
  12–13 W: about 0.85 A at 15 V, well inside the 2 A one port can bring in.
  Lit keys would have needed several times that.
- **Circles:** the case's cover posts press there. Keep them free of parts.
  Rule areas make DRC enforce this.
- **Ports:** one JST GH header per edge, each opening straight toward its wall
  slot. Their spots are data in `tilegeom.PORT_SPOTS` (found by a search
  over this board), so the case's slots and the board always agree;
  `place_ports.py` moves the parts to match.
  - **Cables:** E and W share a height; N and S share column 5. Partner
    headers' openings are 50 mm apart across the seam, so a 50 mm GH 6-pin
    cable runs straight from one to the other, in the 5 mm under the boards.
    The case leaves that whole run open from below: the cover is cut away
    from each header to its edge and both walls are open down to the floor.
    The cable passes under one key on the way, between or beside its switch
    pegs.
  - **Cable length:** "50 mm" should mean 50 mm between the two plugs'
    fronts. Some listings measure the wire alone (a little slack, fine) or
    the whole cable end to end (about 5 mm short). Check the listing's
    drawing.
  - **Pinout:** `VIN, GND, A, B, GND, VIN`. It's symmetric, so a reversed
    cable cannot short power, and a ground wire separates each data wire
    from VIN. The MCU's `TRPSWAP` bit fixes swapped data pins in firmware.
  - **Plugging in:** snap the tiles together, turn the keyboard over and
    plug the cable in from underneath. The covers stay on. Straight or
    reversed both work.
- **First flash:** 20 parts let a blank tile take its first program
  through whichever port leads to the hub: from the hub itself, or from
  the tile before it. `tile_circuit.py`, block "boot", has the reasoning
  and the numbers; `firmware/DESIGN.md`, "A blank tile's first program",
  what the programs do with them. None of it has been tried on a board.
  - **BOOT0** sits behind 330R on a 47 µF capacitor, which `+3V3` charges
    through a Schottky diode and 10k. A program holds the pin low, so its
    capacitor stays empty. A blank chip lets it charge, within two seconds.
    The hub then cuts the tiles' power for 0.3 s, the capacitor holds its
    charge, and the blank chip starts again in its factory bootloader.
  - **The tap:** the factory bootloader knows the W and S ports' UARTs but
    not N's and E's. Its third UART (USART1, PA9 and PA10, used for nothing
    else) is joined to both. PA10 hears each port's receive line through a
    diode. PA9 reaches each transmit line through 4.7k, but only one of
    the two at a time: the one of the port that spoke last.
  - **The steering:** two small gates in VSSOP-8. U4 (SN74LVC2G132, two
    NAND gates with Schmitt-trigger inputs, wired as a latch) remembers
    which of the two receive lines was low last. U5 (SN74LVC1G139, a
    decoder) passes PA9 on to that port's 4.7k and holds the other one
    high. So the bootloader's answer goes out of the port its caller is
    on, and the neighbour on the other port hears nothing. With them come
    a 100k pull-up for PA9, which floats on a blank chip, a 47k pull-up
    on each of the two receive lines, and a 100n capacitor for each gate.
  - **Pull resistors:** 100k up on the W and S receive lines and 100k down
    on the three mux selects, so the bootloader of a blank chip, which
    drives and pulls nothing, sees steady pins.
  - They stand south-east of the debug pads, except the W and S ports'
    pull-ups, each beside its line. The capacitor is the only 1206 on the
    board, the two gates its only parts with pins 0.5 mm apart besides the
    MCU.

## How it is routed

`route_board.py` works in stages, each a short function that names its
tracks' coordinates or searches for them:

| stage | what it adds |
|---|---|
| `lanes`, `lanes3` | Each sensor's output to its mux, on the back. A mux lies in the band between two key rows; the lanes run along the band, side by side, into its pins. The channel order was chosen so that none cross. Row 3's mux stands across its band, beside the MCU, and its lanes come round it. |
| `bus` | The three select lines and the five mux outputs, up the middle of the board on the front. |
| `supply` | `+3.3VA` as a ladder on the back, 0.5 mm wide: a spine down the west and east edges, four rungs between the key rows, a short drop to each sensor and mux. The outermost keys at the north and south edges, which no rung reaches, get theirs over the front. |
| `vin` | VIN between the four ports and to the TVS, 1 mm wide: west to east on the front, a stem down the middle to the S port. Two vias wherever it changes layer, because the current of every tile further on passes through. |
| `uarts` | Two data lines per port, through the 220R resistors. |
| `mcu` | `+3V3`, the crystal, reset, BOOT0, the debug pads, the pull-downs. Reset, PA9 and PA10 leave from under the MCU side by side, between its south-east corner pins. `+3V3` comes over the front; its branch to pin 1 goes round the west and south of the crystal and the capacitors beside the MCU, so that the plane between their ground vias and the MCU's stays whole. |
| `boot` | The first-flash parts, south-east of the debug pads. The E port's two lines, PA10 and PA9 reach the tap on the back, four abreast. They form a ring: the diodes, the receive lines' pull-ups and the latch stand inside it, PA9 goes round them in the west and south, the E port's transmit line in the north and east, and the two meet at the decoder. The N port's two lines and the supply of what stands inside the ring come over the front. BOOT0's capacitor node runs from the BOOT pad past a cover post, outside the post's tip. |
| `gnd` | A via to the front plane at every ground pad: 180 of them. Larger ones (0.8 mm) at the ports, the TVS and the regulators' capacitors. Two pads that no via fits at share a neighbour's, over a millimetre of track. The via of a sensor's supply capacitor goes where the plane leads to the sensor's own via within 8 mm, if such a place can be reached. |
| `ties` | 182 more vias between the two ground fills. The tracks cut the back's fill into pieces; each piece gets a via wherever it is more than 8 mm from its next one, if one fits. |

The power block keeps its hand routing, and the ports stand where
`place_ports.py` put them.

One weak spot, accepted: the ground pins of AM4 (row 3's mux) and of two
small parts beside it reach the plane over a 5 mm long, 0.25 mm wide track
to the via of one of the MCU's ground pins, because tracks wall the front in there. A 4051
draws microamps.

Another, accepted too: at HE23 and HE24 the ground of the supply capacitor
reaches the sensor's ground pin over 29 and 20 mm of plane, where the other
38 keys have 3 to 9 mm. VIN and a port's two lines run over the front on
either side of the capacitor's via, and on the back the pad is shut in by
the supply's drop and the sensor lines. The capacitor is still a millimetre
from the sensor's supply pin, and a Hall sensor draws a steady current.

## Pin map, for the firmware

`tile_circuit.py` is the truth (`SELECT_PINS`, `ADC_PINS`, `ADC_CHANNEL`,
`CHANNEL_OF_COL`, `UARTS`); this is a copy.

- **Keys:** column 0 is the west one, row 0 the south one. Key
  `HE(5 * column + row + 1)`.
- **Selects**, shared by the five muxes: S0 = PB0, S1 = PC5, S2 = PC4.
  S0 is the lowest bit.
- **Mux outputs:** one select value reads one key of every row.

  | row | mux | MCU pin | ADC1 channel |
  |---|---|---|---|
  | 0 | AM1 | PA4 | 4 |
  | 1 | AM2 | PA5 | 5 |
  | 2 | AM3 | PA6 | 6 |
  | 3 | AM4 | PB1 | 9 |
  | 4 | AM5 | PA7 | 7 |

- **Select value for each column:**

  | column | 0 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
  |---|---|---|---|---|---|---|---|---|
  | rows 0, 1, 2, 4 | 6 | 7 | 4 | 5 | 2 | 3 | 1 | 0 |
  | row 3 | 0 | 1 | 3 | 2 | 5 | 4 | 7 | 6 |

- **Ports** (TX, RX): W = USART2 (PA2, PA3), N = USART6 (PC6, PC7),
  E = UART8 (PC8, PC9), S = USART3 (PC10, PC11). The pins' IOMUX numbers
  are in the reference manual, chapter 6.
- **PA9, PA10** (USART1 TX, RX) belong to the factory bootloader and hang on
  the N and E ports' lines through the tap. The tile's program drives PA9
  high, as the 100k does while the pin floats: the decoder then holds both
  4.7k high, each of the two transmit lines has a pull-up of its own, and
  what the tile sends on one does not show on the other. PA10 it leaves
  alone (analog, no pull).
- **PF11** is BOOT0. A program drives it low from its first instructions and
  keeps it low. Once it has floated for a few tenths of a second, the next
  reset may start the factory bootloader.
- **Debug pads J1**, pad 1 to 6: +3V3, BOOT, SWCLK, NRST, SWDIO, GND. BOOT
  is BOOT0's capacitor, not the pin: 330R lies between them.

## Ordering from JLCPCB

```
../kpython.sh ../gen_fab.py tile
```

writes three files into `fab/`, from the board file and `tile_circuit.py`.
It only reads the board. It stops if the board and the circuit disagree
about a part, or if a copper pour in the file is not what KiCad would pour
now.

| file | what |
|---|---|
| `tile-gerbers.zip` | the nine layers and the two drill files, to upload for the board |
| `tile-bom.csv` | the parts list for assembly: one line per part number |
| `tile-cpl.csv` | the placement list: where each part sits and which way round |

The two lists are kept in git. The zip is not, because its files carry the
date: make it before ordering.

- **The board:** two copper layers, 1.6 mm, 161.72 × 129.62 mm. That is
  more than the 100 × 100 mm of JLCPCB's cheapest boards.
- **The files are plotted as JLCPCB's guide for KiCad asks:** Protel file
  names, tented vias, no silkscreen over open solder mask; holes in
  Excellon, millimetres, absolute coordinates, plated and unplated holes
  in two files.
- **Against JLCPCB's limits** for two layers and 1 oz copper, from their
  capabilities page on 2026-11-28:

  | | here | their limit |
  |---|---|---|
  | track / gap | 0.2 / 0.15 mm | 0.10 / 0.10 mm; 0.15 between pads |
  | via: hole in pad | 0.3 in 0.6 mm, 0.4 in 0.8 mm | 0.15 in 0.25 mm |
  | via hole to via hole | 0.45 mm | 0.2 mm |
  | via hole to peg hole | 0.59 mm | 0.45 mm, as between two pads' holes |
  | copper to the edge | 0.25 mm | 0.2 mm |
  | peg holes, unplated | 1.75 mm | 0.5 mm or more |
  | silkscreen | text 1.0 mm high, every line 0.15 mm | the same |

  Two of these are kept by the scripts. KiCad's library footprints draw
  their silkscreen outlines 0.12 mm wide, under the limit: `../silk.py`
  makes them 0.15 mm wherever a script puts a footprint on a board, and
  `gen_fab.py` stops at a board with a thinner line. For a via beside an
  unplated hole JLCPCB gives no figure, so the larger of the two for
  holes holds here: the router keeps a via's hole 0.5 mm from a peg
  hole, and `tile.kicad_dru` has KiCad's DRC ask the same.
- **Assembly side: bottom.** All 193 fitted parts are on the back. The 40
  switches go in from the front by hand and are in neither list. J1, the
  debug pads, is not fitted.
- **Rails, fiducials, tooling holes: the files have none.** JLCPCB adds
  what its machines need, and what that is depends on the kind of
  assembly (their capabilities pages, help pages and terms, read
  2026-11-29):
  - *Economic* takes parts on one side, as here, and needs no rails and
    no fiducials. They drill two or three tooling holes of their own,
    1.152 mm, unplated, near the corners: in bare board where there is
    room, through a copper pour where there is not. Both boards have
    room within 3 mm of their corners where a hole meets no part and no
    copper but the ground pour.
  - *Standard* needs 5 mm rails along two sides, with fiducials, and
    they add them to a file without. Then write into the order that the
    rails are to hang on drilled bridges (mouse bites), not on a scored
    line (V-cut). For a scored edge they want 0.4 mm between copper and
    edge and hold the edge to ±0.4 mm; a routed edge they hold to ±0.2
    mm. This board has 0.25 mm of bare edge, and its case leaves it 0.3
    mm on each side. What the bridges leave on the edge has to be filed
    flat before the board goes into its case. The boards come with the
    rails on unless taking them off is ordered too.

  JLCPCB's page of every part number here says "Economic and
  Standard" (2026-11-29), so the order page should offer both.
- **Part numbers:** every fitted part has its JLCPCB (LCSC) number and its
  maker's number in `tile_circuit.py`, most of them through the `STOCK`
  table in `../circuit.py`, and `gen_fab.py` stops at one that has not.
  The schematic carries them in its `LCSC` and `MPN` fields. Of the
  33 kinds, JLCPCB counted 18 as basic and 15 as extended on 2026-11-28,
  and charges a fee for each extended kind.
- **Which way round.** The placement list's angle is KiCad's plus a turn
  for each part number (`TURN` in `gen_fab.py`). JLCPCB counts a part's
  angle from the drawing of that part number in its own library (the
  JLCEDA/EasyEDA official library, <https://easyeda.com>), which often
  lies another way round than KiCad's footprint. `../jlc_fit.py` worked
  the turns out by laying that library's pads on the board's pads, and
  checks them again:

  ```
  python3 -I ../jlc_fit.py fetch /an/empty/folder
  ../kpython.sh ../jlc_fit.py check /an/empty/folder
  ```

  The server refuses after about fifteen downloads in a row; `fetch`
  waits and goes on. All pads land to 0.21 mm or better. Pads are matched by
  what they are, not by number: that library numbers the SMAJ20A's anode
  1, KiCad its cathode.
- **Look at JLCPCB's picture of the placed parts before paying.** The
  angles are worked out, and nothing has been through JLCPCB yet. Their
  order page shows the parts on the board, and with "Confirm Parts
  Placement" ticked they ask for approval of the placement before they
  build. Check:
  - the dot of U1, of the five multiplexers AM1–AM5, and of U2–U5 against
    the silkscreen's pin-1 marks;
  - the bar of D1 (the SMAJ20A) and of D2–D4 at the silkscreen's bar;
  - J2–J5: each header's mouth away from the board's middle (J2 east, J3
    north, J4 west, J5 south; the picture is of the back, so east is on
    its left), its two solder tabs on the two large pads;
  - one hall sensor: three legs on three pads.

  A table that many KiCad users keep for JLCPCB
  ([JLCKicadTools](https://github.com/matthewlai/JLCKicadTools/blob/master/jlc_kicad_tools/cpl_rotations_db.csv))
  agrees for U1, U2, U3, U4 and the multiplexers. It has the JST headers
  half a turn from here, and the hall sensors and U5 a quarter turn. The
  turns here come from today's drawing of the exact part number, and at
  the table's angle the headers' solder tabs would miss their pads; but it
  is JLCPCB's picture that settles it.

## Before ordering: not yet verified

- **The parts' angles and JLCPCB's picture of them:** see "Ordering from
  JLCPCB" above. Nobody at JLCPCB has seen these files yet.
- **Stock**, as JLCPCB showed it on 2026-12-10. Look again when ordering:
  - AT32F405RCT7 (`C47090415`): 122. One per tile, and one per hub.
  - MT9101ET (`C2977713`): 3192, which is 79 tiles' worth, sold in
    multiples of 26. The MT9102ET (`C5447698`) had 2905 on 2026-11-28
    and none twelve days later: see "The sensor" above.
  - AP63200WU-7 (`C2071868`): 1614. The AP63201WU-7 (`C2071044`) had
    none: see "Power" above.
  - BAT54WS (`C699104`): 3444. Another make has to be a small-signal
    Schottky in SOD-323 too, not a power one.
  - The JST headers are the genuine SM06B-GHS-TB (`C133065`), 43111 in
    stock.
- **Capacitors:** every value carries its voltage rating (`10u/50V`). Keep
  it when a part has to be swapped for another.
- **Input voltage:** keep VIN at or below 19–20 V. The SMAJ20A starts
  conducting just above 20 V, which is fine for 12 V and 15 V supplies.
- **At 5 V:** the buck still regulates, from 3.8 V up at the tile's own
  port (the AP63200's least input; its output is 3.72 V). So 5 V is the
  hub's fallback and the bench's first voltage, not what a large keyboard
  runs on. A tile takes about 0.25 A there, the hub holds the tiles to
  what the source says it has (one tile on a plain USB port, five at the
  most on a port with 1.5 A), and each cable takes a few hundredths of a
  volt for every tile fed through it. Six tiles in a line lose about
  0.4 V from the hub to the last one if every contact is at its limit of
  30 mΩ, the boards' own copper not counted, so the hub's socket has to
  keep about 4.3 V under the load. The hub takes a source for gone below
  4.0 V and gives up on one that keeps going; between the two a far tile
  may restart while the hub sees nothing wrong. None of this is measured
  (`BRINGUP.md`, step 5).
- **Current through a port:** each GH contact is rated 1 A with 26 AWG wire
  (less with the thinner wire most ready-made cables use), so a port carries
  up to 2 A of VIN to every tile beyond it. The hub's eFuse cuts in at
  1.67 A, at most 1.87 A. Use a 15 V supply: 400 keys then need about
  0.85 A.
  - The 2 A count on both contacts. A cable with one of its two `VIN`
    wires open, or one ground, works all the same, with everything
    through one contact, and the hub cannot tell. Check each cable with
    a meter before its first use (`BRINGUP.md`, step 2).
  - Plug cables with the tiles' power off: `power off` on the hub's
    console, or the hub unplugged. A tile's 10 µF on a live cable fills
    from its neighbours' capacitors at once, past the hub's eFuse and
    its slow ramp. The TVS takes the overshoot; the contacts take the
    current.
- **Not added (by choice for v1):**
  - ESD clamps on the port data lines.
  - Anything between `VIN` and a data pin but the 220 Ω. The pins stand
    6 V. A cable that is straight through or reversed end for end cannot
    put `VIN` on one, and the ready-made ones are one or the other; a
    cable with its wires in another order can, at 15 V, and the hub's
    eFuse would see nothing in it.
  - A reverse-polarity guard on VIN.
  - The symmetric pinout already makes a reversed cable harmless. Only a
    miswired supply could reverse the polarity, and then the SMAJ20A would
    short it: a bench supply straight into a tile should have its current
    limit set.
- **Firmware notes:**
  - Call `reduce_power_consumption()`, since the unused USB PHY otherwise
    draws 3 mA. Pin 33 now has the 12k it needs for that.
  - PA11 and PA12 have 10k pull-downs: erratum ES0011 1.5.2 (a pull-up
    inside, cured by 200k or less), and 10k because the datasheet allows
    these two pins 15 uA of leakage, which 100k would turn into 1.5 V.
  - Enable pull-ups on the UART receive pins, since they float with no cable
    plugged in. Put unused GPIOs in analog mode.
  - The factory bootloader listens on USART2 (the W port), USART3 (the S
    port), USART1 (PA9/PA10, tapped onto the N and E ports) and USB
    (PA11/PA12, pulled down here): datasheet table 5. It takes its rate
    from the first byte it hears and keeps to that interface until the next
    reset, so nothing but the programmer may speak to a tile whose
    bootloader is waiting.
  - Hold PF11 (BOOT0) low, drive PA9 high and leave PA10 alone: see the pin
    map. The firmware does all three.
- **First flash, untested.** The values come from datasheet numbers
  (datasheet table 36 and its notes on pin 60; the bootloader's manual
  PM0007, which is older than this chip). The first tile took its
  program this way on 2026-12-19, in the first round and with these
  times (`BRINGUP.md`, "What the boards have shown"). That is one board
  with no scope on it, so the margins below are as unknown as before.
  What a first board has to show:
  - **The capacitor keeps its charge with the power off.** BOOT0 is a 5 V
    tolerant pin, which should not conduct into a dead supply rail. If it
    does, the capacitor empties within the 0.3 s and the chip starts the
    blank flash again. The bridge on the debug pads still works then.
  - **The times:** two seconds to charge (the hub waits 2.5 s), 0.3 s
    without power (`power cycle <ms>` on the hub's console takes another
    time). A 47 µF 1206 loses part of its value at 3 V; half of it is
    allowed for.
  - **Whether 0.3 s is a reset.** The tile's 3.3 V has to fall far enough
    in that time for the chip to start anew, with the buck converter's
    input capacitors behind it.
  - **A blank chip's other pins.** Its bootloader also listens on SPI, I2C
    and CAN. The SPI pins are the mux outputs, held steady by the select
    pull-downs as long as no key moves, so press no key during a first
    flash. The I2C and CAN pins are not connected and float.
  - **Once in the factory bootloader, a chip stays there** through resets
    and short power cuts: nothing empties the capacitor. That goes for a
    blank chip and for one that a program sent there. It leaves when the
    flashing ends with a jump into our bootloader, which empties the
    capacitor and restarts the chip, or when the capacitor has run empty
    with the power off: about 15 s if the pin's pull-down works without a
    supply, longer if not. A bridge from the BOOT pad to GND empties it at
    once.
  - **The tap answers on one port.** A chip in its factory bootloader
    that is called through its N port has to answer there and keep its E
    port's transmit line high, and the other way round. With a scope on
    both lines: the line of the port that was not called stays at 3.3 V
    through a whole flashing. (If it did not, a blank neighbour behind a
    cable that crosses the two data wires would take the answer for its
    own first byte.) The latch falls either way when the power comes;
    that is expected, and the caller's first byte sets it.
  - **Two callers at once.** PA10 hears both ports as one line. A tile
    that is being flashed through one of the two must hear nothing on the
    other: the flashing script has one tile at a time call a blank
    neighbour, and while it runs a tile's program says nothing on a port
    that it was not told to call on (`firmware/DESIGN.md`, "Which way
    round the cable is").
  - **With a debugger:** a chip held in reset or halted before it pulls
    PF11 low lets the capacitor charge. Bridge the BOOT pad to GND (J1 pad
    2 to pad 6) while debugging.
- **Flashing without a probe.**
  - **Through the cables, nothing bridged:** what the first-flash parts are
    for. `firmware/tools/flash_tile.py --blank`, once for a keyboard of new
    tiles: the hub cuts the tiles' power, the tile on the hub's cable gets
    `tile_factory.bin`, and every tile that has a program copies it into
    the blank tiles beside it. Tested in the simulator only, with a
    bootloader written from the manual.
  - **By hand:** bridge J1 pad 1 (3V3) to pad 2 (BOOT), its neighbour,
    while the tile powers up, and the factory bootloader waits on all four
    ports. Take the bridge away again, and the hub sends the firmware down
    the cable (`firmware/tools/flash_tile.py --rom`, for the tile on the
    hub's cable; tested as above).
  - Only a tile's first flash goes this way. What it gets then includes our
    own bootloader, and from there on new firmware comes through the hub to
    every tile, wherever among the tiles it is and whichever port leads to
    the hub (`firmware/tools/update.py`, tested in the simulator only).
