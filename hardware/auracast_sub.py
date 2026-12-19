"""AuracastSub rev A schematic, as SKiDL code (2026-11-26).

A KW1-style Auracast receiver that screws onto the KEF KC62's Exp port. It runs on the port's 6 V,
joins the TV's Auracast broadcast and drives the port's audio input (pin 1) with mono line audio.

Run:  py -3.13 auracast_sub.py   ->  auracast_sub.net (for the KiCad 10 board script), ERC log

Sources for pin numbers and values (re-check any part you swap):
  nRF54L10-QFAA  pin names from JLCPCB's library record for C44800139 ;
                 circuit = Nordic "Circuit configuration 1 for QFN48 (QFAA)", nRF54L15/L10/L05
                 datasheet, read 2026-11-26. Nordic's designators are given in the comments
                 (L1..L4, C1..C13, FB1, R1, X1, X2). Nordic uses 0201 parts; this board uses 0402
                 ones on JLCPCB's Economic line , so the RF filter may need retuning.
  LM358          dual op-amp, SOIC-8 (OUTA 1, INA- 2, INA+ 3, GND 4, INB+ 5, INB- 6, OUTB 7, VCC 8), the
                 audio output stage since 2026-11-27 (was a PCM5102A DAC; see "audio out" below).
  HT7533-1       Holtek, SOT-89-3 (GND 1, VIN 2 and the tab, VOUT 3), since 2026-11-26 (was an LP2985-33).
  Exp port       measured on a KC62, 2026-11-26: pin 1 = audio in (analog, plays line
                 level), pins 2 and 3 = GND, pin 4 = 6 V that stays on in standby.

LCSC numbers are in the LCSC table at the end (keyed by part value and footprint) for the BOM.
"""

import os

os.environ.setdefault("KICAD10_SYMBOL_DIR", r"C:\Program Files\KiCad\10.0\share\kicad\symbols")

from skidl import (  # noqa: E402
    ERC, KICAD10, SKIDL, TEMPLATE, Net, Part, Pin, generate_netlist, set_default_tool,
)

set_default_tool(KICAD10)

FP_R = "Resistor_SMD:R_0402_1005Metric"
FP_C = "Capacitor_SMD:C_0402_1005Metric"
FP_C0805 = "Capacitor_SMD:C_0805_2012Metric"
FP_L0402 = "Inductor_SMD:L_0402_1005Metric"
FP_L0603 = "Inductor_SMD:L_0603_1608Metric"
FP_LED = "LED_SMD:LED_0603_1608Metric"

_n = {"R": 0, "C": 0, "L": 0, "FB": 0}


def _ref(kind):
    _n[kind] += 1
    return f"{kind}{_n[kind]}"


def R(value, fp=FP_R, ref=None):
    return Part("Device", "R", value=value, footprint=fp, ref=ref or _ref("R"))


def C(value, fp=FP_C, ref=None):
    return Part("Device", "C", value=value, footprint=fp, ref=ref or _ref("C"))


def L(value, fp=FP_L0402, ref=None):
    return Part("Device", "L", value=value, footprint=fp, ref=ref or _ref("L"))


def FB(value, fp=FP_L0402, ref=None):
    return Part("Device", "FerriteBead_Small", value=value, footprint=fp, ref=ref or _ref("FB"))


# ---------------------------------------------------------------- nets
gnd = Net("GND")
vin = Net("VIN_6V")        # Exp pin 4: 6 V from the sub, on in standby too
v3 = Net("+3V3")           # HT7533 output: nRF54L10 VDD (and the PWM pins' high level)
audio = Net("EXP_AUDIO")   # Exp pin 1: the sub's audio input
for n in (gnd, vin, v3):
    n.drive = 3            # POWER drive for ERC

