"""The tile's circuit: every part and every connection, as data.

gen_sch.py draws it as a KiCad schematic and gen_pcb.py places it on the
board; both read only this file and tilegeom.py.  Connections name the pin
by number AND by the name the symbol gives it, e.g. ("U2", "3", "IN"), and the
generator refuses to run if the symbol disagrees -- a wrong pin number fails
loudly instead of shipping.

Sources for the choices below (verified against datasheets, 2026-10-11):
  AT32F405 pins / UART muxing   Artery DS_AT32F405_402 V2.02 Tables 5 and 9, RM V2.02 Tables 6-1..6-5
  AP63200 buck                  Diodes DS41326 Rev 3-2, Figures 1/20/21, Tables 1 and 3;
                                "Pulse Frequency Modulation" for where it leaves pulses out
  MT9101ET supply and range     MagnTek MT910X datasheet Rev 2.1, sec. 10: 6.0 mA typ at 3.3 V,
                                1.0 mV/Gs and +-1350 Gs there (sec. 10.5)
  everything else               copied from HE60 (refs/HE60), a fabricated, working board

Blocks
  keys     40 x (Hall sensor + 100n supply cap + 4.7n output cap)
  muxes    5 x 8:1 analog mux, one per key row, sharing 3 select lines
  mcu      AT32F405 + crystal + decoupling + reset/boot + programming pads
  ports    4 x JST GH 6-pin, one per tile edge, each on its own UART
  power    7-20 V in (passed between tiles) -> 3.7 V buck -> 3.3 V LDO; a
           ferrite splits off the analog rail (VDDA + sensors)
  boot     what lets the hub program a blank tile through any of the four
           ports: BOOT0's capacitor, the ROM's third UART tapped onto N and E
           and steered to the one of them that spoke

No LEDs (removed 2026-10-20): a lit keyboard of 10 tiles would need far more
power than one port's 2 A can bring in, and the keys alone fit easily.
"""

import tilegeom as g
from circuit import (Circuit, Part, FP_C0402, FP_C0603, FP_C0805, FP_C1206, FP_R0402,
                     FP_D_SOD323, FP_VSSOP8,
                     AT32F405RCT7, XTAL_12MHZ, TLV75733, BLM18PG221, SMAJ20A, JST_GH_6)

TITLE = "Hex keyboard tile %dx%d" % (g.COLS, g.ROWS)

# The parts-and-connections helper is shared with the hub (circuit.py); the
# switch footprint comes from the project's own "tile" library (tile.pretty).
_circuit = Circuit()
PARTS = _circuit.parts
part, connect, cap, res, nets = (_circuit.part, _circuit.connect, _circuit.cap, _circuit.res,
                                 _circuit.nets)


# --------------------------------------------------------------------- keys ---
# Key n (1-based) is tilegeom.keys()[n-1]: column by column, bottom to top.
# Capacitor values carry their voltage rating, so JLC can't fit a part rated
# too low for its rail ("10u/50V" on the 20 V input, not just "10u").
#
# The sensor is the MT9101ET, the least sensitive of its family: 1.0 mV/Gs at
# 3.3 V, with room for 1350 Gs.  HE60 fits the MT9102ET (1.6 mV/Gs, 850 Gs),
# and so did this board until JLCPCB and LCSC had none of it (2026-12-10).
# The two differ in nothing else: one datasheet, one package, the same pins
# and supply current.  A switch that puts 700 Gs on its sensor at the bottom
# of its travel fits either, and is beyond the 630 Gs of the MT9103ET, of
# which there was plenty.  The firmware scales each key's own swing, so the
# price is a signal five eighths as large against the ADC's steps and noise.
KEYS = g.keys()
for i, c, r, x, y in KEYS:
    n = i + 1
    he = part("HE", "tile:MT9101ET", "MT9101ET", "Package_TO_SOT_SMD:SOT-23-3", "keys",
              lcsc="C2977713", mpn="MT9101ET")
    connect("+3.3VA", (he.ref, 1, "VCC"))
    connect("HE%d" % n, (he.ref, 2, "OUT"))
    connect("GND", (he.ref, 3, "GND"))
    cap("100n/16V", "+3.3VA", "GND", "keys")         # sensor supply
    cap("4.7n/50V", "HE%d" % n, "GND", "keys")       # sensor output, as HE60

