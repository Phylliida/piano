# Hub PCB

The hub hangs on a tile's east edge and plugs into that tile's E port. It
has two USB-C sockets:

- **USB**, to the computer: USB MIDI and a serial console, and the hub's own
  3.3 V.
- **PWR**, from a USB-C charger: the hub asks it for 15 V, for keyboards too
  big for the computer's port to feed.

Like the tile, it is made by scripts, not drawn by hand, and it is fully
routed: KiCad's DRC reports 0 errors and 0 unrouted connections. **No person
has reviewed it. The first boards were ordered from JLCPCB on 2026-12-10,
and the first one has been on the bench since 2026-12-17:
[`../BRINGUP.md`](../BRINGUP.md), "What the boards have shown", keeps what
it has done there.**

| file | made by | what |
|---|---|---|
| `../hub_circuit.py` | you | every part and connection, as data |
| `../hubgeom.py` | you | every position the board and the printed case share |
| `hub.kicad_sym`, `hub.pretty/` | `gen_hub_lib.py` | the MCU, eFuse, PD chip and regulator symbols, the eFuse's footprint, and the PD chip's: KiCad's, with its pin-1 arrow moved |
| `hub.kicad_sch` | `gen_hub_sch.py` | the schematic |
| `hub.kicad_pcb`, `hub.kicad_pro` | `gen_hub_pcb.py`, then `route_hub.py` | every part placed, the outline, the ground pours, track widths per net (`gen_hub_pcb.py`); every track and via (`route_hub.py`) |
| `../route_hub.py`, `../pcbroute.py` | you | the routing as a script, and the small router it uses |
| `hub.kicad_dru` | you | one rule that KiCad's DRC does not have of itself: a via's hole stays 0.5 mm from an unplated hole |
| `fab/hub-bom.csv`, `fab/hub-cpl.csv`, `fab/hub-gerbers.zip` | `gen_fab.py` | what JLCPCB needs to make the board and fit its parts: see "Ordering from JLCPCB" |
| `../gen_hub_case.py` | you | the printed case; see the [main README](../README.md) |

Unlike the tile's board, this one can be made again from nothing:

```
./kpython.sh gen_hub_lib.py && ./kpython.sh gen_hub_sch.py     # after a change to hub_circuit.py
REGEN_ROUTED_BOARD=1 ./kpython.sh gen_hub_pcb.py               # place every part: this throws the copper away
./kpython.sh route_hub.py                                      # draw the copper again, about 2 minutes
python3 hubgeom.py && python3 gen_hub_case.py                  # the case, after a change to hubgeom.py
```

Run them from the repository's root. Without `REGEN_ROUTED_BOARD=1` the
placement script refuses to touch a routed board, and `route_hub.py` refuses
a board that already has tracks. A change made by hand in `hub.kicad_sch`
or `hub.kicad_pcb` is lost the next time its script runs. `route_hub.py`
names pins and coordinates, so a moved part or a new one means adapting the
stage that routes it. It takes the parts in the order of their references,
not of the ids KiCad gives them, so a board that is placed again is drawn
the same again, track for track.

## What each run proves

- **Schematic:** KiCad exports its own netlist of the generated file, and it
  must equal `hub_circuit.nets()` net for net (57 nets). Any ERC error stops
  the run. Reruns keep every symbol's UUID, so the board stays linked to its
  schematic.
- **Pins:** every IC connection names the pin it expects
  (`(u.ref, 5, "IN")`), and generation stops if the symbol disagrees.
- **Placement:** every part has a place and the nets the circuit gives it;
  no courtyards overlap; nothing stands where a cover post presses, where
  the cable lies, or on the legs of the lights and buttons on the other
  side; and each chip reads back the way round it was meant to be.
- **Routing:** `route_hub.py` checks every track and via against the net
  classes' clearances as it adds them, then runs DRC with schematic parity
  and the rule of `hub.kicad_dru` in a fresh process. Result: 0 errors, 0
  parity issues, 0 unrouted connections, and 11 silkscreen warnings: 7
  for the sockets' outlines, which reach past the board's edge as the
  sockets do, and 4 for the reference texts of Y1 and U3 in tight spots.