# ---------------------------------------------------------------- J1: the Exp port plug
# The board lies flat over the boss like the KW1 (2026-11-26, after first choosing a standing
# board), screwed to the boss through H1/H2 on 1.0 mm spacers. J1 is a vertical 2x2 0.1" THT header
# (PZ254V-12-4P, C492419) with its body on the underside: fully mated, its body rests on the socket's
# face (1.5 mm below the boss top), which puts the board 1.0 mm above the boss.
# J1's pad numbers ARE the socket's pin numbers (DESIGN.md): build_pcb.py turns J1 until each pad lies
# over its socket pin, seen from outside with the sub upright (wall side left, HPF switch right):
#   top row: 4 (wall), 3 (HPF); bottom row: 2 (wall), 1 (HPF).
j1 = Part("Connector_Generic", "Conn_02x02_Odd_Even", ref="J1", value="Exp plug",
          footprint="Connector_PinHeader_2.54mm:PinHeader_2x02_P2.54mm_Vertical")
j1[1] += audio    # socket pin 1: audio in
j1[2] += gnd      # socket pin 2
j1[3] += gnd      # socket pin 3
j1[4] += vin      # socket pin 4: 6 V

# ---------------------------------------------------------------- 6 V -> 3.3 V
vin & C("10u/25V", FP_C0805, ref="C1") & gnd
vin & C("100n", ref="C2") & gnd
# Holtek HT7533-1 (C14289, a JLCPCB Basic part: no per-type fee), 100 mA, up to 30 V in (distributor
# figure), SOT-89-3. Replaced the LP2985-3.3 (Extended) on 2026-11-26 to cut Extended parts. Pins
# from JLCPCB's EasyEDA record: 1 GND, 2 VIN (and the tab), 3 VOUT. No enable pin and no noise-bypass pin,
# so the LP2985's C3 is gone. Load: the nRF54L10, the DAC and the LED, about 35 mA.
ht_t = Part(name="HT7533-1", tool=SKIDL, dest=TEMPLATE, ref_prefix="U",
            footprint="Package_TO_SOT_SMD:SOT-89-3",
            pins=[Pin(num=n, name=s, func=Pin.funcs.PASSIVE) for n, s in {1: "GND", 2: "VIN", 3: "VOUT"}.items()])
ldo = ht_t(ref="U2", value="HT7533-1")
ldo["VIN"] += vin
ldo["GND"] += gnd
ldo["VOUT"] += v3
v3 & C("10u", ref="C4") & gnd               # output
v3 & C("100n", ref="C5") & gnd

# supply sense: 6 V through 100k/47k into AIN0 (1.92 V at 6 V)
vsense = Net("VIN_SENSE")
vin & R("100k", ref="R1") & vsense
vsense & R("47k", ref="R2") & gnd
vsense & C("10n", ref="C6") & gnd

# ---------------------------------------------------------------- U1: nRF54L10-QFAA (QFN-48)
NRF_PINS = {
    1: "P1.00/XL1", 2: "P1.01/XL2", 3: "P1.02/NFC1", 4: "P1.03/NFC2", 5: "P1.04/AIN0",
    6: "P1.05/AIN1", 7: "P1.06/AIN2", 8: "P1.07/AIN3", 9: "P1.08/EXTREF", 10: "VDD",
    11: "P2.00", 12: "P2.01", 13: "P2.02", 14: "P2.03", 15: "P2.04", 16: "P2.05", 17: "P2.06",
    18: "P2.07/SWO", 19: "P2.08", 20: "P2.09", 21: "P2.10", 22: "VDD", 23: "P0.00", 24: "P0.01",
    25: "SWDIO", 26: "SWDCLK", 27: "P0.02", 28: "P0.03", 29: "P0.04", 30: "nRESET", 31: "ANT",
    32: "VSS_PA", 33: "DECRF", 34: "XC1", 35: "XC2", 36: "VDD", 37: "P1.09", 38: "P1.10",
    39: "P1.11/AIN4", 40: "P1.12/AIN5", 41: "P1.13/AIN6", 42: "P1.14/AIN7", 43: "DECA", 44: "VSS",
    45: "DECD", 46: "DCC", 47: "VDD", 48: "VDD", 49: "EP",
}
nrf_t = Part(name="nRF54L10-QFAA", tool=SKIDL, dest=TEMPLATE, ref_prefix="U",
             footprint="AuracastSub:QFN-48-1EP_6x6mm_P0.4mm_EP4.6x4.6mm_ThermalVias_PasteGaps",   # paste off the vias (make_qfn_paste_footprint.py)
             pins=[Pin(num=n, name=s, func=Pin.funcs.PASSIVE) for n, s in NRF_PINS.items()])