# -------------------------------------------------------------------- muxes ---
# Mux m reads key row m.  The three select lines are shared by every mux, so
# one select value reads 5 keys at once.  Which channel reads which column is
# chosen for the copper: every key's track then runs into its mux pin without
# crossing another (route_board.py).  AM4 is turned a quarter turn, because U1
# and the W and E ports crowd its band, so it has an order of its own.  The
# firmware reads key (column c, row m) at select value CHANNEL_OF_COL[m][c].
CHANNEL_PINS = ["13", "14", "15", "12", "1", "5", "2", "4"]   # 4051 A0..A7
CHANNEL_OF_COL = {m: [6, 7, 4, 5, 2, 3, 1, 0] for m in range(g.ROWS)}
CHANNEL_OF_COL[3] = [0, 1, 3, 2, 5, 4, 7, 6]
assert g.COLS <= 8 and all(sorted(v) == list(range(8)) for v in CHANNEL_OF_COL.values())
for m in range(g.ROWS):
    am = part("AM", "74xx:74HC4051", "SN74LV4051A", "Package_SO:TSSOP-16_4.4x5mm_P0.65mm", "muxes",
              lcsc="C7793", mpn="SN74LV4051APWR")
    connect("+3.3VA", (am.ref, 16, "VCC"))
    connect("GND", (am.ref, 8, "GND"), (am.ref, 7, "VEE"), (am.ref, 6, "~{E}"))
    connect("MUX_S0", (am.ref, 11, "S0"))
    connect("MUX_S1", (am.ref, 10, "S1"))
    connect("MUX_S2", (am.ref, 9, "S2"))
    connect("MUX_OUT%d" % (m + 1), (am.ref, 3, "A"))
    for c in range(g.COLS):
        key = next(k for k in KEYS if k[1] == c and k[2] == m)
        ch = CHANNEL_OF_COL[m][c]
        connect("HE%d" % (key[0] + 1), (am.ref, CHANNEL_PINS[ch], "A%d" % ch))
    cap("100n/16V", "+3.3VA", "GND", "muxes")

# ---------------------------------------------------------------------- mcu ---
# Lock the exact part: an AT32F402 fits the same footprint with different pins.
U1 = part("U", "tile:AT32F405RxT7", "AT32F405RCT7", "Package_QFP:LQFP-64_10x10mm_P0.5mm", "mcu",
          **AT32F405RCT7)
connect("+3V3", (U1.ref, 1, "VDD"), (U1.ref, 36, "VDD"), (U1.ref, 64, "VDD"))
connect("GND", (U1.ref, 31, "VSS"), (U1.ref, 63, "VSS"), (U1.ref, 12, "VSSA"))
# VDDA must sit within 50 mV of VDD (DS Tables 10 and 15), so both come from
# one regulator; VDDA and the sensors take it through a ferrite (see power).
# The sensors share VDDA, so readings stay ratiometric, as on HE60.
connect("+3.3VA", (U1.ref, 13, "VDDA"))
connect("HEXT_IN", (U1.ref, 5, "PF0/HEXT_IN"))
connect("HEXT_OUT", (U1.ref, 6, "PF1/HEXT_OUT"))
connect("NRST", (U1.ref, 7, "NRST"))
connect("OTGHS_R", (U1.ref, 33, "OTGHS1_R"))     # DS Table 9 note 5: 12k 1% to GND
# Signal pins are picked for the copper (route_board.py), among the pins that
# can do the job (DS Table 9).  The three selects and MUX_OUT4 leave U1's top
# side side by side, straight into AM4 next to it; the other four mux outputs
# come up the middle of the board on the front and drop onto PA4-PA7 under U1.
SELECT_PINS = [("26", "PB0"), ("25", "PC5"), ("24", "PC4")]         # MUX_S0, S1, S2
for i, pin in enumerate(SELECT_PINS):
    connect("MUX_S%d" % i, (U1.ref,) + pin)
# MUX_OUT1..5 -> ADC1_IN4, IN5, IN6, IN9, IN7 (IN0-7 = PA0-7, IN8/9 = PB0/1, IN10-15 = PC0-5)
ADC_PINS = [("20", "PA4"), ("21", "PA5"), ("22", "PA6"), ("27", "PB1"), ("23", "PA7")]
ADC_CHANNEL = [4, 5, 6, 9, 7]
for m in range(g.ROWS):
    connect("MUX_OUT%d" % (m + 1), (U1.ref,) + ADC_PINS[m])
