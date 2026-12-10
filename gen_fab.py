#!/usr/bin/env python3
"""Write what JLCPCB needs to make a board and to fit its parts.

    ./kpython.sh gen_fab.py             both boards
    ./kpython.sh gen_fab.py hub         one of them

For the tile that is, in pcb/fab/ (hub/fab/ for the hub):

    tile-gerbers.zip    the layers and the holes
    tile-bom.csv        the parts, one line per part number, from tile_circuit.py
    tile-cpl.csv        where each part sits and which way round

The board is only read.  A part marked DNP is in neither list, and neither
are the tile's switches, which are pressed in by hand.

Which way round.  The placement list gives each part an angle, and JLCPCB
counts it from the way the part lies in their own library's drawing of it,
which is not always the way KiCad draws the footprint.  TURN below holds the
difference for each part number; jlc_fit.py worked each one out by laying the
library's pads for that part number on the board's pads, and checks them.
The last word is the picture of the placed parts that JLCPCB shows before
an order is paid: look there at the dot of every chip, the bar of every
diode and the mouth of every connector.
"""

import csv
import os
import re
import subprocess
import sys
import tempfile
import zipfile

import pcbnew

import silk

HERE = os.path.dirname(os.path.abspath(__file__))
BOARDS = {"tile": ("pcb", "tile_circuit"), "hub": ("hub", "hub_circuit")}
mm = pcbnew.ToMM

# What JLCPCB's own guide for KiCad asks for: these layers, Protel file names, no silkscreen
# where the solder mask is open; holes in Excellon, millimetres, decimal, absolute, slots as G85
LAYERS = "F.Cu,B.Cu,F.Paste,B.Paste,F.SilkS,B.SilkS,F.Mask,B.Mask,Edge.Cuts"
GERBERS = ["pcb", "export", "gerbers", "--layers", LAYERS, "--no-x2", "--no-netlist", "--subtract-soldermask"]
HOLES = ["pcb", "export", "drill", "--format", "excellon", "--drill-origin", "absolute", "-u", "mm",
         "--excellon-zeros-format", "decimal", "--excellon-oval-format", "alternate", "--excellon-separate-th"]

# Degrees to add to KiCad's angle of a footprint to get JLCPCB's angle of the
# part, by LCSC number.  The same on both sides of the board.
TURN = {
    "C47090415": 270,       # AT32F405RCT7
    "C2977713": 180,        # MT9101ET
    "C7793": 270,           # SN74LV4051APWR
    "C2071868": 180,        # AP63200WU-7
    "C485517": 270,         # TLV75733PDBVR
    "C89347": 180,          # TPS70933DBVR: the package of the one above, drawn another way round
    "C130201": 180,         # SN74LVC2G132DCUR
    "C153798": 270,         # SN74LVC1G139DCUR: the package of the one above, drawn another way round
    "C699104": 0,           # BAT54WS
    "C1973957": 0,          # SMAJ20A: their pad 1 is the anode, KiCad's the cathode; this goes by the cathode
    "C8678": 0,             # SS34: pad 1 is the cathode in both
    "C9002": 0,             # the crystal
    "C133065": 0,           # JST SM06B-GHS-TB
    "C165948": 0,           # USB-C socket
    "C7519": 270,           # USBLC6-2SC6
    "C42459160": 270,       # CH224A
    "C3662799": 0,          # TPS259470ARPWR
    "C85161": 180,          # the LED: their pad 1 is the anode, KiCad's the cathode
}
# Footprints of parts that are the same after half a turn, and lie in both drawings alike
EITHER_WAY = {
    "C_0402_1005Metric", "C_0603_1608Metric", "C_0805_2012Metric", "C_1206_3216Metric",
    "R_0402_1005Metric", "R_0603_1608Metric", "L_0603_1608Metric", "L_Changjiang_FNR4030S",
    "SW_PUSH_6mm_H5mm", "SW_PUSH_6mm_H7.3mm",
}


def turn(part):
    """What to add to KiCad's angle for this part."""
    if part.lcsc in TURN:
        return TURN[part.lcsc]
    if part.footprint.split(":")[1] in EITHER_WAY:
        return 0
    sys.exit("%s (%s, %s): which way round does JLCPCB hold it?  See TURN in gen_fab.py"
             % (part.ref, part.mpn, part.lcsc))


def natural(ref):
    m = re.match(r"([A-Za-z_]*)(\d*)", ref)
    return m.group(1), int(m.group(2) or 0)


def fitted(board, circ):
    """The board's footprint of every part that is to be fitted, by reference."""
    fps = {f.GetReference(): f for f in board.GetFootprints()}
    out = {}
    for ref, part in circ.PARTS.items():
        fp = fps.pop(ref, None)
        if fp is None:
            sys.exit("%s is in the circuit and not on the board" % ref)
        name = "%s:%s" % (fp.GetFPID().GetLibNickname(), fp.GetFPID().GetLibItemName())
        if name != part.footprint or fp.IsDNP() != bool(part.dnp):
            sys.exit("%s: the board has %s%s, the circuit says %s%s" % (
                ref, name, " (DNP)" if fp.IsDNP() else "", part.footprint, " (DNP)" if part.dnp else ""))
        if fp.GetValue() != part.value:
            sys.exit("%s: the board says %s, the circuit says %s" % (ref, fp.GetValue(), part.value))
        if not part.dnp:
            if not (part.lcsc and part.mpn):
                sys.exit("%s is to be fitted and the circuit has no part number for it" % ref)
            out[ref] = fp
    for ref, fp in fps.items():             # what the circuit does not know: the tile's switches
        if not fp.GetAttributes() & pcbnew.FP_EXCLUDE_FROM_POS_FILES:
            sys.exit("%s is on the board and not in the circuit" % ref)
    return out