u1 = nrf_t(ref="U1", value="nRF54L10-QFAA")
u1[44] += gnd
u1[49] += gnd

# VDD: Nordic C3 10 uF + C10 100 nF at pins 47/48; C4, C7, C8 100 nF at pins 10, 22, 36
for p in (10, 22, 36, 47, 48):
    u1[p] += v3
v3 & C("10u", ref="C7") & gnd       # Nordic C3, at pins 47/48
v3 & C("100n", ref="C8") & gnd      # Nordic C10, at pins 47/48
v3 & C("100n", ref="C9") & gnd      # Nordic C4, at pin 10
v3 & C("100n", ref="C10") & gnd     # Nordic C7, at pin 22
v3 & C("100n", ref="C11") & gnd     # Nordic C8, at pin 36

# DC/DC: DCC -> 4.7 uH -> DECD (Nordic L1, C1); DECD -> 120 ohm bead -> DECA + DECRF (FB1, C2, C12, C5)
dcc, decd, deca = Net("NRF_DCC"), Net("NRF_DECD"), Net("NRF_DECA")
u1["DCC"] += dcc
u1["DECD"] += decd
u1["DECA"] += deca
u1["DECRF"] += deca
dcc & L("4.7u", FP_L0603, ref="L1") & decd           # Nordic L1, MLZ1608M4R7WT000
decd & C("2.2u", ref="C12") & gnd                    # Nordic C1
decd & FB("120R@100MHz", FP_L0603, ref="FB1") & deca  # Nordic FB1; 0603 Murata BLM18PG121SN1D (Basic) since 2026-11-26
deca & C("2.2u", ref="C13") & gnd                    # Nordic C2
deca & C("10n", ref="C14") & gnd                     # Nordic C12
deca & C("2.2n", ref="C15") & gnd                    # Nordic C5

# 32 MHz crystal on XC1/XC2 (Nordic X2): internal load capacitors, none outside
xc1, xc2 = Net("XC1"), Net("XC2")
u1["XC1"] += xc1
u1["XC2"] += xc2
x2 = Part("Device", "Crystal_GND24", ref="Y1", value="32MHz/8pF",
          footprint="Crystal:Crystal_SMD_2016-4Pin_2.0x1.6mm")
x2[1] += xc1
x2[3] += xc2
x2[2] += gnd
x2[4] += gnd

# 32.768 kHz crystal on P1.00/XL1, P1.01/XL2 (Nordic X1, "optional"): NOT FITTED since 2026-11-26 (cut
# Extended parts). The firmware synthesizes the 32 kHz clock from the 32 MHz crystal (LFSYNT,
# CONFIG_CLOCK_CONTROL_NRF_K32SRC_SYNTH): the dongle never sleeps, so the HFXO runs anyway.
# Rev B (2026-11-28): its empty place Y2 is gone (H2 sits there now, route/kw1_move.py); the pins are left open.
u1[1] += NC
u1[2] += NC

# reset: Nordic R1 1k in series, C13 3.9 pF at the pin; 3.3 pF since 2026-11-26 (FH C1565, a JLCPCB
# "Promotional Extended" part: no per-type fee on Economic assembly)
nreset_pin, nreset = Net("NRF_NRESET_PIN"), Net("NRESET")
u1["nRESET"] += nreset_pin
nreset_pin & C("3.3p", ref="C16") & gnd              # Nordic C13
nreset_pin & R("1k", ref="R3") & nreset              # Nordic R1