# One UART per edge, (TX, RX), each on the side of U1 its port is on.  W and S
# are also UARTs the ROM bootloader listens on (DS Table 5: USART2 PA2/PA3,
# USART3 PC10/PC11); N and E reach its third one through the tap in the boot
# block.  The IOMUX number of each pin is in RM chapter 6.
UARTS = {"W": (("16", "PA2"), ("17", "PA3")),       # USART2
         "N": (("37", "PC6"), ("38", "PC7")),       # USART6
         "E": (("39", "PC8"), ("40", "PC9")),       # UART8
         "S": (("51", "PC10"), ("52", "PC11"))}     # USART3
for edge, (tx, rx) in UARTS.items():
    connect("%s_TX" % edge, (U1.ref,) + tx)
    connect("%s_RX" % edge, (U1.ref,) + rx)
connect("SWDIO", (U1.ref, 46, "PA13"))
connect("SWCLK", (U1.ref, 49, "PA14"))
connect("BOOT0", (U1.ref, 60, "PF11/BOOT0"))
connect("ROM_TX", (U1.ref, 42, "PA9"))           # USART1, the ROM's; a program holds it high: see boot
connect("ROM_RX", (U1.ref, 43, "PA10"))
connect("PA11_PD", (U1.ref, 44, "PA11"))
connect("PA12_PD", (U1.ref, 45, "PA12"))
for _ in range(3):
    cap("100n/16V", "+3V3", "GND", "mcu")            # one per VDD pin
cap("4.7u/10V", "+3V3", "GND", "mcu", footprint=FP_C0603)
cap("100n/16V", "+3.3VA", "GND", "mcu")              # VDDA
cap("1u/16V", "+3.3VA", "GND", "mcu")
cap("100n/16V", "NRST", "GND", "mcu")                # DS Fig. 19
res("330", "BOOT0", "BOOT_C", "mcu")                 # to BOOT0's capacitor: see boot
# Errata ES0011 1.5.2: left to themselves PA11 and PA12 are pulled to VDD from
# inside, by a few uA; the cure is a pull-down of 200k or less.  The datasheet
# (table 36) allows these two pins 15 uA, which across 100k is 1.5 V: neither
# high nor low for the ROM, which listens for USB on them.  10k: 0.15 V.
res("10k", "PA11_PD", "GND", "mcu")
res("10k", "PA12_PD", "GND", "mcu")
res("12k 1%", "OTGHS_R", "GND", "mcu")               # USB PHY bias, even unused
Y1 = part("Y", "Device:Crystal_GND24", "12MHz", "Crystal:Crystal_SMD_3225-4Pin_3.2x2.5mm", "mcu",
          **XTAL_12MHZ)
connect("HEXT_IN", (Y1.ref, 1))
connect("HEXT_OUT", (Y1.ref, 3))
connect("GND", (Y1.ref, 2), (Y1.ref, 4))
cap("30p/50V", "HEXT_IN", "GND", "mcu")              # HE60's values; crystal CL = 20 pF
cap("30p/50V", "HEXT_OUT", "GND", "mcu")
# Programming: SWD plus BOOT (bridge to 3V3 and switch on to start the ROM
# bootloader by hand; bridge to GND to keep it from starting, e.g. while a
# debugger holds the chip).  The BOOT pad is on the capacitor's side of the
# 330R, not on the pin: a running program holds the pin low, and a bridge to
# 3V3 then costs 10 mA instead of shorting the pin.
# SMD pads on the back, reached with the cover off: a through-hole header
# would sit under the switches and is taller than the 5 mm under the board.
# The pads are in the order their tracks leave U1, so none of them cross.
DBG = part("J", "Connector_Generic:Conn_01x06", "SWD",
           "Connector_PinHeader_2.54mm:PinHeader_1x06_P2.54mm_Vertical_SMD_Pin1Left", "mcu", dnp=True)
for pin, net in enumerate(["+3V3", "BOOT_C", "SWCLK", "NRST", "SWDIO", "GND"], 1):
    connect(net, (DBG.ref, pin))