- **Case:** `gen_hub_case.py` proves on the solids that a board of this
  outline, with the sockets and the cable header where `hubgeom.py` puts
  them, fits the printed case. The placement script takes those places from
  the same file.

What none of this proves: that the circuit is right. The symbols and the
eFuse's footprint were drawn from the datasheets named in `hub_circuit.py`
and `gen_hub_lib.py`, and nobody has checked them a second time. The tile's
board had such a review; this one has not.

## The board

39.3 x 78.0 mm, 2 layers, 1.6 mm. 79 parts, two of them pads that stay
empty (SWD and a spare serial port).

- **Back:** every part but four. North, the two sockets, opening north
  through the case's wall: under USB its protection, the 3.3 V regulator
  and its eFuse; under PWR the PD chip and its eFuse. Across the middle the
  cable channel, bare, with the tile port at its east end. South of it the
  MCU, its crystal and the ADC's dividers. At the south end the debug pads.
- **Front (the plate side):** two 3 mm LEDs (STATUS, POWER) and two push
  buttons (USER, BOOT), through-hole, in a row near the south end. They
  reach through holes in the case's plate. BOOT ends flush with the plate,
  so only a pen tip presses it; USER stands 2 mm proud.
- **Rule areas on the back:** an octagon where each of the case's four
  cover posts presses, and a strip where the cable lies. DRC keeps parts
  off them.
- **Silkscreen:** each socket's name, `USB` or `PWR`, on both sides, for a
  board out of its case: the two sockets look alike and are not. On the
  front it stands over the socket, between the legs of its shell. On the
  back it runs up the socket's flank, on the side of the other socket,
  clear of the cover's post between them. The case's plate carries the
  same two names. The PD chip's pin-1 arrow stands beyond the end of its
  pin row and points along it: beside pad 1, where KiCad's footprint has
  it, a capacitor's pad cut into it.

### Power

Two inputs, one output: `VIN`, the tiles' supply, on the cable.

- Each input reaches `VIN` through its own eFuse (TPS259470A), which
  switches it, ramps it up slowly, limits its current and reports that
  current to the ADC.
  - PWR: 1.67 A, between 1.45 and 1.87 A with the eFuse's tolerance. A
    tile port brings `VIN` in on two contacts rated 1 A each, and the
    limit stays under their 2 A at its highest. At 15 V that is 22 W at
    the least, and ten tiles take 12 to 13 W. Cut off above 17.8 V, so a
    charger that offers only 20 V cannot overrun the tiles' 20 V limit.
  - USB: 0.5 A, what any USB port may be asked for; 1.43 A while the
    socket's CC pins say the port offers 1.5 A or more (the firmware pulls
    `ILIM_HI` low). With the tolerance: 0.425 to 0.575 A, and about 1.25
    to 1.6 A. The hub's own 40 mA or so come on top. These are the levels
    at which the eFuse cuts in, not what the tiles may draw: the firmware
    holds them to what the port offers less the hub's own share, by the
    current the eFuse reports. A port that says nothing carries one tile.
    The CC pins reach the ADC through 10 k and nothing else. A port that
    speaks PD sends its messages on one of them, so the firmware believes
    only what the pins have said for 12 ms.
- Each eFuse blocks reverse current, so the two inputs can never feed each
  other, whatever the firmware does. The firmware uses this when one input
  takes over from the other: both eFuses are on for 20 ms, the higher
  input feeds the tiles, and they never see the power go. It does so only
  while the input that hands over may still feed them: not a computer
  gone to sleep, and not a charger whose number no longer stands.
- Both eFuses' enables are pulled low: the tiles stay off until the
  firmware switches one on.
- The MCU runs from the computer's USB only, through a TPS70933 (U2). With
  a charger alone the hub is off, and so are the tiles.
- A plug going in makes the cable's inductance ring with the capacitors on
  `VBUS`, up to twice 5 V if nothing damps it. Nothing on `VBUS` holds that
  under 6.0 V, which is all the tile's regulator, a TLV75733, stands at its
  input: U3 conducts from 6 V at the earliest. So the hub's regulator is
  one that takes 30 V. Its enable pin stands only 6.5 V and is left open,
  as its datasheet has it: the chip pulls the pin up by itself. It also
  lets nothing flow back from `+3V3` when `VBUS` falls first.
