#!/usr/bin/env python3
"""Put the first-flash parts on the board, in place: pcb/tile.kicad_pcb.

The parts of tile_circuit.py's "boot" block came after the board was laid
out: the capacitor circuit on BOOT0, the tap of USART1 onto the N and E
ports with the two gates that steer its answer, and the pull resistors.
This adds a footprint for each at its spot
in SPOTS, linked to its schematic symbol as gen_pcb.py does it, and moves
R1, which became BOOT0's series resistor, to its new neighbours.  A part
that is on the board already is moved to its spot, and a part whose value
the circuit has changed since gets the new value.  Nothing else is touched.

route_board.py draws the tracks to these spots, so this runs first, on the
unrouted board:

    git show 991aaaf:pcb/tile.kicad_pcb > pcb/tile.kicad_pcb
    ./kpython.sh place_boot.py
    ./kpython.sh route_board.py

Each spot is checked against the other parts' courtyards, the switches' peg
holes and the bare circles under the cover's posts.

KiCad must not have unsaved changes: save first, run this, then File > Revert.

    ./kpython.sh place_boot.py [board]      (default pcb/tile.kicad_pcb)
"""

import json
import math
import os
import sys

import pcbnew

import silk
import tilegeom as g
import tile_circuit as tc

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "pcb", "tile.kicad_pcb")
FPDIR = os.environ["KICAD9_FOOTPRINT_DIR"]
MM = pcbnew.FromMM
mm = pcbnew.ToMM
WAY = {"N": (0, -1), "S": (0, 1), "E": (1, 0), "W": (-1, 0)}       # KiCad's y points down
CORNER = {"NE": (1, -1), "NW": (-1, -1), "SE": (1, 1), "SW": (-1, 1)}
IC_PIN_GAP = 0.15           # between two pins of the tap's gates (0.5 mm pitch, pads 0.35 wide)

# ref: centre x, y in KiCad's mm; where pad 2 lies as seen from pad 1; the nets of pad 1 and pad 2
# (the nets are here to notice a part that tile_circuit.py has renumbered or rewired).
# A part with more pads: the corner its pad 1 lies in; the nets of all its pads, None for one left open.
SPOTS = {
    # BOOT0's series resistor: between U1 and the debug pads, in line with the BOOT pad
    "R1": (91.9, 71.66, "E", "BOOT0", "BOOT_C"),
    # the tap, in the free field south-east of the debug pads: the E port's two lines and the two
    # from PA9/PA10 come in from the west on the back, the N port's two from above on the front.
    # What listens stands north of BOOT0's capacitor: the two diodes onto PA10 with its pull-up between
    # them, the two lines' own pull-ups, the latch and its capacitor
    "D4": (109.95, 66.34, "W", "E_RX", "ROM_RX"),
    "R18": (109.41, 67.87, "E", "ROM_RX", "+3V3"),
    "D3": (109.95, 69.4, "W", "N_RX", "ROM_RX"),
    "R26": (112.69, 65.95, "E", "E_RX", "+3V3"),
    "R25": (112.3, 68.89, "N", "N_RX", "+3V3"),
    "U4": (115.8, 67.9, "NE", "E_RX", "TAP_N", "TAP_N", "GND", "N_RX", "TAP_E", "TAP_E", "+3V3"),
    "C105": (115.4, 65.95, "E", "+3V3", "GND"),
    # PA9's pull-up: where +3V3 comes up between the capacitor's pads
    "R24": (111.965, 70.95, "E", "ROM_TX", "+3V3"),
    # what answers stands south-east of that, past SW28's peg: the decoder, its capacitor, the two 4.7k
    # (the N port's towards the west, where its line comes from)
    "U5": (118.0, 74.6, "NW", "ROM_TX", "TAP_E", None, "GND", "ROM_TX_E", None, "ROM_TX_N", "+3V3"),
    "C106": (116.15, 75.52, "N", "+3V3", "GND"),
    "R17": (120.3, 76.0, "E", "ROM_TX_E", "E_TX"),
    "R16": (117.24, 77.5, "W", "ROM_TX_N", "N_TX"),
    # BOOT0's capacitor and what charges it, south of the tap
    "C104": (112.475, 72.7, "E", "BOOT_C", "GND"),
    "R15": (109.0, 73.21, "N", "BOOT_D", "BOOT_C"),
    "D2": (109.0, 75.95, "S", "BOOT_D", "+3V3"),
    # the pull-ups of the W and S ports' receive lines, each beside its line
    "R19": (74.0, 54.4, "S", "W_RX", "+3V3"),
    "R20": (102.2, 75.2, "E", "S_RX", "+3V3"),
    # the mux selects' pull-downs: in a row east of AM3, each at the height of its pin
    "R23": (98.7, 76.64, "E", "MUX_S2", "GND"),
    "R22": (100.7, 77.29, "E", "MUX_S1", "GND"),
    "R21": (102.7, 77.94, "E", "MUX_S0", "GND"),
}


