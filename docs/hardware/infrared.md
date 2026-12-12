# The two optical paths

[Component sheets](../../SOURCES.md#board) · [Peer candidates](peers.md) ·
[Interface standards](../../SOURCES.md#interfaces) ·
[Receiver research](../infrared-research.md) · [Link experiments](../../infrared/README.md)

Stickwalker receives on an **external BPV10NF at G5** and transmits with
the **onboard IR928-6C/F1 at G46**. The stock receiver on G42 is a separate
circuit. The K150 guide's stock reception instructions do not set the
operating distance or sampling method for G5.

## Peer to Stick

The [installation](../../README.md#install-a-release) places the cathode at
G5 and the anode at ground. K150 V0.6 sheet 4 routes CN2 pin 16 through
EXT_GPIO5. S3 TRM ch. 6 maps the pad to GPIO5, RTC_GPIO5, TOUCH5 and
ADC1_CH4. Those functions share a physical node.

Vishay 81503 rev 2.3 pp. 1–3 gives the following inputs.

| Specified conditions | What the sheet gives |
| --- | --- |
| 1 mW/cm², 870 nm, short circuit | 50 µA typical |
| 1 mW/cm², 870 nm, 5 V reverse bias | 55 µA typical reverse light current |
| 1 mW/cm², 940 nm, 5 V reverse bias | 30 µA minimum, 60 µA typical |
| Dark, 0 V, 1 MHz | 11 pF typical junction capacitance |
| 830 nm, 10 V, 50 Ω | 80 ns typical rise and 60 ns typical fall |
| Angular response | Half sensitivity at ±20° |

Use figures 4–7 to relate bias, capacitance, wavelength and angle. The
870 nm row has no stated minimum. The 940 nm minimum belongs to its own
test. Neither the 50 Ω transient measurement nor a fixed capacitance
captures the entire voltage trajectory of an unloaded S3 pad.

**A scale check.** PICO-1 table 3-4 lists 2 pF typical input capacitance,
VIL up to 0.25 VDD and VIH from 0.75 VDD. At 3.3 V the span between
those guaranteed logic regions is 1.65 V. For illustration only, a constant
13 pF (11 + 2) across that span stores 21.45 pC of charge difference.
Removing it over 1.628 µs takes 13.2 µA average net current. This deliberately
omits board and header capacitance, bias dependence, initial voltage,
leakage, ambient charge, pulls and active sampling. It predicts neither
the actual switching point nor a minimum usable signal.

The [node model](../../infrared/README.md#what-the-node-stores) starts with current into
the circuit. During a floating interval the change in stored charge follows
the integral of net current.
Include the effects of driving the pad, releasing it, changing mux and
connecting the sampling circuit. Carry charge and time across observations.
Apply thresholds or conversion only after solving for the node. Two useful
checks are equal integrated charge on an ideal isolated capacitor and a pulse
that falls entirely during active drive.

- GPIO or RMT can timestamp digital transitions only after the input changes
  logic state. Account for sampling, routing, the optional RMT filter and
  buffer service (TRM chs. 6, 37).
- ADC and touch paths require their own acquisition and conversion models
  (ch. 39). Establish loading, acquisition window, rearm, visibility to
  software and data loss before selecting a peripheral.
- For CPU sampling, vary clock, contention and interrupt timing with the
  actual firmware. Keep the exact instruction latency assumptions visible.
  A synthetic movie of ideal samples cannot establish observability.

## Stick to peer

K150 sheets 1, 2 and 4 connect the switched 5 V path to U3, R2 (10 Ω)
and low-side Q1. G46 reaches the gate through R3 (22 Ω), with R1 (10 kΩ)
to ground. [Power control](sticks3.md#power-and-buttons) determines whether
gate activity can produce any light. The companion schematic calls the
rail 5V_VBUS. Distinguish that from detecting a USB host.
The [G46 monitoring experiment](../../infrared/turnaround.md#keeping-a-clock-for-our-own-actions)
separates the digital command, light reaching our own diode and
electrical disturbances at G5.

Everlight DIR-0001718 rev 4 pp. 2–4 identifies the **F1** variant, rank
6-1 on the schematic. At 20 mA the typical peak is 940 nm, forward drop
1.25 V and full half-intensity angle 20° (±10°). The rank table uses
detector current at 4 mA LED drive in a specified test fixture. Its
650–1274 µA range is neither drive current nor radiant intensity in mW/sr.
The sheet specifies 50 mA continuous maximum at 25 °C. It does not establish
the permissible pulse envelope, actual switched current, absolute radiant
intensity or optical turn-off time in this board. Do not extrapolate a
drive recommendation from the 20 mA voltage. Resolve these limits before
selecting a transmit policy.

**Budget the return path separately.** IrPHY v1.4 specifies an 850–900 nm peak.
The [leading Kodenshi candidates](peers.md#which-kodenshi-sheet-applies)
give typical peaks of 875 nm for emission and 880 nm for reception.
Their sheets give no lower bound on gain for the Stick LED at 940 nm.
The HSDL-3208 p. 4 note 11 and HSDL-3209 p. 3 note 3 condition their
receiver specifications on that range and compliant pulses. TFBS4650
p. 5 also specifies 850–900 nm for sensitivity. The Stick LED's typical
940 nm peak is outside it. HSDL-3208's 8.1 µW/cm² in-band figure cannot
become a guaranteed threshold at 940 nm. For the 9 µW/cm² KOI reference,
the [effective intensity](../../infrared/standard.md#what-must-the-stick-send)
needed at 5 cm is 0.225 mW/sr on axis. Any intensity and relative
response with that product give the same input in the linear model.
The same candidate transmits at a typical 875 nm, much closer to the
BPV10NF's 870 nm test point in the other direction.
The [G46 experiment](../../infrared/README.md#what-g46-must-deliver)
computes the required intensity as a function of spectral response.

## Operating conditions

[Nintendo's instructions](../../SOURCES.md#original-equipment-and-software)
(accessory manual §§5–6) place the devices facing each other about 5 cm
apart and ask the player to keep them in place. They caution against
obstructions, sunlight and nearby strong light. Start there and investigate
closer and farther positions. The advice establishes neither a range limit
nor a requirement to maintain communication through movement.

The [original-pair standard](../../infrared/standard.md) sets the
comparison points and separates indoor use from boundary experiments.

For a receiver study, vary signal and background photocurrent, modulation,
noise and pulse timing. Relate those currents to incident light using the
spectrum, direction, window and response of the device being studied.
Two sources of equal visible brightness can put different currents through
the diode. A claim about indoor lighting needs evidence for its infrared
content. Visible flicker alone gives no modulation amplitude at G5.
See the [spectral and angular calculation](../../infrared/illumination.md#what-does-the-diode-face)
for two spectra at equal illuminance and the effect of a facing shadow.

[IrPHY v1.4](../../SOURCES.md#interfaces) Appendix A.1, p. 28, defines
separate interference conditions. A.1 is normative for that standard
unless marked otherwise. Use the [finished-port limits](../../infrared/standard.md#two-ways-to-account-for-loss)
as a reference. Nintendo documents placement and cautions, without
certifying these assemblies against IrPHY.

| Reference condition | Optical stimulus | Where specified |
| --- | --- | --- |
| Sunlight surrogate | Steady 490 µW/cm² from a facing source | At the optical port |
| Incandescent | Overhead tungsten lamps, 1000 lux | Horizontal surface supporting the equipment |
| Fluorescent surrogate | Overhead square wave from 0 to 0.3 µW/cm², swept from 20 to 200 kHz | Horizontal surface supporting the equipment |

Both surrogates specify a peak in 850–900 nm and spectral width below
50 nm. The different reference planes matter. Applying overhead irradiance
directly to a forward-facing detector would assume a different exposure.
Use these as reproducible points of comparison. Supporting a particular
condition in the port needs a separate argument from the original peers.

## What a comparison must preserve

Hold placement and illumination fixed when substituting one endpoint.
Recompute the light reaching **both** receivers. Preserve each unit's
clock, emitter, window, detector and electrical properties through the
exchange. Vary the external diode separately from the board. Keep the
cartridge's [possible write spacings](../protocol.md#what-the-game-asks-the-walker-to-save)
separate until there is evidence to choose between them.

For a point source in the far field, irradiance on a normal surface scales
as radiant intensity divided by squared distance. Even facing devices can
have a lateral offset between emitter and detector. Check whether that
offset changes the conclusion at short range before adding more geometry.
Consider changing illumination or a brief interruption when testing recovery.
An experiment that locates a failure boundary needn't become a condition
for release.

A Stick pair exercises the 940 nm to BPV10NF path. That result cannot
resolve the Nintendo receiver's spectral response. If changing a plausible
response reverses which direction fails first, report both outcomes.
