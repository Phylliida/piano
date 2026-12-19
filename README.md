# piano

Open hardware modular hexagonal piano, inspired by the Lumatone.

It is built from identical tiles of 8 x 5 keys on a hex lattice. Each key is
an MX-style magnetic switch over a Hall-effect sensor, so the tile reads how
far every key is pressed. Tiles snap together edge to edge, in any
arrangement, and a short cable under each seam carries power and data. A hub
hangs on a free east edge, takes power in and gives USB out: MIDI and a
serial console with the raw key data. The notes can be twelve to the
octave or any other equal tuning, on one MIDI channel or as MPE.

## Status

| part | state |
|---|---|
| tile PCB | routed, DRC clean, ordered from JLCPCB on 2026-12-10 and here since December. The first one has been on a hub's cable since 2026-12-19: it took its first program through the hub, and its keys play. Four of them played together on that hub the same day ([`BRINGUP.md`](BRINGUP.md), "What the boards have shown"). Every part has a JLCPCB part number, and `gen_fab.py` writes the files for an order. [`pcb/README.md`](pcb/README.md) says how to order and what to verify first |
| tile case | printed twice. The first tray (2026-11-13) was mostly good, but warped a little when the board or the cover went in, so both now have more room, as in the hub's case. The coupons that followed pulled apart and their latches let go, so the dovetails are now deeper and the latches hold harder. The second tray has a real board and all 40 switches in it (2026-12-18): every switch's pegs go into the board, but the tile then bows a little, corners up. The tray with its switches and no board lies flat, and so do the bare boards. That leaves a print slightly smaller than the board. How much is not measured yet: `shrink_test.stl` (under "Printing") is there for it, not printed yet. The switch holes are drawn 14.1 mm now, which suits the filament in use |
| hub | circuit, schematic and board done: routed, DRC clean, not reviewed by a person; ordered from JLCPCB on 2026-12-10. The first board has been on the bench since 2026-12-17, with a tile on it since 2026-12-19: [`BRINGUP.md`](BRINGUP.md), "What the boards have shown", keeps what it has done. Part numbers and order files as for the tile. [`hub/README.md`](hub/README.md) lists what to verify before ordering. Its case is designed with the room the tile's print asked for, and its fits are checked on the solids; not printed |
| firmware | tile and hub programs written and tested on a PC. On hardware, so far: one hub took its first program over USB (2026-12-17) and answers on its console; one tile took its first program through that hub (2026-12-19), and its keys make sound through pianotool's page; four tiles played together on it the same day. New programs for boards that already have one (`update`) have only run on a PC so far. [`firmware/README.md`](firmware/README.md) |

[`BRINGUP.md`](BRINGUP.md) is the order in which to try the first boards
when they come: what to measure, what to type, and what each step settles.

## Where things are

| file | what |
|---|---|
| `tilegeom.py` | every dimension the board and the case share. Run it to check them |
| `tile_circuit.py` | the tile's circuit as data |
| `circuit.py` | what the two circuits share, and the part numbers of the stock resistors and capacitors |
| `gen_lib.py`, `gen_sch.py`, `gen_pcb.py` | make the KiCad library, schematic and (once) the board |
| `route_board.py`, `pcbroute.py` | the board's routing as a script |
| `pcb/` | the KiCad project, and its README with the pin map for the firmware |
| `gen_case.py` | builds the printed case from `tilegeom.py` |
| `hub_circuit.py`, `gen_hub_lib.py`, `gen_hub_sch.py` | the hub's circuit as data, its KiCad library and schematic |
| `hubgeom.py`, `gen_hub_pcb.py`, `route_hub.py` | the hub board's dimensions, the placement of its parts, and its routing as a script |
| `hub/` | the hub's KiCad project, and its README with the pin map for the firmware |
| `gen_hub_case.py` | builds the hub's printed case from `hubgeom.py` |
| `gen_fab.py`, `jlc_fit.py` | write the Gerbers, parts list and placement list of both boards for JLCPCB, and check the placement angles |
| `silk.py` | makes the footprints' silkscreen lines as wide as JLCPCB prints them; the placement scripts call it |
| `firmware/` | the tile's and the hub's programs, the bootloader, their tests, the scripts that put programs on every tile and the hub through the hub, and one that shows the keyboard on a page while it is played |
| `cad/` | the output of both case scripts: STLs ready to print, and three drawings |
| `HE60_NOTES.md` | notes on the sensing chain (sections 1 to 5) |

`TILE95.md`, `COST_ESTIMATE.md`, `gen_tile.py`, `gen_hex_board.py`,
`bom_model.py` and `kicad/` belong to earlier designs and contradict this one.

## Ordering the boards from JLCPCB

