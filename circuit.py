"""A circuit as data: parts, and which net each of their pins is on.

tile_circuit.py and hub_circuit.py each fill one Circuit; the schematic and
board generators read nothing else.  Connections name the pin by number AND,
optionally, by the name the symbol gives it, e.g. ("U2", "3", "IN"); the
schematic generator refuses to run if the symbol disagrees, so a wrong pin
number fails loudly instead of shipping.
"""

# Footprint libraries: KiCad's standard ones, by nickname.
FP_C0402 = "Capacitor_SMD:C_0402_1005Metric"
FP_C0603 = "Capacitor_SMD:C_0603_1608Metric"
FP_C0805 = "Capacitor_SMD:C_0805_2012Metric"
FP_C1206 = "Capacitor_SMD:C_1206_3216Metric"
FP_R0402 = "Resistor_SMD:R_0402_1005Metric"
FP_R0603 = "Resistor_SMD:R_0603_1608Metric"
FP_D_SOD323 = "Diode_SMD:D_SOD-323"
FP_VSSOP8 = "Package_SO:VSSOP-8_2.3x2mm_P0.5mm"      # TI's DCU package

# Parts that both boards carry: what JLCPCB's assembly service stocks for each,
# looked up on 2026-11-28.  part(..., **AT32F405RCT7)
AT32F405RCT7 = dict(lcsc="C47090415", mpn="AT32F405RCT7")       # the 10 x 10 mm LQFP-64
XTAL_12MHZ = dict(lcsc="C9002", mpn="X322512MSB4SI")            # 20 pF load, 10 ppm
TLV75733 = dict(lcsc="C485517", mpn="TLV75733PDBVR")
TPS70933 = dict(lcsc="C89347", mpn="TPS70933DBVR")              # the hub's; looked up on 2026-12-08
BLM18PG221 = dict(lcsc="C80165", mpn="BLM18PG221SN1D")
SMAJ20A = dict(lcsc="C1973957", mpn="SMAJ20A-E3/61")            # Vishay's; 22.2 V at the least before it conducts
SS34 = dict(lcsc="C8678", mpn="SS34")                           # MDD's; 3 A, 40 V, 0.55 V at 3 A
JST_GH_6 = dict(lcsc="C133065", mpn="SM06B-GHS-TB(LF)(SN)")     # JST's own

# The plain capacitors and resistors: what JLCPCB's assembly service stocks
# for each, as (LCSC number, maker's number), looked up on 2026-11-28.  A
# capacitor's value names the least voltage rating the circuit wants; some of
# these are rated higher.  All are "basic" parts there but the ones marked.
STOCK = {
    (FP_C0402, "30p/50V"): ("C107004", "CC0402JRNPO9BN300"),     # C0G; extended
    (FP_C0402, "100p/50V"): ("C1546", "0402CG101J500NT"),       # C0G
    (FP_C0402, "1n/50V"): ("C1523", "0402B102K500NT"),          # X7R
    (FP_C0402, "4.7n/50V"): ("C1538", "0402B472K500NT"),        # X7R
    (FP_C0402, "22n/16V"): ("C1532", "0402B223K500NT"),         # X7R, 50 V
    (FP_C0402, "100n/16V"): ("C1525", "CL05B104KO5NNNC"),       # X7R
    (FP_C0402, "1u/16V"): ("C52923", "CL05A105KA5NQNC"),        # X5R, 25 V
    (FP_C0603, "1u/50V"): ("C15849", "CL10A105KB8NNNC"),        # X5R
    (FP_C0603, "2.2u/10V"): ("C23630", "CL10A225KO8NNNC"),      # X5R, 16 V
    (FP_C0603, "4.7u/10V"): ("C19666", "CL10A475KO8NNNC"),      # X5R, 16 V
    (FP_C0805, "10u/10V"): ("C15850", "CL21A106KAYNNNE"),       # X5R, 25 V
    (FP_C0805, "22u/25V"): ("C45783", "CL21A226MAQNNNE"),       # X5R
    (FP_C1206, "4.7u/50V"): ("C29823", "1206B475K500NT"),       # X7R
    (FP_C1206, "10u/50V"): ("C13585", "CL31A106KBHNNNE"),       # X5R
    (FP_C1206, "47u/10V"): ("C96123", "CL31A476MPHNNNE"),       # X5R
    (FP_R0603, "4.7R"): ("C23164", "0603WAF470KT5E"),           # Uniroyal's, thick film, 1 %, 0.1 W
    # Uniroyal's 0402WGF series: thick film, 1 %, 62.5 mW
    (FP_R0402, "220"): ("C25091", "0402WGF2200TCE"),
    (FP_R0402, "330"): ("C25104", "0402WGF3300TCE"),
    (FP_R0402, "470"): ("C25117", "0402WGF4700TCE"),
    (FP_R0402, "1k"): ("C11702", "0402WGF1001TCE"),
    (FP_R0402, "2k 1%"): ("C4109", "0402WGF2001TCE"),
    (FP_R0402, "3.3k"): ("C25890", "0402WGF3301TCE"),
    (FP_R0402, "3.6k 1%"): ("C25891", "0402WGF3601TCE"),        # extended
    (FP_R0402, "4.7k"): ("C25900", "0402WGF4701TCE"),
    (FP_R0402, "5.1k 1%"): ("C25905", "0402WGF5101TCE"),
    (FP_R0402, "6.65k 1%"): ("C45194", "0402WGF6651TCE"),       # extended
    (FP_R0402, "10k"): ("C25744", "0402WGF1002TCE"),
    (FP_R0402, "12k 1%"): ("C25752", "0402WGF1202TCE"),
    (FP_R0402, "15k 1%"): ("C25756", "0402WGF1502TCE"),
    (FP_R0402, "33k"): ("C25779", "0402WGF3302TCE"),
    (FP_R0402, "34k 1%"): ("C48939", "0402WGF3402TCE"),         # extended
    (FP_R0402, "47k"): ("C25792", "0402WGF4702TCE"),
    (FP_R0402, "56k 1%"): ("C25796", "0402WGF5602TCE"),         # extended, "preferred"
    (FP_R0402, "62k 1%"): ("C37825", "0402WGF6202TCE"),         # extended
    (FP_R0402, "100k"): ("C25741", "0402WGF1003TCE"),
    (FP_R0402, "100k 1%"): ("C25741", "0402WGF1003TCE"),
    (FP_R0402, "226k 1%"): ("C26999", "0402WGF2263TCE"),        # extended
    (FP_R0402, "470k 1%"): ("C25790", "0402WGF4703TCE"),        # extended, "preferred"
}


