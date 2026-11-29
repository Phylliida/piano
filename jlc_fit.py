#!/usr/bin/env python3
"""Check gen_fab.py's angles against JLCPCB's own drawings of the parts.

JLCPCB counts a part's angle from the way it lies in the footprint their
library (EasyEDA's, the "JLCEDA/EasyEDA Official Library", https://easyeda.com,
https://lceda.cn) has for its part number.  This fetches that footprint for
every part number in the two parts lists, lays its pads on the pads of each
footprint on the boards that carries the part, and says what turn that takes
and how far the pads then miss.  Nothing of the library is kept in this
repository but the angles in gen_fab.py.

    python3 -I jlc_fit.py fetch DIR      needs the network and ten minutes; DIR/easyeda keeps the answers
    ./kpython.sh jlc_fit.py check DIR    compares with gen_fab.py; writes nothing

The first step reads the downloads, and nothing else but the two parts lists;
it runs with -I and boils each download down to numbers in DIR/pads.json.  The
second imports this folder's modules and KiCad's, and opens only that file.

Pads are matched by name.  Where the two libraries name a part's pads
differently, NAMES must say which is which; for a diode that is the whole
question, so "check" prints what their symbol calls the pads of each small
part beside what the circuit connects them to.
"""

import json
import math
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
LISTS = ("pcb/fab/tile-bom.csv", "hub/fab/hub-bom.csv")
URL = "https://easyeda.com/api/products/%s/components?version=6.4.19.5"
AGENT = {"User-Agent": "piano-jlc-fit (github.com/Phylliida/piano)", "Accept": "application/json"}
PAUSE = 3                   # seconds between two questions
WAIT = 150                  # seconds to wait when the server refuses
TRIES = 3                   # times to ask for one part
UNIT = 0.254                # the library's unit is 10 mil
MISS = 0.5                  # mm between a pad of theirs and ours before it is called a miss

# Their name of a pad -> KiCad's, or several of KiCad's where any will do
NAMES = {
    "C1973957": {"1": "2", "2": "1"},           # SMAJ20A: their pad 1 is the anode, KiCad's the cathode
    "C85161": {"1": "2", "2": "1"},             # the LED: the same
    "C133065": {"7": "MP", "8": "MP"},          # the JST's two solder tabs
    "C165948": {"A1B12": "A1 B12", "B1A12": "B1 A12", "A4B9": "A4 B9", "B4A9": "B4 A9",
                "1": "S1", "2": "S1", "3": "S1", "4": "S1"},
    "C110153": {n: "1 2" for n in "1234"},      # a button is the same after half a turn
    "C136682": {n: "1 2" for n in "1234"},
}


def download(code, path):
    """Put the library's answer for a part number into a file.  Returns what went wrong, if anything did."""
    import time
    import urllib.request
    for left in range(TRIES, 0, -1):
        try:
            with urllib.request.urlopen(urllib.request.Request(URL % code, headers=AGENT), timeout=30) as r:
                data = r.read()
        except OSError as e:                    # after some fifteen answers the server refuses for two minutes
            if getattr(e, "code", None) not in (403, 429) or left == 1:
                return "%s: %s" % (code, e)
            print("%s: refused; asking again in %d s" % (code, WAIT), flush=True)
            time.sleep(WAIT)
            continue
        try:
            distil(json.loads(data)["result"])
        except (ValueError, LookupError, TypeError) as e:
            return "%s: the answer holds no footprint (%r)" % (code, e)
        with open(path, "wb") as f:
            f.write(data)
        time.sleep(PAUSE)
        return None


def fetch(folder):
    import csv
    raw = os.path.join(folder, "easyeda")
    os.makedirs(raw, exist_ok=True)
    codes = set()
    for path in LISTS:
        with open(os.path.join(HERE, path), newline="") as f:
            codes.update(row["JLCPCB Part #"] for row in csv.DictReader(f))
    out, wrong = {}, None
    for code in sorted(codes):
        assert re.fullmatch(r"C\d{1,12}", code), code
        path = os.path.join(raw, code + ".json")
        if not os.path.exists(path) and not wrong:
            wrong = download(code, path)
        if os.path.exists(path):
            with open(path, encoding="utf-8") as f:
                out[code] = distil(json.load(f)["result"])
    with open(os.path.join(folder, "pads.json"), "w") as f:
        json.dump(out, f, indent=0, sort_keys=True)
    print("%d of %d footprints in %s" % (len(out), len(codes), os.path.join(folder, "pads.json")))
    if wrong:
        sys.exit("%s\nwhat has come is kept: run this again later" % wrong)


def word(text):
    """A name out of a download, cut down to letters that can do no harm."""
    return re.sub(r"[^A-Za-z0-9_.+#/-]", "?", str(text))[:16]


def distil(result):
    """Pad centres in mm from the footprint's origin, y downwards, and the symbol's name for each pad."""
    drawing = result["packageDetail"]["dataStr"]
    ox, oy = float(drawing["head"]["x"]), float(drawing["head"]["y"])
    pads = []
    for shape in drawing["shape"]:
        a = shape.split("~")
        if a[0] == "PAD":
            pads.append([word(a[8]), round((float(a[2]) - ox) * UNIT, 4), round((float(a[3]) - oy) * UNIT, 4)])
    pins = {}
    for shape in result["dataStr"]["shape"]:
        if shape.startswith("P~"):
            part = shape.split("^^")
            pins[word(part[4].split("~")[4])] = word(part[3].split("~")[4])
    return {"pads": pads, "pins": pins}