Each board is an order of its own, with three files:

| | tile | hub |
|---|---|---|
| the layers and the holes, to upload for the board | `pcb/fab/tile-gerbers.zip` | `hub/fab/hub-gerbers.zip` |
| the parts list (BOM), for assembly | `pcb/fab/tile-bom.csv` | `hub/fab/hub-bom.csv` |
| the placement list (CPL), for assembly | `pcb/fab/tile-cpl.csv` | `hub/fab/hub-cpl.csv` |

```
./kpython.sh gen_fab.py
```

writes all six from the two board files. The lists are kept in git. The
zips are not, because their files carry the date: run it before ordering,
and again whenever a board has changed.

What to choose on the order page:

- **Board:** two copper layers, 1.6 mm, 1 oz copper. The tile is
  161.72 × 129.62 mm, more than the 100 × 100 mm of JLCPCB's cheapest
  boards; the hub is 39.40 × 78.12 mm.
- **Surface finish:** lead-free HASL. On 2026-12-10 the page had OSP
  chosen by itself, and with OSP it says the board's specs are not
  supported for Economic assembly. Economic takes only some pairs of
  colour and finish: for two layers and 1.6 mm, HASL on green, black,
  blue or purple, and ENIG on green alone (JLCPCB's
  [assembly capabilities](https://jlcpcb.com/capabilities/pcb-assembly-capabilities),
  read that day).
- **Assembly side:** bottom, for both boards.
- **Kind of assembly:** Economic for both is the simple choice. It needs no
  rails, so the boards' edges come as the cases expect them. Standard adds
  rails, and the two boards' READMEs say what to ask for then.
- **The hub's four through-hole parts:** Economic takes parts on one side
  only, and the hub has four on the other: the two LEDs (D3, D4: `C85161`)
  and the two buttons (SW1, BOOT: `C110153`; SW2, USER: `C136682`). Leave
  them out when JLCPCB shows the parts list, buy them apart and solder
  them by hand. The tile has parts on one side only.
- **"Confirm Parts Placement":** tick it. They then ask for approval of
  the placement before they build.

Before paying:

- **Look at JLCPCB's picture of the placed parts.** Each part's angle in
  the placement list was worked out by a script (`jlc_fit.py`), and nothing
  has been through JLCPCB yet. What to look at, part by part (the dots of
  the chips, the bars of the diodes, the mouths of the connectors), is in
  [`pcb/README.md`](pcb/README.md) and [`hub/README.md`](hub/README.md),
  "Ordering from JLCPCB".
- **Look at the stock.** The microcontroller, AT32F405RCT7 (`C47090415`),
  one on every tile and one on the hub, had 122 in stock on 2026-12-10.
  The hall sensor the tile was drawn for had none that day, and the tile
  now takes its sibling.
  The tile's README lists the other parts that were short, under "Before
  ordering: not yet verified"; the hub's has such a list of its own.

What these files do not hold:

- the switches, 40 for a tile, pressed in from the front by hand;
- the cables, one 50 mm JST GH 6-pin cable for every seam and one for the
  hub ([`pcb/README.md`](pcb/README.md) says how to measure the 50 mm).
  Between the backs of two plugs that are in lie 44 mm, so the wire
  alone has to be that long. Sold ready-made at 50 mm on 2026-12-10,
  neither tried: 3DR's `MRC0206`, and packs "for JST GH" on Amazon. Or
  JST's own parts: six leads `AGHGH28K51` (51 mm of 28 AWG wire with a
  contact on each end) and two housings `GHR-06V-S` for a cable, the
  contacts pushed in by hand and every wire straight across. "1.25 mm"
  alone does not name the plug: Molex's PicoBlade and its copies have
  that pitch and do not fit. GH is the one that latches;
- the printed cases, below.

## The case

A printed tray (key plate, ribs, walls) and a printed bottom cover per tile.
No screws.

- **PCB:** drops into the tray from below. The switch pegs locate it. It
  stands 0.7 mm off the N and S walls, which are thinner below it, and more
  off the W and E walls.
- **Cover:** tuck its W edge over the lip on the W wall, then press its E edge
  down until the two catch beams click over the bumps on the E wall. Posts on
  the cover press the PCB against the ribs. It stands 1 mm off every wall
  but for three ears on the lip and the two catch beams, which bend, so
  nothing stiff pushes two walls apart. North to south it lies loose. To open it, pry a beam's tip out
  at its notch in the E wall, beside the E cable channel.
- **Tile to tile:** dovetail rails on a tile's E and N walls run in slots in
  the next tile's W and S walls. Each rail stands in a shallow recess, and
  its slot runs through a boss on the neighbour's wall that sits in that
  recess, so the dovetail is 1.5 mm deep where a 1.2 mm wall alone allows
  less. An arrow on each rail points up: the next tile goes on from above.
  One snap latch per seam stops the tile lifting off again.