# RF: ANT -> 2.7 nH -> A (1.5 pF to VSS_PA only) -> 3.5 nH -> B (2.0 pF, ground on the bottom layer
# only) -> 3.5 nH -> RF50 (0.3 pF). VSS_PA (pin 32) joins the exposed pad (49) under the chip and
# nothing else: its own net. The join is a copper bridge from pad 32 into the exposed pad drawn inside
# U1's footprint, with KiCad's net-tie pad group "32, 49" (build_pcb.py), so nothing else can reach it.
ant, rf_a, rf_b, rf50, vss_pa = Net("NRF_ANT"), Net("RF_A"), Net("RF_B"), Net("RF_50"), Net("VSS_PA")
u1["ANT"] += ant
u1["VSS_PA"] += vss_pa
# Values moved to fee-free JLCPCB parts on 2026-11-26 (a small first build, so the RF
# filter's exact values give way to fewer Extended parts): Sunlord SDCL1005C3N9STDF 3.9 nH (C14033) for
# Nordic's 2.7/3.5/3.5 nH, FH C0G 1.5 pF (C1552) and 2.2 pF (C1559) for 1.5/2.0 pF, all "Promotional
# Extended" (no per-type fee on Economic assembly); Nordic's 0.3 pF has no fee-free part: not fitted.
# Detunes Nordic's network a little (L2 is 44 % high): expect a few dB less range.
ant & L("3.9n", ref="L2") & rf_a                    # Nordic L2 (2.7 nH)
rf_a & C("1.5p", ref="C17") & vss_pa                 # Nordic C6: its ground is pin 32 only
rf_a & L("3.9n", ref="L3") & rf_b                    # Nordic L3 (3.5 nH)
rf_b & C("2.2p", ref="C18") & gnd                    # Nordic C9 (2.0 pF): ground on the bottom layer only
rf_b & L("3.9n", ref="L4") & rf50                    # Nordic L4 (3.5 nH)
rf50 & C("DNP", ref="C19") & gnd                     # Nordic C11 (0.3 pF): not fitted

# antenna tuning pi network, then the antenna. Set by the openEMS model of the dongle on the KC62
# (hw/antenna, DESIGN.md, 2026-11-26): TI's SWRA117D with its meander ANT_TRIM mm shorter (our own
# footprint, hw/make_ifa_footprint.py) and one network for a metal or plastic back plate and free air:
# C20 empty, R4 = 0.6 nH in series, C21 = 6.8 nH to ground. R4 and C21 keep their refs and 0402 land
# patterns so the placement and the routed board stay as they are; they are coils now.
ANT_TRIM = 6.0
ant_feed = Net("ANT_FEED")
rf50 & C("DNP", ref="C20") & gnd                     # shunt at RF50: not fitted
# 2026-11-26 (cut Extended parts): neither coil has a fee-free part, so C21 is not fitted. After the
# board was cut to 54.06 mm (routed v5), the antenna session's chain model (hw/antenna/chain.py: chip ->
# fee-free filter -> this network -> the simulated antenna) picked R4 = 12 pF in series (Basic C1547), one
# network for the metal plate, the plastic plate and free air: within 0.3 dB of Nordic's filter with the
# best pi from any 0402 parts, 0.2-0.5 dB better than 0 ohm (DESIGN.md). R4 keeps its ref and the 0402
# resistor land pattern, so the routed board and the locked RF copper stay as they are.
# Rev C, 2026-11-28 ("Fee-free 2.2 pF + 3.9 nH", fee-free coils for the antenna match): rev C's
# antenna (turned up, simulated as lowrevC) sits at 36.8 - j54 ohm, matched with only JLCPCB's fee-free parts, both
# already on this BOM: R4 = 2.2 pF in series (Promotional C1559), C21 = 3.9 nH to ground (Promotional Sunlord
# SDCL1005 C14033, modelled with its self-resonance). 50-53 % worst / 57-61 % average total efficiency over the BLE
# band against 44 / 54 % with 12 pF. C21 keeps its 0402 capacitor land pattern (antenna_ground.py grounds it).
rf50 & C("2.2p", fp=FP_R, ref="R4") & ant_feed       # series: 2.2 pF (was 12 pF; 0 ohm; the 0.6 nH coil)
ant_feed & L("3.9n", fp=FP_C, ref="C21") & gnd       # shunt: 3.9 nH (was empty; before that the 6.8 nH coil)
ae_t = Part(name="Antenna_IFA", tool=SKIDL, dest=TEMPLATE, ref_prefix="AE",
            footprint=f"AuracastSub:IFA_SWRA117D_T{ANT_TRIM:g}".replace(".", "p"),
            pins=[Pin(num=1, name="FEED", func=Pin.funcs.PASSIVE),
                  Pin(num=2, name="GND", func=Pin.funcs.PASSIVE)])
ae1 = ae_t(ref="AE1", value=f"2.4GHz IFA (TI SWRA117D, -{ANT_TRIM:g} mm)")
ae1["FEED"] += ant_feed
ae1["GND"] += gnd