- Between `VBUS` and the regulator stand 4.7 Ω (R37) and 2.2 µF (C10); the
  regulator's input is on the net between the two, `V_LDO`. The two damp
  the ringing. At the hub's 40 mA the resistor costs 0.2 V and the
  regulator 0.3 V (0.65 V at the most, at 50 mA): of the 4.4 V a loaded
  USB port may sag to, 4.2 V reach the regulator, 0.9 V above its output.
  The host eFuse and the divider for `VBUS_SENSE` are on `VBUS` itself.
- The PD chip (CH224A) asks for 15 V by its `CFG1` resistor (56k) as soon
  as a charger is there. The firmware reads over I2C what was agreed and
  can ask for less.
- A supply that gives 5 V and no more: the firmware asks for 15, 12 and
  9 V in turn and then looks at what is there. A tile's 1.2 W is about
  0.25 A at 5 V, so the path's limit would carry five or six tiles, and
  such a supply may have far less than that to give. It may even be a
  computer's port, on a cable with the same plug at both ends. PWR's CC
  pins go to the CH224A alone, which reports a current only for a charger
  that speaks PD, so the hub cannot ask. So the firmware does not use a
  supply that says nothing, and the computer's port goes on feeding the
  tiles, until the `plain` setting says what such a supply may be asked
  for: in mA at 5 V, up to 5000 (`set plain 1000`). It also gives up on
  any supply that goes away under the tiles three times.
- The same goes for a supply that raises its voltage and gives no number.
  The CH224A's D+ and D− are on the PWR socket's, so it can talk a charger
  that speaks no PD into 9 V or more, and has no current to report then.
  `plain` stands for the same watts there: 3000 is 1 A at 15 V.
- A charger that speaks PD says what it has, and the firmware holds the
  tiles to the current it offers at the voltage it gives, from the moment
  they are switched on. A number belongs to one voltage. It is taken back
  when the voltage goes somewhere else, when the chip's PG goes, when the
  chip says there is none, and half a second after the chip last
  answered; the tiles are off the charger from that moment, and the
  computer's port takes over if it has what they draw. Too many tiles end
  as `locked` on the console (`power` says why), not in damage, and not in
  a charger or a port that is asked for more than it said it has.
  (`../firmware/DESIGN.md`, "A charger's number", has the rules and what
  they cost.)
- A SMAJ20A (D1) on `V_PD`, as on the tiles' `VIN`: it clamps the ringing
  when a charger is plugged in.
  - How far that goes: it stands off 20 V, so a supply that gives a steady
    20 V does it no harm while U5 keeps that from the tiles. It begins to
    conduct between 22.2 and 24.5 V, and may reach 32.4 V at the 12.3 A it
    is rated for. U5's input stands 28 V and the CH224A's 32 V. So D1
    keeps both inside their ratings up to a surge of about 5 A, and not at
    the most it can carry.
  - What the socket should see is far less. A USB-C charger switches its
    5 V on only once the plug is in, and USB PD raises a voltage no faster
    than 30 mV/µs. The one live plug-in left is a 5 V supply on a cable
    with a USB-A plug, which can ring to 10 V. A supply that has 15 or
    20 V on a USB-C plug from the start is not what PWR is for.
  - The surge that is the hub's own comes when U5 cuts off a short on
    the tiles' side. For the half microsecond that takes, the short draws
    on the capacitors at U5's input. (Half a microsecond is TI's typical
    figure, with no upper limit, and for a current above three times the
    limit. The fast cut-off begins at twice the limit; for what lies
    between, the datasheet gives no time.) Afterwards the charger's
    cable fills them again, and its inductance carries `V_PD` past the
    charger's voltage, the further the emptier they were.
  - So C15, at U5's input, is 4.7 µF in a 1206 (X7R, 50 V) and lies
    with one end on the wide track from D1 to U5. With the CH224A's 1 µF
    that is 5.7 µF on the socket; USB allows a device 10 µF there before
    a contract. A rough model (U5 as a switch that opens 500 ns after
    3.36 A, an ideal 15 V behind 0.3 to 3 µH of cable, a D1 that begins
    at 24.5 V, a C15 that keeps two thirds of its value at 15 V) ends
    between 19 and 20.5 V, and at 22.5 V if C15 keeps under half. With
    the 1 µF 0603 that stood there at first it ended between 24 and
    27.5 V. A U5 that takes twice as long more than doubles the swing:
    26.5 to 29.5 V, and up to 34 V with the poorer C15. Every number in
    the model but the datasheets' is a guess, what C15 keeps at 15 V
    among them: its maker's datasheet has no curve for that. So C15
    makes the swing smaller and proves nothing: D1 alone does not hold
    `V_PD` under U5's 28 V. Only a scope can say what it really is, and
    the nearest it gets is the two resistors beside U5, 4 mm of track
    from the pin.
  - A part that begins lower than D1 would narrow the gap further and
    end the steady 20 V: an SMAJ16A, on the same pads, begins between
    17.8 and 19.7 V and reaches 26 V at 15.4 A. D1 stays as it is until
    the scope says otherwise. Not measured (`../BRINGUP.md`: plugging in,
    in step 7 of section 1; the short, in section 5).