def fit(fp, theirs, names):
    """The angle, seen from the part's own side, that lays their pads on this footprint's, and the worst miss."""
    import pcbnew
    back = fp.IsFlipped()
    ours = {}
    for pad in fp.Pads():
        c = pad.GetPosition()               # as seen from the part's side, y upwards
        ours.setdefault(pad.GetNumber(), []).append(((-1 if back else 1) * pcbnew.ToMM(c.x), -pcbnew.ToMM(c.y)))
    wanted = [((x, -y), [q for k in names.get(n, n).split() for q in ours.get(k, [])]) for n, x, y in theirs]
    if not all(spots for _, spots in wanted):
        return None, "their pads %s, ours %s" % (sorted(set(n for n, _, _ in theirs)), sorted(ours))
    once = [n for n, _, _ in theirs]
    pairs = [(p, spots[0]) for (p, spots), (n, _, _) in zip(wanted, theirs) if len(spots) == 1 and once.count(n) == 1]
    start = fp.GetOrientationDegrees()
    start = (180 - start if back else start) % 360
    best = None
    for quarter in range(4):
        if len(pairs) >= 2:                 # pads known one to one: the turn that fits them best
            pe = [sum(p[i] for p, _ in pairs) / len(pairs) for i in (0, 1)]
            pq = [sum(q[i] for _, q in pairs) / len(pairs) for i in (0, 1)]
            s = sum((p[0] - pe[0]) * (q[1] - pq[1]) - (p[1] - pe[1]) * (q[0] - pq[0]) for p, q in pairs)
            c = sum((p[0] - pe[0]) * (q[0] - pq[0]) + (p[1] - pe[1]) * (q[1] - pq[1]) for p, q in pairs)
            angle = math.atan2(s, c)
        else:                               # pads that share names: try the four quarter turns
            every = [q for spots in ours.values() for q in spots]
            pe = [sum(p[i] for p, _ in wanted) / len(wanted) for i in (0, 1)]
            pq = [sum(q[i] for q in every) / len(every) for i in (0, 1)]
            angle = math.radians(start + 90 * quarter)
        co, si = math.cos(angle), math.sin(angle)
        tx, ty = pq[0] - (co * pe[0] - si * pe[1]), pq[1] - (si * pe[0] + co * pe[1])
        miss = max(min(math.hypot(co * p[0] - si * p[1] + tx - q[0], si * p[0] + co * p[1] + ty - q[1]) for q in spots)
                   for p, spots in wanted)
        if best is None or miss < best[1] - 1e-6:
            best = ((math.degrees(angle) - start) % 360, miss)
        if len(pairs) >= 2:
            break
    return best


def check(folder):
    import pcbnew
    import gen_fab
    with open(os.path.join(folder, "pads.json")) as f:
        library = json.load(f)
    bad = 0
    for name, (where, module) in sorted(gen_fab.BOARDS.items()):
        circ = __import__(module)
        board = pcbnew.LoadBoard(os.path.join(HERE, where, name + ".kicad_pcb"))
        kinds = {}
        for ref, fp in gen_fab.fitted(board, circ).items():
            part = circ.PARTS[ref]
            kinds.setdefault((part.lcsc, part.footprint.split(":")[1]), []).append((part, fp))
        for (lcsc, package), members in sorted(kinds.items()):
            part = members[0][0]
            either = lcsc not in gen_fab.TURN
            want = gen_fab.turn(part)
            line = "%-5s %-10s %-34s %3d x  " % (name, lcsc, package[:34], len(members))
            if lcsc not in library:
                bad += 1
                print(line + "NOT FETCHED")
                continue
            fits = [fit(fp, library[lcsc]["pads"], NAMES.get(lcsc, {})) for _, fp in members]
            if any(f[0] is None for f in fits):
                bad += 1
                print(line + "NO FIT: " + [f[1] for f in fits if f[0] is None][0])
                continue
            turns = sorted(set(round(f[0]) % (180 if either else 360) for f in fits))
            miss = max(f[1] for f in fits)
            ok = turns == [want] and miss < MISS
            bad += not ok
            line += "turn %-6s table %3d%s  worst miss %.2f mm  %s" % (
                "/".join(str(t) for t in turns), want, " (or 180 more)" if either else "", miss, "ok" if ok else "DIFFERENT")
            pins = library[lcsc]["pins"]
            if not either and len(part.pins) <= 3:
                swap = NAMES.get(lcsc, {})
                line += "\n        theirs: %s\n        ours:   %s" % (
                    ", ".join("%s %s" % (swap.get(n, n), pins[n]) for n in sorted(pins, key=lambda n: swap.get(n, n))),
                    ", ".join("%s %s" % (n, part.pins[n]) for n in sorted(part.pins)))
            print(line)
    sys.exit("%d kinds of part do not agree with gen_fab.py" % bad if bad else 0)


if __name__ == "__main__":
    if len(sys.argv) != 3 or sys.argv[1] not in ("fetch", "check"):
        sys.exit(__doc__)
    (fetch if sys.argv[1] == "fetch" else check)(sys.argv[2])