# SWD: a 1x5 0.1" pin header (XFCN PZ254V-11-05P, C492404, through-hole like J1), for Dupont leads from
# the programmer: a Raspberry Pi Zero W running OpenOCD's GPIO SWD driver (2026-11-26; replaced
# the Tag-Connect TC2030-NL pads, no SWD cable bought). Pins: 1 GND, 2 SWCLK, 3 SWDIO, 4 nRESET,
# 5 +3V3 (reference only: the board is powered from J1 or a bench supply, never from the programmer).
# SWO is not brought out (OpenOCD's GPIO driver has no use for it). Silkscreen the five names.
# Since 2026-11-26 no header is fitted (cut Extended parts): J2 is SparkFun-style locking holes
# (make_lock_header_footprint.py, holes offset 0.127 mm alternately) that grip a loose 1x5 header or the
# Dupont leads' own pins without solder. The footprint is kept out of the BOM and placement files.
swdio, swdclk = Net("SWDIO"), Net("SWDCLK")
u1["SWDIO"] += swdio
u1["SWDCLK"] += swdclk
j2 = Part("Connector_Generic", "Conn_01x05", ref="J2", value="DNP",
          footprint="AuracastSub:PinHeader_1x05_P2.54mm_Lock")
j2[1] += gnd
j2[2] += swdclk
j2[3] += swdio
j2[4] += nreset
j2[5] += v3

# ---------------------------------------------------------------- audio out: PWM + LM358 (2026-11-27)
# The PCM5102A (C107671, $1.49 and a $3.09 Extended fee per order, plus ten support parts) is replaced by the
# nRF54L10's own PWM and one Basic LM358. The sub only plays below about 200 Hz, so a 63.5 kHz PWM with noise shaping in
# firmware has far more resolution than the band needs. Noise design (DESIGN.md "Routed v8"; firmware in
# fw/sink/PORT.md "PWM out (rev A)"):
#  - Two PWM pins, BD-modulated: A carries duty d, B duty 1 - d, both centre-aligned. The output is A - B. At
#    silence A and B are the same waveform, so the carrier and any ripple on the 3.3 V rail (the radio's bursts
#    at the broadcast interval, 33 Hz on the LG TV: right in the sub's band) cancel; what is left is the
#    difference amplifier's mismatch (1 % resistors, about 32 dB) on an already cancelled signal. Muting is the
#    two pins made equal, so it cannot pop.
#  - A passive RC at each pin (4.7k + 10 nF, 3.4 kHz) so the op-amp never sees the edges (op-amps rectify fast
#    edges into low-frequency junk).
#  - LM358 A: difference amplifier, gain 10k / 14.7k = 0.68 (6.6 V p-p differential in, about 4.5 V p-p out),
#    with 10 nF across both 10k legs: a first-order low-pass at 1.6 kHz. A 2.2k pull-down R18 on its output
#    keeps the output stage sourcing (class A) over the whole swing, so it never has to sink (below).
#  - LM358 B: buffers the bias, 6 V through 200k over 100k + 33k = 2.40 V (2026-11-27, order cost: was 100k over
#    47k + 22k = 2.45 V with 2 x 10 uF; doubling the divider lets C37/C38 be 4.7 uF at the same time constant,
#    $0.095 cheaper for 5 boards, and all three resistors are Basic. 220k would be Extended).
#  - Output window (review of routed v8, 2026-11-27, verified): onsemi's LM358 table (Rev. 36): VOH 3.3 V
#    min at VCC 5 V, RL 2k, i.e. VCC - 1.7 V -> 4.3 V on 6 V. At the bottom the 5 mV VOL figure does not apply:
#    it is measured with the load pulling down. Here the load pushes current in (the sub's input through C32
#    and R6, and R13 from INN), and near ground the LM358 sinks only 12 uA min (VO = 200 mV); above that a PNP
#    pull-down stops it about 0.7 V up. So R18 must carry more than the load pushes in: with 2.2k (432 uA at
#    0.95 V, against about 220 uA in from a 10k sub input) the op-amp keeps sourcing down to about 0.6 V. That
#    makes the window about 0.6-4.3 V: 1.90 V above the 2.40 V bias, 1.80 V below; the firmware's full scale is +-1.45 V and its
#    clamp +-1.50 V (fw/sink/src/modules/pwm_dsp.h). Briefly on 2026-11-27 the bias was 2.18 V (R17 10k) on
#    the VOL figure alone; the review showed that clips at the bottom instead, so the bias went back to the
#    middle (now 2.40 V). Filtered by 2 x 4.7 uF from 80k (200k || 133k): about 0.6 s with DC-bias derating
#    (10 V parts at 2.4 V lose less than the old 6.3 V 10 uF at 2.45 V, which gave about 0.45 s), so the 6 V
#    rail's ripple is well down at 33 Hz and the power-up ramp is slow enough that C32 passes only tens of mV
#    of it to the sub. LM358 bias current (250 nA max) x 80k shifts the bias by 20 mV at most.
#  - Then 470 ohm + 100 nF (3.4 kHz) and C32 / R7 as before (pin 1 sees 6 V if the dongle is ever turned round).
#  The carrier ends 80-90 dB down. Output: about 1.03 V rms at full scale (the PCM5102A gave 2.1); the KC62 has
#  its level knob. The LM358 runs from VIN_6V (it needs more than 3.3 V for this swing); R18 adds about 1.1 mA.
pwm_a, pwm_b = Net("PWM_A"), Net("PWM_B")
# P1.06 / P1.07 (pins 7, 8: the old I2S LRCK and SDOUT, next to each other). PWM20 is in the PERI domain like
# I2S20 was, so P1 pins serve it. P1.05 and P1.08 (the old XSMT and SCK) are free.
u1[7] += pwm_a
u1[8] += pwm_b
u1[5] += vsense      # P1.04/AIN0: supply sense

