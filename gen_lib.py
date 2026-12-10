#!/usr/bin/env python3
"""Build the project's own KiCad libraries, pcb/tile.kicad_sym and pcb/tile.pretty.

Everything here is either copied from a working design or derived from a
datasheet, and says which:

  tile:AT32F405RxT7    symbol      copied from HE60 (GPL-3, refs/HE60)
  tile:MT9101ET        symbol      HE60's MT9102ET under the name of the part fitted
                                   here: the same package and pins, less gain
  tile:SK6812MINI-E    symbol      KiCad's LED:SK6812MINI renumbered to the
                                   OPSCO SK6812MINI-E-012 datasheet (sec. 5),
                                   which is the part LCSC sells as C5149201:
                                   1 GND, 2 DIN, 3 VDD, 4 DOUT
  tile:SN74LVC2G132    symbol      drawn here from TI's datasheet SCES547 (DCT
                                   and DCU packages): 1 1A, 2 1B, 3 2Y, 4 GND,
                                   5 2A, 6 2B, 7 1Y, 8 VCC
  tile:MX-1U           footprint   copied from HE60: the switch's two locating pegs
  tile:LED_SK6812MINI-E_Reverse    marbastlib's LED_MX_6028R outline (CERN-OHL-P),
                                   pads renumbered as below

The reverse-mount LED, and why its pads are a mirror image
---------------------------------------------------------
KiCad draws every footprint as seen from the side the part sits on.  This LED
sits under the board and shines up through a hole, so from below you see its
BACK.  The datasheet's top view (looking at the light) is therefore mirrored:

    datasheet top view          this footprint (from below, x mirrored)
      VDD .----. DIN              DIN .----. VDD
          |    |                      |    |
     DOUT '----' GND               GND '----' DOUT
"""

import copy
import os

import kisexp as k
from kisexp import S, Sym

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "pcb")
HE60_SYM = os.path.join(HERE, "refs/HE60/HE60/lib/HE60.kicad_sym")
HE60_FP = os.path.join(HERE, "refs/HE60/HE60/lib/HE60.pretty")
MARBAST_LED = os.path.join(HERE, "refs/marbastlib/footprints/marbastlib-mx.pretty/LED_MX_6028R.kicad_mod")
SYMBOL_DIR = os.environ.get(
    "KICAD9_SYMBOL_DIR",
    "/nix/store/6ayphbhvpaql7s42qnwxpzl731scj0b1-kicad-symbols-e92aabf81d/share/kicad/symbols")

# Pad positions of the reverse-mount LED, from below (see the docstring).
LED_PADS = {"1": (-2.725, 0.75),    # GND
            "2": (-2.725, -0.75),   # DIN
            "3": (2.725, -0.75),    # VDD
            "4": (2.725, 0.75)}     # DOUT


def lib_symbol(path, name):
    tree = k.parse(open(path).read())
    return next(s for s in k.children(tree, "symbol") if s[1] == name)


def set_prop(sym, key, value):
    for p in k.children(sym, "property"):
        if p[1] == key:
            p[2] = value
            return
    raise KeyError(key)


def mt9101et():
    """HE60's symbol of the MT9102ET, named for the MT9101ET."""
    sym = copy.deepcopy(lib_symbol(HE60_SYM, "MT9102ET"))
    for node in k.walk(sym):
        if k.head(node) == "symbol" and isinstance(node[1], str):
            node[1] = node[1].replace("MT9102ET", "MT9101ET")
    set_prop(sym, "Value", "MT9101ET")
    assert sym[1] == "MT9101ET", sym[1]
    return sym


def sk6812mini_e():
    """KiCad's SK6812MINI symbol with the MINI-E's pin numbers and names."""
    sym = copy.deepcopy(lib_symbol(os.path.join(SYMBOL_DIR, "LED.kicad_sym"), "SK6812MINI"))
    renumber = {"DOUT": ("4", "DOUT"), "VSS": ("1", "GND"), "DIN": ("2", "DIN"), "VDD": ("3", "VDD")}
    seen = set()
    for node in k.walk(sym):
        if k.head(node) == "symbol" and isinstance(node[1], str):
            node[1] = node[1].replace("SK6812MINI", "SK6812MINI-E")
        if k.head(node) == "pin":
            name = k.find(node, "name")
            num = k.find(node, "number")
            new_num, new_name = renumber[name[1]]
            num[1], name[1] = new_num, new_name
            seen.add(new_name)
    assert seen == {"GND", "DIN", "VDD", "DOUT"}, seen
    set_prop(sym, "Value", "SK6812MINI-E")
    set_prop(sym, "Footprint", "tile:LED_SK6812MINI-E_Reverse")
    set_prop(sym, "Description", "RGB LED with integrated controller, reverse mount, "
                                 "OPSCO pin numbering (LCSC C5149201)")
    return sym


