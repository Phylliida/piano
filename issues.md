# Hub and tile PCB audit

Rechecked the hub and 8 × 5 tile at `31b89ab` against the previous review at `6347d1c`. The startup budget, default PWR policy, and C15 changes check out in the design files and simulations. The remaining risks to attached equipment are short USB overloads, carrying a charger budget across a voltage change, and eFuse surge margin. The cutoff timings below come from the firmware receiving simulated voltage and current samples.

## Changes verified

| Previous finding | Result at `31b89ab` |
|---|---|
| USB startup ignored the current budget for about 140 ms | A simulated 500 mA tile load on Default USB now trips after 40 ms. [Budget check](firmware/core/power.c#L133) |
| PWR powered tiles from an unknown 5 V source by default | Fresh settings use `plain = 0`. The replay kept J3's tile branch off over 6 s, with J2 feeding one tile. [Defaults](firmware/core/notes.c#L5) · [Source eligibility](firmware/core/power.c#L22) |
| The first 1.5 s of PD operation ignored even a known offer | A simulated 1 A load with a 500 mA offer now trips 40 ms after the PD path comes on. Failed I²C reads also expire the cached offer. The power policy retains its copy for a grace period, discussed below. [Budget check](firmware/core/power.c#L133) · [CH224 freshness](firmware/core/ch224.c#L63) |
| U5 input surge margin | The PCB and fabrication files now put a 4.7 µF, 50 V X7R 1206 at C15 across `V_PD` and GND. C12 and C15 total 5.7 µF nominal at J3. The larger capacitor reduces the expected swing. The loaded-short test now includes `V_PD`. [Circuit](hub_circuit.py#L262) · [BOM](hub/fab/hub-bom.csv) · [C15 family data](refs/datasheets/fenghua-general-mlcc.pdf) · [Bring-up](BRINGUP.md#L326) |

The previous TPS70933 wiring, CH224A via relocation and pin-1 mark, and PCB and case port labels are present in this revision. [Hub supply](hub_circuit.py#L111) · [Via routing](route_hub.py#L583) · [Hub tray](cad/hub_tray.stl)

## Findings that affect connected equipment

### 1. USB software cutoff still leaves an overload window

A Default USB port may supply the 500 mA the descriptor requests for the whole device. U6 can limit the tile branch as high as 575 mA, and the hub itself draws an estimated 40 mA. The firmware's Default-current trip point is a reported 391 mA (`450 / 1.15`). TI specifies monitor accuracy for currents starting at 0.5 A and below the programmed limit. The trip point therefore needs measurement on the actual board. The 22 nF `ITIMER` also lets some overloads pass for about 18 ms typical before active limiting. A source can remove VBUS before the software cutoff, rebooting the hub and clearing its fault history. Charger-to-USB fallback can present the whole tile load to J2 for the same window. [U6 circuit](hub_circuit.py#L275) · [USB descriptor](firmware/hub/usb.c#L46) · [Power constants](firmware/core/power.h#L32) · [TI §6.5 and §7.3.5.3](refs/datasheets/tps25947-ti-slvsfc9c.pdf)

The CC downgrade replay still took 52 ms from a 1.5 A to Default advertisement with regular 1 ms updates. Inserting a 20 ms pause after the first lower CC sample increased it to 61 ms against Type-C's 60 ms limit. The power loop can pause for I²C and flash operations. A connector-level hardware limit or a source-selection policy that gates the tile load before a low-budget handoff would address the remaining exposure. [CC and source selection](firmware/core/power.c#L256) · [Flash timing](firmware/hub/main.c#L441) · [I²C timeout](firmware/port/at32f405/i2c.c#L11) · [USB Type-C R2.0 §4.5.2.3 and Tables 4-29/4-31](https://www.usb.org/sites/default/files/USB%20Type-C%20Spec%20R2.0%20-%20August%202019.pdf)

### 2. PWR can apply a current budget from the previous voltage

`keep_offer()` retains the last nonzero current offer for 1 s after it disappears. That allowance applies even when `V_PD` moves to a different voltage above the 4 V presence threshold. The firmware samples `PD_PG` and leaves it out of source eligibility. With a simulated drop from 15 V to 5 V, PG deasserted, and the offer falling from 3 A to zero, J3 stayed enabled for **1,019 ms**. When the same transition coincided with an I²C failure, the CH224A driver's cached reading extended this to **1,320 ms**. Both replays supplied a reported 1.3 A load at 5 V. The final 20 ms came from the source handoff. Invalidate the old budget when the supply changes voltage or loses its contract. Keep the overlap only while the outgoing source is eligible. [Offer retention](firmware/core/power.c#L44) · [Handoff](firmware/core/power.c#L256) · [CH224 offer expiry](firmware/core/ch224.c#L63) · [ADC and PG readout](firmware/hub/main.c#L124)

A source that reaches a higher voltage without supplying a current number can still use the full eFuse limit. A replay with 12 V, no offer, and a reported 1.55 A load ran without a budget fault. This is the documented high-voltage fallback and can exceed the nameplate current of a limited charger. Also, a stored v3 setting of `plain = 500` from the prior revision is still accepted on upgrade. The new default applies to fresh settings. [Fallback policy](firmware/core/power.c#L22) · [Documented limits](firmware/DESIGN.md#L711) · [Store format](firmware/core/store.h#L14) · [Settings load](firmware/core/hub.c#L1032)

### 3. C15 reduces expected ringing and the clamp still permits overvoltage

D1's maximum specified clamp is **32.4 V at 12.3 A**. U5 IN has a **28 V** absolute maximum, and CH224A VHV/VBUS have **32 V** absolute maximum ratings. The C15 family sheet gives nominal value and voltage ratings. The model's effective capacitance at 15 V needs a part-specific curve or measurement. TI's 500 ns short-trip number is typical and specified for `IOUT > 3 × ILIM`, while the comparator threshold is about `2 × ILIM`. The modeled peak therefore cannot bound the full range of hardware. The new test point at C15 is useful. Its positive pad sits about 7.6 mm from the center of U5 IN, so also check at U5's pin and local ground for fast spikes. The under-13 V screen at 9 V supplies a preliminary measurement. The loaded 15 V test is the one to compare directly with U5's rating. [Surge calculation](hub/README.md#L164) · [Loaded fault test](BRINGUP.md#L326) · [TI §6.1, §6.7, and §8.3.1](refs/datasheets/tps25947-ti-slvsfc9c.pdf) · [Vishay SMAJ ratings](refs/datasheets/smaj-vishay.pdf)

C15 is upstream of U5. On shared `VIN`, U6 still has a 21 V `OUT − IN` limit over the full rated temperature range. This matters with J2 unplugged while the charger has been feeding the tiles. The tile's SMAJ20A breakdown starts at 22.2 V at 1 mA. On the negative side, D2's forward drop can reach 0.55 V at 3 A and its cathode is about 14 mm from U5 OUT. TI allows −0.3 V at OUT, or −0.8 V for pulses under 1 µs. Check the two pins at each switch during the relevant short and disconnect tests, with the computer disconnected for fault tests that could overvolt J2. [VIN protection](hub_circuit.py#L283) · [Source-transition tests](BRINGUP.md#L318) · [TI §6.1](refs/datasheets/tps25947-ti-slvsfc9c.pdf) · [SS34 ratings](refs/datasheets/ss32-ss3200.pdf)

## Other open items

- **USB suspend.** The hub continues running its MCU, ADC and clocks, with a predicted draw in the tens of mA against the 2.5 mA default-current suspend limit. A simultaneous suspend and handoff from J2 to J3 also kept J2's tile path enabled for 20 ms in the replay. [Hub main loop](firmware/hub/main.c#L564) · [Handoff](firmware/core/power.c#L256) · [Suspend bring-up](BRINGUP.md#L358)
- **LINK harness.** An open VIN or GND conductor can leave one contact rated 1 A at 26 AWG carrying the entire load. The 220 Ω resistors protect against normal UART contention, and a miswired harness can put 15 V on a data pin. The shared bus retains charge after `power off`. These remain reasons for the documented harness checks and cold mating. [Tile connector](tile_circuit.py#L164) · [Harness limits](pcb/README.md#L372) · [JST GH ratings](refs/datasheets/gh-jst.pdf)
- **Tile bring-up.** Verify the farthest tile's 5 V margin under load and the AP63201's 3.8 V operating floor. For unattended first flash, capture BOOT0 and VDD together during the power cut. C104 must hold BOOT0 high while VDD falls, and the Artery pin has a permanent pull-down. [5 V verification](BRINGUP.md#L306) · [Tile boot circuit](tile_circuit.py#L237) · [Artery Table 36](refs/datasheets/at32f405-at32f402-artery-v2.02.pdf)

## Verification

| KiCad 9.0.6 check | Hub | Tile |
|---|---:|---:|
| ERC violations | 0 | 0 |
| DRC errors | 0 | 0 |
| Unrouted items | 0 | 0 |
| Schematic/PCB parity issues | 0 | 0 |
| Silkscreen warnings | 11 | 73 |

Both BOM and placement CSV pairs regenerated byte for byte. The Gerbers and drill files matched after ignoring creation timestamps. Both ARM builds succeeded, and all 21 power tests and 30 hub tests passed. The additional replays exercised startup, CC downgrade timing, unknown supplies, and a voltage change when the PD offer became invalid. [Power tests](firmware/tests/test_power.c) · [Hub tests](firmware/tests/test_hub.c) · [Datasheet index](refs/datasheets/README.md)