- An SS34 Schottky diode (D2) from ground to `VIN`, which is both eFuses'
  output. When an eFuse cuts off a short, the cables' inductance pulls its
  output below ground, and the TPS25947 allows only −0.3 V there (−0.8 V
  for a microsecond); TI's datasheet asks for a Schottky diode at the
  output for this (section 8.3.1). The SS34 holds 0.55 V at 3 A. The tiles
  each carry their own SMAJ20A on `VIN` for surges the other way.
  - Upward, then, `VIN` has no clamp on this board, and a tile's begins at
    22.2 V. An eFuse's output may stand 21 V above its input and 28 V at
    the most. For U6 that is 26 V while the computer is plugged in. With
    the computer pulled out while the charger feeds the tiles it is 21 V,
    for the milliseconds until the hub's chip has lost its supply and the
    tiles have emptied `VIN`: 15 V then leaves 6 V for ringing, and the
    17.8 V at which U5 cuts off leaves 3 V.
  - Power put on the cable from outside while the hub's computer is
    unplugged is not what the tile port is for.

What the firmware does with all this is in
[`../firmware/DESIGN.md`](../firmware/DESIGN.md), "Power".

### The tile port

The same JST GH header, pinout and 220R series resistors as a tile's own
ports ([`../pcb/README.md`](../pcb/README.md)), so the hub looks like one
more tile to the cable. The header's opening is 50 mm from the opening of
the tile's E header when the hub hangs on that tile: the same 50 mm cable.

## How it is routed

`route_hub.py` works in stages. The first eight name their tracks'
coordinates; `signals` searches for its own.

| stage | what it adds |
|---|---|
| `fine` | The eFuses: 0.2 mm tracks out of their side pins and short necks out of their power strips, which stand 0.2 mm from their neighbours. |
| `usb` | The USB socket: the CC resistors, and the data pair through its protection and down to the MCU. |
| `pd` | The charger's socket and the PD chip under it. |
| `power` | VBUS, V_PD and VIN, up to 1 mm wide, on the back: from the sockets to the eFuses, and VIN along the cable channel's north edge to the tile port. The regulator behind its resistor and capacitor, the first piece of the tap for VBUS's divider past it, and the 3.3 V trunk. |
| `mcu` | The MCU's supply and ground pins and their capacitors. |
| `near` | What joins neighbours: the LEDs, the buttons, the crystal, the three dividers beside the MCU, the two lines to the tile port, the four resistors that hold the ROM's other receive pins. |
| `escapes` | A short track and a via at each pad that the back's copper shuts in, for the long runs to start and end on. |
| `gnd` | A via to the front's pour at every ground pad. The PD chip's ground is the pad under it: its two vias stand beside that pad, under the mask, each on a short neck, and none in it. |
| `signals` | The 23 nets left, searched net by net, the short ones first, on whichever side has room. After each net the ground is looked at as KiCad fills it: it must still be one piece, and its pads near their chips' (below). What a net spoils is mended by vias between the pours and by short ground tracks, or the net is laid again round them. A net that finds no way makes room by taking one neighbour out and laying both again. Under two minutes. |
| `ties` | Vias between the two pours where the tracks cut either into pieces, a way through to any piece of ground still on its own, and the list of the ground pads that are still a long way from their chips'. |

