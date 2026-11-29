#!/usr/bin/env python3
"""The silkscreen's lines, as wide as the board house prints them.

KiCad's library footprints draw their outlines 0.12 mm wide.  JLCPCB asks
0.15 mm, and a thinner line may print faint or broken.  widen() makes every
thinner line 0.15 mm, on a footprint or on a whole board; thin() lists what is
still thinner, for gen_fab.py to refuse.

The scripts that put footprints on a board call widen() themselves.  A board
that was made before they did is widened in place:

    ./kpython.sh silk.py hub/hub.kicad_pcb
"""

import sys

import pcbnew

SILK_MIN = 0.15         # mm: JLCPCB's narrowest silkscreen line
LAYERS = (pcbnew.F_SilkS, pcbnew.B_SilkS)
TEXTS = ("PCB_TEXT", "PCB_FIELD", "PCB_TEXTBOX")


def _lines(where):
    """What a footprint or a board prints on the silkscreen: (item, its line's width, a setter for it)."""
    fps = where.GetFootprints() if hasattr(where, "GetFootprints") else [where]
    items = [it for fp in fps for it in list(fp.GraphicalItems()) + list(fp.GetFields())]
    if hasattr(where, "GetDrawings"):
        items += list(where.GetDrawings())
    for it in items:
        if it.GetLayer() not in LAYERS:
            continue
        if it.GetClass() == "PCB_SHAPE":
            if it.GetWidth() > 0:               # 0: a filled shape with no outline
                yield it, it.GetWidth(), it.SetWidth
        elif it.GetClass() in TEXTS and it.IsVisible():
            yield it, it.GetTextThickness(), it.SetTextThickness


def thin(where):
    """The silkscreen items of a footprint or a board whose line is under SILK_MIN."""
    return [it for it, w, _ in _lines(where) if w < pcbnew.FromMM(SILK_MIN)]


def widen(where):
    """Make every thinner silkscreen line of a footprint or a board SILK_MIN wide.  Returns how many."""
    n = 0
    for _, w, set_width in _lines(where):
        if w < pcbnew.FromMM(SILK_MIN):
            set_width(pcbnew.FromMM(SILK_MIN))
            n += 1
    return n


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    board = pcbnew.LoadBoard(sys.argv[1])
    n = widen(board)
    if n:
        pcbnew.SaveBoard(sys.argv[1], board)
    print("%s: %d silkscreen lines widened to %.2f mm" % (sys.argv[1], n, SILK_MIN))