- **Cables:** at every port the cover and both walls are cut away, so the
  cable lies in an open channel from one tile's header to the next one's. It
  goes in from underneath, with the covers on.

![a latch and a rail in section](cad/joints.svg)

### Putting tiles together

1. Start with the south-west tile, keys up, on a table.
2. Lower each further tile straight down beside it: its W and S slots slide
   over the rails of the tiles already there, and the latches click. Tiles
   only go together downward, never sideways.
3. Work outward to the north and east. A tile cannot be lowered into a place
   that already has a tile to its north or east.
4. Turn the keyboard over and plug a 50 mm JST GH 6-pin cable across each
   seam ([`pcb/README.md`](pcb/README.md) says how to measure the 50 mm).
   Either way round works. Plug and unplug with the tiles' power off (the
   hub unplugged, or `power off` on its console).

To take it apart, unplug the cables and pull tiles straight up, starting at
the north-east. A firm pull releases a latch.

The rails carry a tile's weight, the latches only hold it down. So lift an
assembly by its south-west tile or from underneath; lifted by another tile,
the ones south and west of it hang on their latches.

### The hub

The hub's case is a tray and a cover like a tile's, 45 x 109 mm. Its W wall
is a tile's W wall: two rail slots, a latch window and a cable channel. Its
N wall has the windows for the two USB-C sockets, and the plate above each
window has that socket's name let into its top face, `USB` and `PWR`: the
two sockets look alike, and only one of them talks to the computer.

![the hub on a tile, from above and in section](cad/hub.svg)

- **Where:** on the free E edge of any tile. Lower it onto that tile's rails
  as you would a tile. Nothing joins onto the hub, and the place north-east
  of its tile has to stay empty: a tile there would stand in front of the
  sockets, and would not fit beside the hub.
- **Board:** drops into the tray from below. The N wall and six small nubs
  locate it.
- **Cover:** tuck its W edge over the lip, then press its E edge down past
  the three tabs in the E wall. To open it, reach into the cable channel
  and pull the cover's edge up there; the tabs give way.
- **Cable:** the same 50 mm cable, from the hub's header to the tile's E
  header, in the channel under the seam.

This case has what the first tile print asked for. The cover stands 1 mm off
every wall, except for six ears 8 mm long: three on the W lip, three on the
tabs' bumps. The board stands 1 mm or more off the W and E walls and the rib
south of it, except at the nubs. The tabs are strips cut free of the E wall,
so they bend and the wall does not. The tile's case now works the same way.

### Printing

`cad/` holds the parts in their print orientation: the tray upside down
(plate on the bed), the cover with its posts up. Print without support. One
tile's tray is 168 x 134 mm.

1. **`plate_test.stl`**, a 1.5 mm plate. Check that switches clip in. If
   they are tight, the holes came out small, as printed holes do: draw
   them larger (`gen_case.py --cutout 14.2`). That changes their size and
   nothing else. `cad/` has them at 14.1 mm.
2. **`shrink_test.stl`**, the same plate as a ruler for how much smaller
   than drawn a print comes out: plastic shrinks as it cools, PLA by a few
   tenths of a percent. Do not skip this. The board does not shrink, and
   the switches pin the plate to it by 80 pegs, each with about 0.05 mm of
   play. A tray 0.2 % small is 0.3 mm short over the pegs' 157 mm: it
   still takes the board, but the pegs then pull plate and board against
   each other, 5 mm apart, and the tile bows with its corners up.

   The board is the ruler. One end column of the plate has notches in the
   straight edge beside its holes: none by the first hole, four by the
   last. Each notch is 0.1 %: that hole is drawn so much further from the
   column at the plate's other end. Put a switch in one of these holes and
   another in that other column, as many holes up, and lay the board on
   the two. Where its holes take the pegs with no push, the notches say
   how much the print shrank across. The other columns have their notches
   under them, and are drawn that much longer: two switches in the end
   holes of one column give the shrinkage along. If two neighbours both
   fit, take the value between them. `--xy-scale 1.002`, for two notches,
   then writes every part that much larger; a plate printed at the right
   scale fits where it has no notches. If across and along differ by more
   than a notch, scale X and Y apart in the slicer instead. With
   calipers, `gen_case.py` also says which holes of `plate_test` to
   measure across.

   Both numbers belong to the printer and its filament. They stand at the
   top of `gen_case.py` as `CUTOUT` and `XY_SCALE`, and `cad/` is written
   with them. Print every tile and the hub's case at one scale: at 0.2 %
   apart their rails are 0.3 mm out of step, twice the room they have.