def _stock(footprint, value):
    lcsc, mpn = STOCK[footprint, value]
    return dict(lcsc=lcsc, mpn=mpn)


class Part:
    def __init__(self, ref, symbol, value, footprint, block, *, lcsc="", mpn="",
                 dnp=False, unit=1):
        self.ref, self.symbol, self.value, self.footprint = ref, symbol, value, footprint
        self.block, self.lcsc, self.mpn, self.dnp, self.unit = block, lcsc, mpn, dnp, unit
        self.pins = {}          # pin number -> net
        self.names = {}         # pin number -> expected pin name (checked)


class Circuit:
    def __init__(self):
        self.parts = {}         # ref -> Part, in the order they were added
        self._counters = {}

    def part(self, prefix, symbol, value, footprint, block, **kw):
        self._counters[prefix] = self._counters.get(prefix, 0) + 1
        p = Part("%s%d" % (prefix, self._counters[prefix]), symbol, value, footprint, block, **kw)
        self.parts[p.ref] = p
        return p

    def connect(self, net, *pins):
        """connect("GND", ("U1", "31", "VSS"), ("C3", "2")) -- name optional."""
        for pin in pins:
            ref, num = pin[0], str(pin[1])
            p = self.parts[ref]
            assert num not in p.pins, "%s.%s connected twice (%s, %s)" % (ref, num, p.pins[num], net)
            p.pins[num] = net
            if len(pin) > 2:
                p.names[num] = pin[2]

    def cap(self, value, net1, net2, block, footprint=FP_C0402, **kw):
        kw = dict(_stock(footprint, value), **kw)
        c = self.part("C", "Device:C", value, footprint, block, **kw)
        self.connect(net1, (c.ref, 1))
        self.connect(net2, (c.ref, 2))
        return c

    def res(self, value, net1, net2, block, footprint=FP_R0402, **kw):
        kw = dict(_stock(footprint, value), **kw)
        r = self.part("R", "Device:R", value, footprint, block, **kw)
        self.connect(net1, (r.ref, 1))
        self.connect(net2, (r.ref, 2))
        return r

    def nets(self):
        """{net: sorted [(ref, pin)]} -- the single connectivity truth."""
        out = {}
        for p in self.parts.values():
            for pin, net in p.pins.items():
                out.setdefault(net, []).append((p.ref, pin))
        return {n: sorted(v) for n, v in sorted(out.items())}

    def summary(self, blocks):
        ns = self.nets()
        print("%d parts (%d DNP), %d nets, %d pin connections"
              % (len(self.parts), sum(p.dnp for p in self.parts.values()), len(ns),
                 sum(len(v) for v in ns.values())))
        single = [n for n, v in ns.items() if len(v) < 2]
        assert not single, "nets with one pin: %s" % single
        bare = [p.ref for p in self.parts.values() if not p.dnp and not (p.lcsc and p.mpn)]
        assert not bare, "parts to be fitted that have no part number: %s" % bare
        for blk in blocks:
            print("  %-6s %d parts" % (blk, sum(p.block == blk for p in self.parts.values())))