def placement(fp, part):
    """A part's line in the placement list: x, y (mm, y upwards), side, angle."""
    box = None
    for pad in fp.Pads():
        b = pad.GetBoundingBox()
        if box is None:
            box = b
        else:
            box.Merge(b)
    back = fp.IsFlipped()
    angle = fp.GetOrientationDegrees()
    # seen from its own side a part on the back turns the other way, and lies turned over
    angle = ((180 - angle if back else angle) + turn(part)) % 360
    c = box.GetCenter()
    return mm(c.x), -mm(c.y), "Bottom" if back else "Top", angle


def write_bom(path, circ, refs):
    lines = {}
    for ref in sorted(refs, key=natural):
        lines.setdefault(circ.PARTS[ref].lcsc, []).append(circ.PARTS[ref])
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Comment", "Designator", "Footprint", "JLCPCB Part #"])
        for lcsc, parts in lines.items():
            packages = set(p.footprint.split(":")[1] for p in parts)
            makers = set(p.mpn for p in parts)
            assert len(packages) == 1 and len(makers) == 1, "%s is two things: %s %s" % (lcsc, packages, makers)
            values = sorted(set(p.value for p in parts), key=len)
            # "100k" and "100k 1%" are one value; the four ports' names are none
            value = values[-1] if all(values[-1].startswith(v) for v in values) else ""
            comment = parts[0].mpn if parts[0].mpn.startswith(value) else "%s %s" % (value, parts[0].mpn)
            w.writerow([comment, ",".join(p.ref for p in parts), packages.pop(), lcsc])
    return len(lines)


def write_cpl(path, circ, fps):
    sides = {"Top": 0, "Bottom": 0}
    with open(path, "w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
        for ref in sorted(fps, key=natural):
            x, y, side, angle = placement(fps[ref], circ.PARTS[ref])
            w.writerow([ref, "%.4f" % x, "%.4f" % y, side, "%g" % angle])
            sides[side] += 1
    return sides


def check_fill(board, name):
    """The copper pours are plotted as the file has them: see that they are what KiCad would pour now."""
    zones = list(board.Zones())
    saved = [z.CalculateFilledArea() for z in zones]
    pcbnew.ZONE_FILLER(board).Fill(board.Zones())
    for z, was in zip(zones, saved):
        now = z.CalculateFilledArea()
        if abs(now - was) > 1e-6 * max(now, was, 1):
            sys.exit("%s: the pour of %s is stale (%.3f mm2 in the file, %.3f poured now): run the board's route script"
                     % (name, z.GetNetname(), was / 1e12, now / 1e12))
    return len(zones)


def check_silk(board, pcb):
    """No silkscreen line thinner than JLCPCB prints."""
    n = len(silk.thin(board))
    if n:
        sys.exit("%s: %d silkscreen lines are under %.2f mm: run  ./kpython.sh silk.py %s"
                 % (os.path.basename(pcb), n, silk.SILK_MIN, os.path.relpath(pcb, HERE)))


def write_gerbers(path, pcb):
    """Plot the layers and the holes with kicad-cli and zip them."""
    kcli = os.path.join(HERE, "kcli.sh")
    with tempfile.TemporaryDirectory(dir=os.path.dirname(path)) as tmp:
        for args in (GERBERS, HOLES):
            r = subprocess.run([kcli] + args + ["-o", tmp + os.sep, pcb], capture_output=True, text=True)
            if r.returncode:
                sys.exit(r.stdout + r.stderr)
        names = sorted(n for n in os.listdir(tmp) if not n.endswith(".gbrjob"))
        assert len(names) == len(LAYERS.split(",")) + 2, names
        with zipfile.ZipFile(path, "w", zipfile.ZIP_DEFLATED) as z:
            for n in names:
                z.write(os.path.join(tmp, n), n)
    return len(names)


def run(name):
    folder, module = BOARDS[name]
    circ = __import__(module)
    pcb = os.path.join(HERE, folder, name + ".kicad_pcb")
    out = os.path.join(HERE, folder, "fab")
    os.makedirs(out, exist_ok=True)
    board = pcbnew.LoadBoard(pcb)
    fps = fitted(board, circ)
    check_silk(board, pcb)
    pours = check_fill(board, name)
    files = write_gerbers(os.path.join(out, name + "-gerbers.zip"), pcb)
    kinds = write_bom(os.path.join(out, name + "-bom.csv"), circ, fps)
    sides = write_cpl(os.path.join(out, name + "-cpl.csv"), circ, fps)
    print("%s: %d files zipped, %d pours as filed; %d parts of %d kinds, %d on top, %d underneath"
          % (name, files, pours, len(fps), kinds, sides["Top"], sides["Bottom"]))


if __name__ == "__main__":
    for name in sys.argv[1:] or sorted(BOARDS, reverse=True):
        if name not in BOARDS:
            sys.exit(__doc__)
        run(name)