3. **The joint alone:** `joint_e.stl` and `joint_w.stl`, about 3 g each: a
   tile's E edge with a rail and the latch, and its neighbour's W edge with
   the slot and the window. Lower `joint_w` onto `joint_e` as you would a
   tile. The quickest way to try a change to the rails or the latch (the N
   and S edges use the same joint).
4. **The coupons:** `coupon_tray.stl` twice, `coupon_cover.stl` and
   `coupon_pcb_dummy.stl` once. A coupon is a 4 x 4-key tile with every snap
   feature of the full one. Check the cover's catch on one, then join the two
   trays E to W and N to S.
5. **`tray.stl`, `cover.stl`** and, until boards exist, **`pcb_dummy.stl`**:
   a plastic stand-in with the board's outline, thickness and peg holes.

6. **The hub:** `hub_tray.stl`, `hub_cover.stl` and, until a board exists,
   `hub_pcb_dummy.stl`, which also has blocks where the two sockets and the
   cable header are. Try it on a full tray: a coupon has a rail where the
   hub has wall.

If a fit is off, change the number in `tilegeom.py` and run `gen_case.py`
again:

| symptom | constant |
|---|---|
| rails too tight or too loose in their slots | `RAIL_CLEAR` (0.15 mm) |
| rails still pull out of their slots | the dovetail is as deep as the walls allow (`RAIL_JOG` 0.4 mm, `RAIL_REACH` 1.4 mm); try a smaller `RAIL_CLEAR` |
| latch lets go too easily, or will not let go | `LATCH_ANGLE` (60 degrees; higher holds harder, 70 and up hardly lets go) |
| latch does not click in | `LATCH_BITE` (0.7 mm; more would strain the beam too far), `LATCH_PLAY` (0.2 mm) |
| cover rattles sideways, or is hard to get in | `COVER_CLEAR` (0.2 mm: the ears and catch beams to the wall) |
| cover still bends the tray | `COVER_ROOM` (1 mm: the rest of its edge to the wall) |
| board tight between the N and S walls | `WALL_RELIEF` (0.4 mm; the wall left must stay 0.8 mm) |
| switches tight or loose in the plate | `CUTOUT` in `gen_case.py` (14.1 mm; a switch is 14.0) |
| the tile bows once board and switches are in | `XY_SCALE` in `gen_case.py` (1.0), from `shrink_test.stl` |

`LIP_W` and `CATCH_D` must stay as they are: the board's outline is built on
them.

The hub has its own numbers in `hubgeom.py`, for `gen_hub_case.py`:

| symptom | constant |
|---|---|
| cover rattles sideways, or is hard to get in | `EAR_CLEAR` (0.2 mm; the script takes 0.1 to 0.25) |
| board rattles, or will not go in | `NUB_CLEAR` (0.3 mm), `NUB_W` (3 mm) |
| cover bulges, or the board is loose under it | `POST_PRELOAD` (0.1 mm) |
| tabs too stiff or too weak | `TAB_W` (8 mm; narrower is softer) |
| the sockets' names fill in, or are hard to read | `MARK_STROKE` (0.8 mm), `MARK_DEPTH` (0.4 mm), `MARK_UNIT` (0.9 mm: the letters' size) |

Not yet tried in plastic, so expect a round or two on the coupons. Known
soft spots:

- The latch beams stand upright on the bed and bend across their layers,
  the weak direction. They strain 0.8 %, which PLA should take; PETG is
  the safer choice.
- The W lip is a 1.5 mm ledge with nothing under it. Its underside, which
  the cover rests on, will come out rough.
- The dovetails' sharp edges print rounded, which loosens them slightly.
- The hub's tabs also bend across their layers (0.8 % strain), and the
  wall over each USB-C window is a 14 mm bridge.
- The sockets' names are grooves in the face that lies on the bed, 0.8 mm
  wide and two layers deep. A first layer pressed hard into the bed
  narrows them.

### Building the case files

```
python3 tilegeom.py     # check the geometry
python3 gen_case.py     # check the fits on the solids, write cad/
python3 hubgeom.py      # the same two steps for the hub
python3 gen_hub_case.py
```

`gen_case.py` needs `manifold3d` and `numpy`. It refuses to write anything
unless the solids show that neighbouring tiles clear each other, that a tile
can be lowered onto its neighbours' rails, that the latches and dovetails
then hold it, and that the cover and the PCB fit. `gen_hub_case.py` does the
same for the hub: its board and cover fit and are held, a USB-C plug fits
each window, the sockets' names are cut into the plate and no deeper than
they should be, and the hub can be lowered onto a tile's E edge, is held
there, leaves the cable's way open and clears the tiles around it.