def add(b, part, link):
    """A new footprint for a part, linked to its symbol, on the back like all the others."""
    nick, name = part.footprint.split(":", 1)
    fp = pcbnew.FootprintLoad(os.path.join(FPDIR, nick + ".pretty"), name)
    assert fp is not None, "footprint %s not found" % part.footprint
    fp.SetFPID(pcbnew.LIB_ID(nick, name))
    b.Add(fp)                                   # before Flip(): it crashes on a footprint that has no board
    fp.SetReference(part.ref)
    fp.SetPath(pcbnew.KIID_PATH("/" + link))
    fp.SetSheetname("/")
    fp.SetSheetfile("tile.kicad_sch")
    fp.SetDNP(part.dnp)
    fp.Reference().SetVisible(False)            # packed tight, like the keys' parts: reference on the fab layer only
    silk.widen(fp)
    fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
    return fp


def courtyard(fp):
    fp.BuildCourtyardCaches()
    poly = fp.GetCourtyard(pcbnew.B_CrtYd)
    c = poly.BBox() if poly.OutlineCount() else fp.GetBoundingBox(False)
    return mm(c.GetLeft()), mm(c.GetTop()), mm(c.GetRight()), mm(c.GetBottom())


def overlaps(a, b):
    return a[0] < b[2] and b[0] < a[2] and a[1] < b[3] and b[1] < a[3]


def hits_circle(r, cx, cy, rad):
    nx, ny = min(max(cx, r[0]), r[2]), min(max(cy, r[1]), r[3])
    return math.hypot(nx - cx, ny - cy) < rad


def main():
    b = pcbnew.LoadBoard(PCB)
    uuids = json.load(open(os.path.join(HERE, "pcb", "symbol_uuids.json")))
    links, unused = uuids["symbols"], uuids["unconnected"]      # unused: KiCad's net name for each pin left open
    fps = {f.GetReference(): f for f in b.GetFootprints()}
    for ref, (x, y, way, *nets) in SPOTS.items():
        part = tc.PARTS[ref]
        assert {str(n + 1): net for n, net in enumerate(nets) if net} == part.pins, \
            "%s is not the part SPOTS means: %s" % (ref, part.pins)
        fp = fps.get(ref)
        new = fp is None
        if new:
            fp = fps[ref] = add(b, part, links[ref])
        fp.SetValue(part.value)                 # R1's changed with its job
        fp.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
        for rot in (0, 90, 180, 270):
            fp.SetOrientationDegrees(rot)
            at = {p.GetNumber(): p.GetPosition() for p in fp.Pads()}
            if way in WAY:
                if mm(at["2"].x - at["1"].x) * WAY[way][0] + mm(at["2"].y - at["1"].y) * WAY[way][1] > 0.5:
                    break
            elif min((mm(at["1"].x) - x) * CORNER[way][0], (mm(at["1"].y) - y) * CORNER[way][1]) > 0.5:
                break
        else:
            sys.exit("%s: no rotation puts pad %s"
                     % (ref, "2 %s of pad 1" % way if way in WAY else "1 in the %s corner" % way))
        for p in fp.Pads():
            name = part.pins.get(p.GetNumber()) or unused[ref][p.GetNumber()].replace("/", "{slash}")
            net = b.FindNet(name)
            if net is None:
                net = pcbnew.NETINFO_ITEM(b, name)
                b.Add(net)
            p.SetNet(net)
            if way in CORNER and name in ("+3V3", "GND"):
                # The Power class wants 0.2 mm round a supply net, and this package's pins are closer
                # than that to each other.  The class is there for the supply tracks; the pin itself
                # may have what its neighbours have (route_board.py still keeps tracks 0.2 away)
                p.SetLocalClearance(MM(IC_PIN_GAP))
        print("%-4s %-8s %s at (%.2f, %.2f), pad 1 at (%.2f, %.2f)"
              % (ref, part.value, "added" if new else "moved", x, y, mm(at["1"].x), mm(at["1"].y)))

    for ref, fp in fps.items():             # a value that changed after the layout (R2, R3)
        if ref in tc.PARTS and fp.GetValue() != tc.PARTS[ref].value:
            print("%-4s %s, was %s" % (ref, tc.PARTS[ref].value, fp.GetValue()))
            fp.SetValue(tc.PARTS[ref].value)

    yards = {f.GetReference(): courtyard(f) for f in b.GetFootprints() if f.IsFlipped()}
    pegs = [g.to_kicad(px, py) for px, py in g.peg_holes()]
    posts = [g.to_kicad(px, py) for px, py in g.posts()]
    bad = []
    for ref in SPOTS:
        c = yards[ref]
        bad += ["%s is on %s" % (ref, o) for o, oc in yards.items() if o != ref and overlaps(c, oc)]
        bad += ["%s is on a peg hole" % ref for px, py in pegs if hits_circle(c, px, py, g.PEG_HOLE / 2 + 0.25)]
        bad += ["%s is under a cover post" % ref for px, py in posts if hits_circle(c, px, py, g.POST_KEEPOUT)]
    if bad:
        sys.exit("not saved:\n   " + "\n   ".join(bad))
    pcbnew.SaveBoard(PCB, b)
    print("%d parts placed, none on another, on a peg hole or under a post" % len(SPOTS))


if __name__ == "__main__":
    main()