# -------------------------------------------------------------------- ports ---
# JST GH 6-pin: 1 VIN, 2 GND, 3 data A, 4 data B, 5 GND, 6 VIN.  Power is
# symmetric, so even a pin-reversed cable can never short VIN to GND, and a
# GND wire separates each data wire from VIN, so a crushed cable can only short
# data to ground.  A reversed cable swaps the data pins, which the USART's
# TRPSWAP bit undoes in firmware; the 220R series resistors limit the current
# while two TX pins briefly face each other during that detection.
PORT_PINS = {"1": "VIN", "2": "GND", "5": "GND", "6": "VIN", "MP": "GND"}
PORT = {}
for edge in ("E", "N", "W", "S"):
    j = part("J", "Connector_Generic_MountingPin:Conn_01x06_MountingPin", "PORT_%s" % edge,
             "Connector_JST:JST_GH_SM06B-GHS-TB_1x06-1MP_P1.25mm_Horizontal", "ports",
             **JST_GH_6)
    PORT[edge] = j.ref
    for pin, net in PORT_PINS.items():
        connect(net, (j.ref, pin))
    connect("%s_A" % edge, (j.ref, 3))
    connect("%s_B" % edge, (j.ref, 4))
    res("220", "%s_TX" % edge, "%s_A" % edge, "ports")
    res("220", "%s_RX" % edge, "%s_B" % edge, "ports")

# -------------------------------------------------------------------- power ---
# VIN 7-20 V arrives on any port and leaves on the others.  SMAJ20A clamps
# below the buck's 35 V absolute maximum (a 24 V TVS clamps at 38.9 V).
#
# Why two stages for 3.3 V: the 40 sensors draw 6.0 mA each (MT910X datasheet,
# 3.3 V), 240-280 mA in all.  An LDO straight from 5 V would burn ~0.45 W in a
# SOT-23 next to the sensors, inside a PLA case.  So a buck first steps VIN
# down to 3.7 V, and the LDO only drops 0.4 V (~0.15 W) to a quiet 3.3 V.
#
# The buck is the AP63200.  The board was drawn for the AP63201, the variant
# that stays in PWM at every load, and JLCPCB and LCSC had none of it
# (2026-12-10).  The two share the datasheet (Diodes DS41326), the pins, the
# 0.8 V reference, the 500 kHz and Table 1.  The difference: the AP63200 does
# not take its coil's peak current below 450 mA, and leaves pulses out when
# the load asks for less.  With 10 uH the coil's current swings by
# 3.72 V x (1 - 3.72 V / VIN) / (10 uH x 500 kHz): 0.56 A at 15 V in, 0.19 A
# at 5 V.  A tile's 0.3 A or so then peaks near 0.58 A from 15 V and near
# 0.4 A from 5 V.  So from about 6.5 V up it runs as the AP63201 would, at
# a fixed 500 kHz, and on a computer's 5 V it leaves out a pulse now and
# then, which puts slower ripple on +3V7.  U3 and FB1 stand between that and
# the sensors; what they let through is for the bench (BRINGUP.md, step 3).
D1 = part("D", "Diode:SMAJ20A", "SMAJ20A", "Diode_SMD:D_SMA", "power", **SMAJ20A)
# KiCad names this unidirectional TVS's pins A1/A2.  Pin 1 is the cathode: it
# is the bar side of the symbol drawing, and pad 1 (the band) of D_SMA.
connect("VIN", (D1.ref, 1, "A1"))
connect("GND", (D1.ref, 2, "A2"))
U2 = part("U", "Regulator_Switching:AP63200WU", "AP63200WU-7", "Package_TO_SOT_SMD:TSOT-23-6", "power",
          lcsc="C2071868", mpn="AP63200WU-7")
connect("FB", (U2.ref, 1, "FB"))
connect("VIN", (U2.ref, 2, "EN"), (U2.ref, 3, "IN"))
connect("GND", (U2.ref, 4, "GND"))
connect("SW", (U2.ref, 5, "SW"))
connect("BST", (U2.ref, 6, "BST"))
BUCK_CIN = cap("10u/50V", "VIN", "GND", "power", footprint=FP_C1206)
cap("100n/16V", "BST", "SW", "power")
# Vout = 0.8 V x (1 + R1/R2) = 0.8 x (1 + 226/62) = 3.72 V.  R2 = 62k and the
# 100p feed-forward cap across R1 are the datasheet's Table 1 values.
res("226k 1%", "+3V7", "FB", "power")
res("62k 1%", "FB", "GND", "power")
cap("100p/50V", "+3V7", "FB", "power")
L1 = part("L", "Device:L", "10u", "Inductor_SMD:L_Changjiang_FNR4030S", "power",
          lcsc="C167879", mpn="FNR4030S100MT")    # Table 1: 6.8u at 3.3 V, 10u at 5 V; load ~0.4 A
connect("SW", (L1.ref, 1))
connect("+3V7", (L1.ref, 2))
cap("22u/25V", "+3V7", "GND", "power", footprint=FP_C0805)
cap("22u/25V", "+3V7", "GND", "power", footprint=FP_C0805)
U3 = part("U", "Regulator_Linear:TLV75733PDBV", "TLV75733PDBV", "Package_TO_SOT_SMD:SOT-23-5", "power",
          **TLV75733)