The result: 1.07 m of track on the back, 0.77 m on the front, 208 vias, 107
of them ground.

Weak spots, accepted for now:

- **The front is not an unbroken ground plane.** The back is full round the
  chips, so the searched runs go over the front wherever they have to cross
  something. Round the MCU they cut the front's pour into one large part
  and a few small ones, which `ties` joins through the back's.

  What `signals` keeps instead is the way through the ground, over both
  pours and the vias between them, from every ground pad to the ground pin
  of the chip it belongs to, and between a chip's own ground pins: no more
  than twice the straight line and 6 mm where that can be had. `ties`
  prints the pairs that are farther on every run. On this board six of 67
  are, by 1.5 mm at most: C7 to U1's pin 12, two of J3's ground pins (A12,
  B1) to U4, R11 and R16 to U5, and U6's pin 2 to its pin 8. All but R11's
  were so before any signal was drawn.
- **The searched runs are valid, not tidy.** They keep every clearance and
  DRC passes, but they wander. Eleven other settings of the search (a
  dearer front, other via costs) did no better. A tidier board needs
  explicit routes for the long runs, or a different placement.
- **The USB data pair is not impedance controlled:** two 0.2 mm tracks, 44
  and 47 mm long, one of them with a 4 mm hop over the front, because the
  socket's pads are laid out so that one cannot stay on the back. This is
  full-speed USB (12 Mbit/s), where runs this short are usual practice; it
  has not been measured.

Two places differ from the first placement, both so that ground pads get
their vias: the tile port's two series resistors stand 1.1 mm further east
(`LINK_R_X`), and the three divider rows are 2.2 mm apart instead of 1.5.

## Pin map, for the firmware

`hub_circuit.py` is the truth (`PINS` and the constants under it);
`../firmware/hub/board.h` and this table are copies.

| net | pin | what |
|---|---|---|
| `USB_DM`, `USB_DP` | 44 PA11, 45 PA12 | OTGFS1, also the ROM bootloader's USB DFU |
| `LINK_TX`, `LINK_RX` | 16 PA2, 17 PA3 | USART2, the cable to the tile: wire A and wire B, each through 220R. 33k to 3.3 V on `LINK_RX` |
| `AUX_TX`, `AUX_RX` | 51 PC10, 52 PC11 | USART3, on the AUX pads (not fitted); a ROM bootloader UART. 100k to 3.3 V on `AUX_RX` |
| `PD_SCL`, `PD_SDA` | 58 PB6, 59 PB7 | I2C1 to the CH224A, through 1k; the chip pulls them up itself |
| `PD_PG` | 57 PB5 | low = the charger agreed. Open drain, 100k to 3.3 V |
| `EN_PD`, `EN_HOST` | 30 PB12, 32 PB13 | high = eFuse on. 100k to ground each |
| `ILIM_HI` | 28 PB2 | open drain: low = 1.43 A from USB, open = 0.5 A |
| `FLT_PD`, `FLT_HOST` | 61 PB8, 62 PB9 | low = fault. Open drain, 100k to 3.3 V each |
| `VIN_SENSE` | 8 PC0, ADC1 channel 10 | VIN through 100k / 15k, 100n |
| `VPD_SENSE` | 9 PC1, channel 11 | V_PD through 100k / 15k, 100n |
| `VBUS_SENSE` | 10 PC2, channel 12 | VBUS through 100k / 100k, 100n |
| `IMON_PD` | 11 PC3, channel 13 | the PD eFuse's ILM pin, through 10k |
| `IMON_HOST` | 14 PA0, channel 0 | the USB eFuse's ILM pin, through 10k |
| `CC1_SENSE`, `CC2_SENSE` | 15 PA1, 20 PA4, channels 1 and 4 | the USB socket's CC pins, through 10k |
| `LED_STATUS`, `LED_POWER` | 37 PC6, 38 PC7 | high = lit, through 470R |
| `BTN_USER` | 2 PC13 | low = pressed. 10k to 3.3 V |
| `SWDIO`, `SWCLK` | 46 PA13, 49 PA14 | the debug pads |
| `BOOT0` | 60 PF11 | 3.3k to ground; the BOOT button to 3.3 V |
| `ROM_RX`, `ROM_SCK` | 43 PA10, 21 PA5 | not the firmware's: 100k to 3.3 V and 100k to ground, for the ROM bootloader (below) |