def lvc2g132():
    """TI's SN74LVC2G132, two NAND gates with Schmitt-trigger inputs, as one box.

    KiCad has no symbol for it.  Its 74LVC2G00 is the same two gates on the same
    pins without the Schmitt triggers, which is checked here, but comes as three
    units, and gen_sch.py places a part as one."""
    name = "SN74LVC2G132"
    left = [("1", "1A", 5.08), ("2", "1B", 2.54), ("5", "2A", -2.54), ("6", "2B", -5.08)]
    right = [("7", "1Y", 3.81), ("3", "2Y", -3.81)]
    units = k.children(lib_symbol(os.path.join(SYMBOL_DIR, "74xGxx.kicad_sym"), "74LVC2G00"), "symbol")
    stock = sorted(sorted((str(p[1]), str(k.find(p, "number")[1])) for p in k.children(u, "pin")) for u in units)
    assert stock == [[], [("input", "1"), ("input", "2"), ("output", "7")],
                     [("input", "5"), ("input", "6"), ("output", "3")],
                     [("power_in", "4"), ("power_in", "8")]], stock

    def effects(hide=False):
        e = S("effects", S("font", S("size", 1.27, 1.27)))
        return e + [S("hide", Sym("yes"))] if hide else e

    def prop(key, value, x=0, y=0, hide=True):
        return S("property", key, value, S("at", x, y, 0), effects(hide))

    def pin(kind, number, pin_name, x, y, angle):
        return S("pin", Sym(kind), Sym("line"), S("at", x, y, angle), S("length", 6.35),
                 S("name", pin_name, effects()), S("number", number, effects()))

    return S(
        "symbol", name, S("exclude_from_sim", Sym("no")), S("in_bom", Sym("yes")), S("on_board", Sym("yes")),
        prop("Reference", "U", 7.62, 10.16, hide=False),
        prop("Value", name, 7.62, -10.16, hide=False),
        prop("Footprint", ""),
        prop("Datasheet", "https://www.ti.com/lit/ds/symlink/sn74lvc2g132.pdf"),
        prop("Description", "Dual 2-input NAND gate with Schmitt-trigger inputs, 1.65 V to 5.5 V"),
        prop("ki_keywords", "Dual Gate NAND Schmitt LVC CMOS"),
        prop("ki_fp_filters", "SSOP* VSSOP*"),
        S("symbol", name + "_0_1",
          S("rectangle", S("start", -3.81, 7.62), S("end", 3.81, -7.62),
            S("stroke", S("width", 0.254), S("type", Sym("default"))), S("fill", S("type", Sym("background"))))),
        S("symbol", name + "_1_1",
          *[pin("input", num, pin_name, -10.16, y, 0) for num, pin_name, y in left],
          *[pin("output", num, pin_name, 10.16, y, 180) for num, pin_name, y in right],
          pin("power_in", "8", "VCC", 0, 13.97, 270),
          pin("power_in", "4", "GND", 0, -13.97, 90)),
        S("embedded_fonts", Sym("no")))


def led_footprint():
    fp = k.parse(open(MARBAST_LED).read())
    fp[1] = "LED_SK6812MINI-E_Reverse"
    pads = k.children(fp, "pad")
    assert len(pads) == 4
    for pad in pads:
        at = k.find(pad, "at")
        x, y = at[1], at[2]
        num = next(n for n, (px, py) in LED_PADS.items() if abs(px - x) < 1e-6 and abs(py - y) < 1e-6)
        pad[1] = num
    assert sorted(p[1] for p in pads) == ["1", "2", "3", "4"]
    for node in list(fp):
        if k.head(node) == "descr":
            node[1] = ("SK6812MINI-E reverse mount, from below: 1 GND, 2 DIN, 3 VDD, 4 DOUT "
                       "(OPSCO numbering). Outline from marbastlib LED_MX_6028R (CERN-OHL-P).")
    for p in k.children(fp, "property"):
        if p[1] == "Value":
            p[2] = "SK6812MINI-E"
    return fp


def main():
    os.makedirs(os.path.join(OUT, "tile.pretty"), exist_ok=True)
    syms = [copy.deepcopy(lib_symbol(HE60_SYM, "AT32F405RxT7")),
            mt9101et(),
            sk6812mini_e(),
            lvc2g132()]
    lib = S("kicad_symbol_lib", S("version", 20241209), S("generator", "tile_gen_lib"),
            S("generator_version", "9.0"), *syms)
    with open(os.path.join(OUT, "tile.kicad_sym"), "w") as fh:
        fh.write(k.dump(lib) + "\n")

    mx = k.parse(open(os.path.join(HE60_FP, "MX-1U.kicad_mod")).read())
    with open(os.path.join(OUT, "tile.pretty", "MX-1U.kicad_mod"), "w") as fh:
        fh.write(k.dump(mx) + "\n")
    with open(os.path.join(OUT, "tile.pretty", "LED_SK6812MINI-E_Reverse.kicad_mod"), "w") as fh:
        fh.write(k.dump(led_footprint()) + "\n")

    # Project library tables, so KiCad's GUI finds the "tile" libraries.
    with open(os.path.join(OUT, "sym-lib-table"), "w") as fh:
        fh.write('(sym_lib_table\n\t(version 7)\n\t(lib (name "tile")(type "KiCad")'
                 '(uri "${KIPRJMOD}/tile.kicad_sym")(options "")(descr "project symbols"))\n)\n')
    with open(os.path.join(OUT, "fp-lib-table"), "w") as fh:
        fh.write('(fp_lib_table\n\t(version 7)\n\t(lib (name "tile")(type "KiCad")'
                 '(uri "${KIPRJMOD}/tile.pretty")(options "")(descr "project footprints"))\n)\n')
    print("wrote pcb/tile.kicad_sym (%d symbols), pcb/tile.pretty (2 footprints), lib tables"
          % len(syms))


if __name__ == "__main__":
    main()