lm_t = Part(name="LM358", tool=SKIDL, dest=TEMPLATE, ref_prefix="U",
            footprint="Package_SO:SOIC-8_3.9x4.9mm_P1.27mm",
            pins=[Pin(num=n, name=s, func=Pin.funcs.PASSIVE) for n, s in {
                1: "OUTA", 2: "INA-", 3: "INA+", 4: "GND", 5: "INB+", 6: "INB-", 7: "OUTB", 8: "VCC"}.items()])
opa = lm_t(ref="U3", value="LM358")      # LM358DR2G C7950 (Basic), pins per ON Semi / TI LM358 SOIC-8
opa["VCC"] += vin
opa["GND"] += gnd
vin & C("100n", ref="C39") & gnd         # at pin 8
vin & C("4.7u/25V", FP_C0805, ref="C40") & gnd   # 4.7 uF since 2026-11-27 (order cost; C1's 10 uF is on the same rail)

pwm_af, pwm_bf = Net("PWM_AF"), Net("PWM_BF")
pwm_a & R("4.7k", ref="R9") & pwm_af
pwm_af & C("10n", ref="C33") & gnd
pwm_b & R("4.7k", ref="R10") & pwm_bf
pwm_bf & C("10n", ref="C34") & gnd

inp, inn, opa_out, vbias = Net("OPA_INP"), Net("OPA_INN"), Net("OPA_OUT"), Net("VBIAS")
opa["INA+"] += inp
opa["INA-"] += inn
opa["OUTA"] += opa_out
pwm_af & R("10k", ref="R11") & inp       # A (duty d) to the non-inverting side
pwm_bf & R("10k", ref="R12") & inn       # B (duty 1 - d) to the inverting side
opa_out & R("10k", ref="R13") & inn      # Rf
opa_out & C("10n", ref="C35") & inn      # Cf: 1.6 kHz
inp & R("10k", ref="R14") & vbias        # Rg, matched to Rf
inp & C("10n", ref="C36") & vbias        # Cg, matched to Cf
opa_out & R("2.2k", ref="R18") & gnd     # class-A pull-down: out-pulls the load so the LM358 never sinks (was 4.7k)

bias_div, bias_mid = Net("BIAS_DIV"), Net("BIAS_MID")
vin & R("200k", ref="R15") & bias_div
bias_div & R("100k", ref="R16") & bias_mid
bias_mid & R("33k", ref="R17") & gnd     # 2.40 V, the middle of the output window (see above)
bias_div & C("4.7u", ref="C37") & gnd    # 2 x 4.7 uF, 10 V parts at 2.40 V (were 10 uF with half the divider)
bias_div & C("4.7u", ref="C38") & gnd
opa["INB+"] += bias_div
opa["INB-"] += vbias                     # follower
opa["OUTB"] += vbias