- **Current:** an eFuse's ILM pin gives 182 µA per amp into its resistor:
  2k on the PD path (limit 3334 / R = 1.67 A), 6.65k on the USB path
  (0.50 A), with 3.6k beside it while `ILIM_HI` is low (1.43 A).
- **Debug pads J1**, pad 1 to 6, as on a tile: +3V3, BOOT0, SWCLK, NRST,
  SWDIO, GND. **AUX pads J5**, pad 1 to 3: GND, AUX_TX, AUX_RX.
- **Crystal:** 12 MHz, as on a tile.
- **The ROM bootloader's other listeners.** With BOOT held, the ROM
  listens on more than the USB socket: on USART1 (PA10), USART2 (PA3,
  `LINK_RX`) and USART3 (PC11, `AUX_RX`) and on SPI1 (clock PA5) among
  others, and answers from then on over the first that shows it a signal.
  Artery asks for a receive pin that nothing drives to be held at a level,
  since noise on an open pin can pass for a start bit, and then the hub
  would not answer the computer. So each has a resistor (R33 to R36): 100k
  to 3.3 V on PA10 and `AUX_RX`, 33k to 3.3 V on `LINK_RX`, 100k to ground
  on PA5. `LINK_RX` gets the lower one because a cable hangs on it, and no
  lower because a tile's own ROM answers through 5.1k (its tap's 4.7k and
  two 220R): against 33k that low is 0.45 V, and the pin takes anything
  under 1.0 V for a low. The firmware leaves PA10 and PA5 alone.

## Ordering from JLCPCB

```
./kpython.sh gen_fab.py hub
```

from the repository's root writes `fab/hub-gerbers.zip`, `fab/hub-bom.csv`
(the parts list) and `fab/hub-cpl.csv` (the placement list). How the files
are made, how each part's angle was worked out and how `jlc_fit.py` checks
it is in [the tile's README](../pcb/README.md), "Ordering from JLCPCB". What
differs here:

- **The board:** two copper layers, 1.6 mm, 39.40 × 78.12 mm.
- **Against JLCPCB's limits:** tracks, gaps, vias, the edge and the
  silkscreen's lines as on the tile, and no via within 2 mm of an unplated
  hole. The USB-C sockets' shell legs stand in plated slots 0.6 mm wide
  and 1.2 or 1.7 mm long (their limit: 0.5 mm wide, twice as long as wide)
  with 0.2 mm of copper around them (0.18 mm at least, 0.25 mm
  recommended); the sockets' two locating holes are 0.65 mm, unplated (0.5
  mm or more).
  The LEDs' and buttons' holes have 0.45 mm of copper around them.
- **Parts on both sides.** 73 of the 77 fitted parts are surface-mount, on
  the back. The two LEDs (D3, D4) and the two buttons (SW1, SW2) are
  through-hole and go in from the front. Both lists hold them. To solder
  the four by hand, leave them out when JLCPCB shows the parts list. J1
  (the debug pads) and J5 (AUX) are not fitted.
- **Rails, fiducials, tooling holes: the files have none**, as on the
  tile, whose README says what JLCPCB adds by itself for each kind of
  assembly. Here:
  - *Economic* takes parts on one side only. Without the four
    through-hole parts, soldered by hand, this board is one-sided.
  - *Standard* takes single boards from 70 × 70 mm, so this one gets
    rails in any case. They belong on the long sides, W and E: the two
    USB-C sockets stand 0.25 mm over the north edge. On drilled
    bridges, not on a scored line, for the tile's reasons and one
    more: eight parts have pads within 1 mm of an edge, R15's, on the
    charger's voltage, under 0.5 mm from the east one.

  JLCPCB's page of every part number here says "Economic and
  Standard" (2026-11-29; the regulator's on 2026-12-08).
