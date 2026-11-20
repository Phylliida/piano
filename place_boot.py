#!/usr/bin/env python3
"""Put the first-flash parts on the board, in place: pcb/tile.kicad_pcb.

The parts of tile_circuit.py's "boot" block came after the board was laid
out: the capacitor circuit on BOOT0, the tap of USART1 onto the N and E
ports, and the pull resistors.  This adds a footprint for each at its spot
in SPOTS, linked to its schematic symbol as gen_pcb.py does it, and moves
R1, which became BOOT0's series resistor, to its new neighbours.  A part
that is on the board already is moved to its spot.  Nothing else is touched.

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

import tilegeom as g
import tile_circuit as tc

HERE = os.path.dirname(os.path.abspath(__file__))
PCB = os.path.abspath(sys.argv[1]) if len(sys.argv) > 1 else os.path.join(HERE, "pcb", "tile.kicad_pcb")
FPDIR = os.environ["KICAD9_FOOTPRINT_DIR"]
MM = pcbnew.FromMM
mm = pcbnew.ToMM
WAY = {"N": (0, -1), "S": (0, 1), "E": (1, 0), "W": (-1, 0)}       # KiCad's y points down

# ref: centre x, y in KiCad's mm; where pad 2 lies as seen from pad 1; the nets of pad 1 and pad 2
# (the nets are here to notice a part that tile_circuit.py has renumbered)
SPOTS = {
    # BOOT0's series resistor: between U1 and the debug pads, in line with the BOOT pad
    "R1": (91.9, 71.66, "E", "BOOT0", "BOOT_C"),
    # the tap, in the free field south-east of the debug pads: the E port's two lines and the two
    # from PA9/PA10 come in from the west on the back, the N port's two from above on the front
    "D4": (109.0, 66.35, "S", "E_RX", "ROM_RX"),
    "R18": (111.0, 66.89, "N", "ROM_RX", "+3V3"),
    "D3": (113.5, 67.4, "W", "N_RX", "ROM_RX"),
    "R16": (110.9, 69.11, "S", "ROM_TX", "N_TX"),
    "R17": (116.2, 68.09, "N", "ROM_TX", "E_TX"),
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
    links = json.load(open(os.path.join(HERE, "pcb", "symbol_uuids.json")))["symbols"]
    fps = {f.GetReference(): f for f in b.GetFootprints()}
    for ref, (x, y, way, *nets) in SPOTS.items():
        part = tc.PARTS[ref]
        assert [part.pins["1"], part.pins["2"]] == nets, "%s is not the part SPOTS means: %s" % (ref, part.pins)
        fp = fps.get(ref)
        new = fp is None
        if new:
            fp = fps[ref] = add(b, part, links[ref])
        fp.SetValue(part.value)                 # R1's changed with its job
        fp.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
        for rot in (0, 90, 180, 270):
            fp.SetOrientationDegrees(rot)
            at = {p.GetNumber(): p.GetPosition() for p in fp.Pads()}
            if mm(at["2"].x - at["1"].x) * WAY[way][0] + mm(at["2"].y - at["1"].y) * WAY[way][1] > 0.5:
                break
        else:
            sys.exit("%s: no rotation puts pad 2 %s of pad 1" % (ref, way))
        for p in fp.Pads():
            net = b.FindNet(part.pins[p.GetNumber()])
            if net is None:
                net = pcbnew.NETINFO_ITEM(b, part.pins[p.GetNumber()])
                b.Add(net)
            p.SetNet(net)
        print("%-4s %-8s %s at (%.2f, %.2f), pad 1 at (%.2f, %.2f)"
              % (ref, part.value, "added" if new else "moved", x, y, mm(at["1"].x), mm(at["1"].y)))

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
