# The two optical paths

[Component sheets](../../SOURCES.md#board) · [Peer candidates](peers.md) ·
[Interface standards](../../SOURCES.md#interfaces) ·
[Link experiments](../../infrared/README.md)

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

Figures 4–7 relate bias, capacitance, wavelength and angle. PICO-1
table 3-4 gives a typical input capacitance of 2 pF and guarantees
logic levels below 0.25 VDD and above 0.75 VDD. At 3.3 V that leaves
0.825–2.475 V for the transition. [Integrate charge](../../infrared/node.md)
to relate trip point to crossing time. The [compiled experiment](../../infrared/g5.md)
uses the digital input and controls the pulls and output enable separately.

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

At 50 mA, R2 drops 0.495–0.505 V. On a nominal 5 V rail the remaining
4.5 V would have to fall across the LED, switch and supply path. A
3/16 pulse occupies 9.375% of a 56 character and 16.875% of 00. Use
both peak and duty when evaluating a drive policy.

IrPHY specifies an 850–900 nm peak. [The candidate modules](peers.md#which-kodenshi-sheet-applies)
give a typical 875 nm emission peak and 880 nm receiver peak. The
[return budget](../../infrared/standard.md#spectral-leverage) weights the
940 nm F1 spectrum separately. Inbound walker light is close to the
BPV10NF's 870 nm test point.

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