connect("+3V7", (U3.ref, 1, "IN"), (U3.ref, 3, "EN"))
connect("GND", (U3.ref, 2, "GND"))
connect("+3V3", (U3.ref, 5, "OUT"))
cap("1u/16V", "+3V7", "GND", "power")
cap("2.2u/10V", "+3V3", "GND", "power", footprint=FP_C0603)
cap("10u/10V", "+3V3", "GND", "power", footprint=FP_C0805)
# The analog rail: the same 3.3 V through a ferrite, so VDDA tracks VDD
# (0.1 ohm at most x 0.28 A = 28 mV, of the 50 mV that DS Table 10 allows)
# while the MCU's switching noise stays out.
FB1 = part("FB", "Device:FerriteBead", "BLM18PG221SN1D", "Inductor_SMD:L_0603_1608Metric", "power",
           **BLM18PG221)
connect("+3V3", (FB1.ref, 1))
connect("+3.3VA", (FB1.ref, 2))
cap("10u/10V", "+3.3VA", "GND", "power", footprint=FP_C0805)

# --------------------------------------------------------------------- boot ---
# A blank tile gets its first program from the hub, through whichever port its
# cable is in (firmware/DESIGN.md).  The chip's ROM bootloader takes it, and
# needs three things from the board.  All values here are worked out from the
# datasheet (DS Table 36, notes on pin 60) and have not been tried on a board.
#
# 1. BOOT0 high at a reset, with nothing to press.  BOOT0 sits on a capacitor
#    that +3V3 charges through 10k.  Every program of ours drives the pin
#    (PF11) low from its first instructions and keeps it there, so under a
#    programmed chip the capacitor stays empty (0.1 V; 0.3 mA flows).  A blank
#    chip leaves the pin floating: the capacitor charges to 2.6 V or more
#    within two seconds (the pin's own pull-down, 65-130k, sets the level;
#    BOOT0 reads high from 1.82 V).  The hub then cuts the tiles' power for
#    0.3 s, and the chip starts again with BOOT0 high, in its ROM.
#    The diode keeps the capacitor from emptying into the dead rail meanwhile:
#    only the pin's pull-down drains it, with a time constant of 3 s (half
#    that if the capacitor has lost half its value to its DC bias).  It must
#    be a small-signal Schottky: a power Schottky leaks as much as the
#    pull-down takes.  The 330R limits what the pin switches when it first
#    pulls a charged capacitor low (8 mA).
BAT54WS = dict(lcsc="C699104", mpn="BAT54WS")
BOOT_D = part("D", "Device:D_Schottky", "BAT54WS", FP_D_SOD323, "boot", **BAT54WS)
connect("+3V3", (BOOT_D.ref, 2, "A"))
connect("BOOT_D", (BOOT_D.ref, 1, "K"))
res("10k", "BOOT_D", "BOOT_C", "boot")
BOOT_CAP = cap("47u/10V", "BOOT_C", "GND", "boot", footprint=FP_C1206)       # X5R
# 2. A UART the ROM knows on every port.  It listens on USART1 (PA9 TX, PA10
#    RX), USART2 and USART3; the last two are the W and S ports' own pins, but
#    N and E have UARTs it does not know.  So USART1, which no program of ours
#    uses, is tapped onto both.  PA10 hears N's and E's RX lines through a
#    diode each: either line low pulls it low, 10k pulls it up.  PA9 reaches
#    their TX lines through 4.7k each, but not directly: see 4.  The ROM has
#    no way to swap its two pins, so whoever programs a blank tile tries both
#    ways round, as it does for a reversed cable anyway.
ROM_TAP = ("N", "E")
for edge in ROM_TAP:
    d = part("D", "Device:D_Schottky", "BAT54WS", FP_D_SOD323, "boot", **BAT54WS)
    connect("ROM_RX", (d.ref, 2, "A"))
    connect("%s_RX" % edge, (d.ref, 1, "K"))
    res("4.7k", "ROM_TX_%s" % edge, "%s_TX" % edge, "boot")