- **Part numbers:** in `hub_circuit.py`, as for the tile. Of the 41 kinds,
  JLCPCB counted 22 as basic, 2 as preferred and 17 as extended (looked up
  on 2026-11-28; the 33k resistor, the SS34 and the 4.7 Ω resistor, all
  basic, a day later; the regulator, extended as the one it replaced, and
  C15's 4.7 µF, basic, on 2026-12-08).
  - The LEDs are yellow-green, 2.0 V: Everlight 204-10SYGD/S530-E3
    (`C85161`). Blue and white ones need about 3 V, too much for a 3.3 V
    pin through 470R.
  - BOOT is a K2-1102DP-C4SW-04 (`C110153`), 5 mm tall; USER a
    K2-1102DP-G3SW-04 (`C136682`), 7 mm tall. The footprint's name says
    7.3 mm; the pads are the same.
- **Look at JLCPCB's picture of the placed parts before paying**, as for the
  tile. Here:
  - the dot of U1–U4, and of the two eFuses U5 and U6, against the
    silkscreen's pin-1 marks (U4's arrow is south of its pin 1, pointing
    north along the row);
  - the bar of D1 (SMAJ20A) and of D2 (SS34) at the silkscreen's bar;
  - D3 and D4: the flat of the LED's rim, its cathode, at the square pad;
  - J2 and J3: the USB-C sockets' mouths at the board's north edge, the
    four legs of each shell in their slots;
  - J4: its mouth to the west, into the cable channel, its two solder
    tabs on the two large pads.

  The table of KiCad users named in the tile's README agrees for U1–U4,
  and has the USB-C sockets and the JST header half a turn from here.
  At that angle neither would meet its pads.
- **The CH224A's pads:** KiCad's SSOP-10 pads sit 0.36 mm nearer the
  chip's middle than the ones in JLCPCB's drawing. Both hold the legs.
  The pad under the chip, its ground, gets paste through one opening of
  1.69 × 2.66 mm, KiCad's. No via stands in that pad, so none can draw the
  solder away from under the chip, and the order needs no filled or capped
  vias. The pad's two vias are 0.19 mm north of it, under the mask, with
  their holes 0.34 mm from the pad's edge.

## Before ordering: not yet verified

- **A review by a person.** Start with the two symbols and the footprint
  drawn here: the TPS259470A (pins and the RPW0010A land pattern) and the
  CH224A, against their datasheets. Then the USB-C sockets' pad order, the
  LEDs' polarity, and the two buttons' heights against the case's plate.
- **The parts' angles and JLCPCB's picture of them:** see "Ordering from
  JLCPCB" above. Nobody at JLCPCB has seen these files yet.
- **Stock**, as JLCPCB showed it on 2026-11-28. Look again when ordering:
  AT32F405RCT7 (`C47090415`) 158, CH224A (`C42459160`) 1822,
  TPS259470ARPWR (`C3662799`) 3572.
- **Capacitors:** every value carries its voltage rating (`1u/50V`). Keep
  it when a part has to be swapped for another.
- **Next to nothing has run on hardware.** The firmware for this board
  passes its tests on a PC
  ([`../firmware/README.md`](../firmware/README.md)). One board has been
  plugged in (from 2026-12-17, the USB socket alone, no tiles, the four
  through-hole parts not soldered in): the ROM bootloader was there as a
  USB DFU device, took the first program and started it, and the program
  answers on its console. On that board this much is seen to work: 3.3 V
  from the computer's 5 V (U2), USB on PA11/PA12, the 12 MHz crystal
  (without it the program waits and shows no port), and by the hub's own
  readings the 5 V path to the tile port through its eFuse, the three
  dividers and the CC pins of the USB socket. No meter has confirmed a
  reading. The charger's side and the tile port's data lines are
  untried. [`../BRINGUP.md`](../BRINGUP.md), "What the boards have
  shown", keeps the list.
- **A blank tile's first program** comes through the hub too, wherever the
  hub hangs: `firmware/tools/flash_tile.py --blank`, once for a whole
  keyboard of new tiles. What it takes is on the tile's board (a capacitor
  on BOOT0, and the ROM bootloader brought to all four ports:
  [`../pcb/README.md`](../pcb/README.md)) and in the programs. This board
  needed no change: the hub cuts the tiles' power for 300 ms with the
  eFuses it has (`power cycle` on the console) and passes the ROM
  bootloader's bytes through its cable (`bridge`). All of it has run in
  the simulator only. For this board the open question is the cut:
  whether 300 ms without VIN restarts every tile of a large keyboard, with
  the tiles' input capacitors behind the eFuse.