# output: 470 ohm + 100 nF, then DC blocking (pin 1 sees 6 V if the dongle is ever turned round)
outf = Net("DAC_OUTF")
opa_out & R("470", ref="R6") & outf
outf & C("100n", ref="C31") & gnd
outf & C("4.7u/25V", FP_C0805, ref="C32") & audio
audio & R("100k", ref="R7") & gnd     # holds pin 1's side of the capacitor at 0 V

# ---------------------------------------------------------------- status LED (P2.00, high = on)
led_a, led_drv = Net("LED_A"), Net("LED_DRV")   # named: unnamed nets renumber when parts change
u1[11] += led_drv                        # P2.00 (moved from P1.09, 2026-11-26)
led_drv & R("220", ref="R8") & led_a   # 220 (was 470, review 2026-11-26): about 2 mA from a standard-drive pin, white Vf ~2.7 V
led = Part("Device", "LED", ref="D1", value="white", footprint=FP_LED)
led["A"] += led_a
led["K"] += gnd

# ---------------------------------------------------------------- mounting
# two M3 holes, 21.7 mm apart along the boss, J1 midway between them; no copper (NPTH)
for ref in ("H1", "H2"):
    Part("Mechanical", "MountingHole", ref=ref, footprint="AuracastSub:MountingHole_3.4mm_M3")   # 3.4 mm: slack for the photo-measured spacing

# ---------------------------------------------------------------- BOM: LCSC numbers (JLCPCB, 2026-11-26)
# 2026-11-26 ("That's way too many extended parts"): every part with a Basic or fee-free
# "Promotional Extended" match moved to it (checked on jlcpcb.com that day). Per-type fees are left only on
# the parts with no fee-free match: nRF54L10, J1, the 32 MHz crystal, L1 (Nordic's DC/DC coil); the PCM5102A
# went on 2026-11-27 (PWM + LM358).
LCSC = {
    ("nRF54L10-QFAA", ""): "C44800139", ("LM358", ""): "C7950",   # LM358DR2G, Basic (was PCM5102A C107671)
    ("HT7533-1", ""): "C14289",                                      # Basic (was LP2985-33, C95414)
    ("Exp plug", ""): "C492419",
    ("32MHz/8pF", ""): "C718072",
    ("4.7u", FP_L0603): "C76799",
    ("3.9n", FP_L0402): "C14033", ("3.9n", FP_C): "C14033",          # Promotional (was C113054, C412342); C21 on a C_0402 land
    ("1.5p", FP_C): "C1552", ("2.2p", FP_C): "C1559",                # Promotional (was C76900, C161316)
    ("3.3p", FP_C): "C1565",                                         # Promotional (was 3.9 pF C76907)
    ("120R@100MHz", FP_L0603): "C14709",                             # Basic 0603 (was 0402 C85812)
    ("100n", FP_C): "C1525", ("10n", FP_C): "C15195", ("2.2n", FP_C): "C1531", ("1u", FP_C): "C52923",
    ("2.2u", FP_C): "C12530", ("10u", FP_C): "C15525", ("10u/25V", FP_C0805): "C15850",
    ("4.7u/25V", FP_C0805): "C1779", ("0R", FP_R): "C17168", ("12p", FP_R): "C1547", ("2.2p", FP_R): "C1559", ("470", FP_R): "C25117", ("220", FP_R): "C25091",
    ("1k", FP_R): "C11702", ("47k", FP_R): "C25792", ("100k", FP_R): "C25741",
    ("200k", FP_R): "C25764", ("33k", FP_R): "C25779", ("4.7u", FP_C): "C23733",
    ("4.7k", FP_R): "C25900", ("10k", FP_R): "C25744", ("22k", FP_R): "C25768", ("2.2k", FP_R): "C25879",
    ("white", FP_LED): "C2290",
}

if __name__ == "__main__":
    ERC()
    generate_netlist(file_=os.path.join(os.path.dirname(os.path.abspath(__file__)), "auracast_sub.net"))