res("10k", "ROM_RX", "+3V3", "boot")
# 3. Quiet pins while the ROM waits.  It takes the first of its interfaces that
#    shows a start bit and then hears no other until the next reset (Artery
#    FAQ0122, PM0007), and a blank chip pulls no pin up: so its RX pins on W
#    and S get a pull-up for when nothing is plugged in there (100k is the
#    ROM manual's own figure).  The mux select lines float too, and the mux
#    outputs are the pins of the ROM's SPI: pull-downs hold the muxes on one
#    key each, so those pins see a steady level as long as no key is pressed.
for net in ("W_RX", "S_RX"):
    res("100k", net, "+3V3", "boot")
for i in range(3):
    res("100k", "MUX_S%d" % i, "GND", "boot")
# 4. The ROM's answer, to the port that asked and to no other.  If PA9 fed both
#    TX lines, a tile being programmed through N would send every answer out
#    of E as well, and over a cable that crosses the data wires a blank
#    neighbour there would take it for its own first byte.  The ROM manuals do
#    not promise that a ROM which hears a wrong first byte stays silent (it
#    sets a wrong baud rate and acknowledges), so that neighbour could talk
#    into the programming.  And a blank chip's PA9 floats until its ROM has
#    been called: the two TX lines would be joined through 9.4k meanwhile.
#    So two small gates steer it.  U4, two NAND gates wired as a latch,
#    remembers which of the two RX lines was low last: TAP_E is high if it was
#    E's.  (Both low at once, which no caller does: both outputs high, E
#    wins.)  Schmitt-trigger inputs, because an RX line with nothing plugged
#    in rises as slowly as its pull-up lets it.  U5, a 2-to-4 decoder, pulls
#    one output low while PA9 is low: Y2 if TAP_E is high, Y0 if it is low.
#    With PA9 high both are high, whatever the latch does, so the port that
#    did not ask sees a 4.7k pull-up on its TX line and nothing else, and so
#    do both ports of a tile that runs its program (it drives PA9 high).
#    The latch starts either way round, which does not matter: the ROM says
#    nothing before a byte has reached it, and that byte has set the latch.
#    100k holds PA9's line high while the pin floats.  The 47k pull-ups keep
#    an RX line with nothing plugged in high: without them the reverse
#    leakage of its diode would pull it down whenever the other line is low,
#    and the latch would turn to the empty port in the middle of a byte.
#    Which gate takes which line, and which decoder input takes PA9, is as
#    the board's tracks want it (route_board.py, boot): the latch is the same
#    either way round, and the decoder's two inputs are alike.
#    (These parts come last here so that the ones above keep their numbers.)
TAP_LATCH = part("U", "tile:SN74LVC2G132", "SN74LVC2G132", FP_VSSOP8, "boot",
                 lcsc="C130201", mpn="SN74LVC2G132DCUR")
connect("E_RX", (TAP_LATCH.ref, 1, "1A"))
connect("TAP_N", (TAP_LATCH.ref, 2, "1B"), (TAP_LATCH.ref, 3, "2Y"))
connect("N_RX", (TAP_LATCH.ref, 5, "2A"))
connect("TAP_E", (TAP_LATCH.ref, 6, "2B"), (TAP_LATCH.ref, 7, "1Y"))
TAP_SEL = part("U", "74xGxx:74LVC1G139", "SN74LVC1G139", FP_VSSOP8, "boot",
               lcsc="C153798", mpn="SN74LVC1G139DCUR")
connect("ROM_TX", (TAP_SEL.ref, 1, "A"))
connect("TAP_E", (TAP_SEL.ref, 2, "B"))
connect("ROM_TX_E", (TAP_SEL.ref, 5, "Y2"))
connect("ROM_TX_N", (TAP_SEL.ref, 7, "Y0"))        # Y1 and Y3 (PA9 high) stay open
for u in (TAP_LATCH, TAP_SEL):
    connect("+3V3", (u.ref, 8, "VCC"))
    connect("GND", (u.ref, 4, "GND"))
res("100k", "ROM_TX", "+3V3", "boot")
for edge in ROM_TAP:
    res("47k", "%s_RX" % edge, "+3V3", "boot")
for u in (TAP_LATCH, TAP_SEL):
    cap("100n/16V", "+3V3", "GND", "boot")

# Nets driven only through a passive part (an inductor, a ferrite) or a
# connector: KiCad's ERC needs a PWR_FLAG to accept that they are powered.
PWR_FLAG_NETS = ["VIN", "GND", "+3V7", "+3.3VA"]

# Switches have no circuit: footprint-only on the board (see gen_pcb.py).


if __name__ == "__main__":
    _circuit.summary(("keys", "muxes", "mcu", "ports", "power", "boot"))
