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
| Dark, 20 V reverse bias | 0.1 nA typical, 5 nA maximum |
| Dark, 0 V, 1 MHz | 11 pF typical junction capacitance |
| 830 nm, 10 V, 50 Ω | 80 ns typical rise and 60 ns typical fall |
| Angular response | Half sensitivity at ±20° |

Figures 4–7 relate bias, capacitance, wavelength and angle. PICO-1
table 3-4 gives a typical input capacitance of 2 pF and guarantees
logic levels below 0.25 VDD and above 0.75 VDD. At 3.3 V that leaves
0.825–2.475 V for the transition. [Integrate charge](../../infrared/node.md)
to relate trip point to crossing time. The [compiled experiment](../../infrared/g5.md)
uses the digital input and controls the pulls and output enable separately.

### Between flashes

Compare the two clocks set by the same capacitance. A 10 pF node on
a 45 kΩ pull has a 450 ns time constant. On release in darkness,
the [PICO-1 input current limit](https://documentation.espressif.com/esp32-s3-pico-1_datasheet_en.pdf#page=18)
of 50 nA at 3.3 V corresponds to a 66 MΩ shunt and **660 µs**.
Model that leakage to either rail. The [floating-pin check](../../infrared/checks/circuit.c)
starts at the opposite rail and recovers $1 - e^{-1}$ of the span
in one time constant. At the 50 nA limit, a microsecond on a floating
10 pF node can shift its voltage about 5 mV. The [diode's dark
current](https://www.vishay.com/docs/81503/bpv10nf.pdf#page=2)
contributes at most another 0.5 mV on the same scale using the 20 V
rating. Calibration sees both together.

The [assembly comparison](../../infrared/qualify/field.c) also varies
the output driver's strength from half to 1.5 times the 5 mA estimate.
For the diode, compare instantaneous photocurrent with a first-order
response taking 60–100 ns from 10% to 90%. Divide by $\ln 9$ to get
the time constant. Light that ends during recharge can still contribute
charge to the next reading.

## Stick to peer

K150 sheets 1, 2 and 4 connect the switched 5 V path to U3, R2 (10 Ω)
and low-side Q1. G46 reaches the gate through R3 (22 Ω), with R1 (10 kΩ)
to ground. [Power control](sticks3.md#power-and-buttons) determines whether
gate activity can produce any light. The companion schematic calls the
rail 5V_VBUS. Distinguish that from detecting a USB host.
The [G46 monitoring experiment](../../infrared/turnaround.md#keeping-a-clock-for-our-own-actions)
separates the digital command, light reaching our own diode and
electrical disturbances at G5.

### Current and time

Q1 is a switch. R2, the supply and the diode determine instantaneous
current. Solve $V_{bus} = V_F(I) + 10 I$ in volts and amperes. On the
typical curve in Everlight DIR-0001718 rev 4 fig. 3 (100 µs pulses at
1%), read about 1.94, 2.10 and 2.26 V at 200, 300 and 400 mA. For
example, interpolate the last two segments with $V_F ≈ 1.62 + 1.6 I$.
The table neglects switch and wiring losses. Extra series resistance or
sag reduces current. M5Stack quotes 4.88 V at 0.38 A on the expansion
supply in the K150 guide, p. 7.

| Supply | Estimated pulse current | Mean LED input at 5% | Mean R2 loss at 5% |
| ---: | ---: | ---: | ---: |
| 4.50 V | 248 mA | 25 mW | 31 mW |
| 4.88 V | 281 mA | 29 mW | 39 mW |
| 5.00 V | 291 mA | 30 mW | 42 mW |
| 5.50 V | 334 mA | 36 mW | 56 mW |

There is a useful much stronger result. For **any** forward curve,
the LED sees at most $I(V_{bus}-RI) ≤ V_{bus}^2/(4R)$ watts. Even
at 5.5 V with the low 9.9 Ω resistor, 5% duty bounds its mean input
to 38.2 mW across repeated trains. The analogous current ceiling
is 27.8 mA. Compare 75 mW and 50 mA continuous at 25 °C (p. 2).

Mean power and a single burst answer different questions. The earlier
F1 sheet DIR-092-192 p. 3 gives a 1 A peak at 100 µs and 1%.
For short bursts the closer comparison is [M5Stack's example for this
board](https://docs.m5stack.com/en/arduino/m5sticks3/ir_nec). Its
9 ms leader at 38 kHz and 33% duty uses about 2.97 ms of high time,
8.7 µs per pulse. The densest 136-byte Stickwalker packet has 1,224
highs of 1.625 µs each, **1.989 ms in 11.81 ms**. Even a continuous
run of zero bytes uses about 16.85% within that burst.

[Build a complete train](../../main/infrared/transmit.c) and count its
pulses. Allow at least twenty times their total high time from start to
start. A near-empty reply costs little, the densest packet reserves
39.78 ms, and time spent waiting for the partner counts toward cooling.
[The board observer](../../sim/src/optical.rs) checks actual RMT high
levels, durations, spacing and converter power. This operating choice
uses the short-burst example and the mean-power bound together.
Neither Everlight revision tabulates this particular pulse train.

### How much light?

The F1 suffix matters. Use rev 4 pp. 2–4 for the fitted type. At
20 mA the typical peak is 940 nm and full half-intensity angle 20°.
Its rank 6-1 gives **650–1274 µA of detector current** at 4 mA drive
in a 6 mm fixture. Two independent ways to put a scale on the output
are useful here. [Component sheets](../../SOURCES.md#board)

* Use the PT928 as an example detector. Its 0.53–3.41 mA at
  0.555 mW/cm² gives 0.95–6.14 mA per mW/cm². Treat 6 mm as the
  effective distance, divide rank current by that sensitivity and
  multiply by 0.6². This gives 0.038–0.48 mW/sr at 4 mA, or roughly
  **2.7–34** at 280 mA with linear scaling. At this short distance the
  effective planes, detector area and detector type matter a great deal.
  The fixture drawing shows two currents and gives no detector part number.
* The related IR928-6C (CDIR-090-005) has a 6-1 rank of 650–1300 µA in
  the same electrical test. Figures 5–7 show a much brighter possibility,
  about 7.5 mW/sr typical at 20 mA and of order **100** at 280 mA.
  Its package specification, current rating and angular plot differ.

These calculations motivate trying both single-digit and triple-digit
sources. The [board experiment](../../infrared/bench/port.c) uses
16 mW/sr, 100 ns linear edges and half response at the original receiver
as a deliberately modest working point. It prices the consequences of
changing each separately. The [peer modules](peers.md#which-kodenshi-sheet-applies)
peak near 880 nm. Vishay's application note p. 8 describes ordinary
IrDA reception of 930–960 nm signals. The [return budget](../../infrared/standard.md#spectral-leverage)
works backwards to the response needed in each geometry. At a 5 cm
tip gap in the example below, 9 µW/cm² needs only 0.374 mW/sr
**after** spectral weighting, or 2.34% relative response at 16 mW/sr.

## Fitting the BPV10NF

Mark the longer leg near the black rim before cutting. **Leave 6–7 mm
of each leg for the first fit.** Measure from the rim. The
[assembly photos](https://kukas.me/stickwalker/) show roughly 5 mm
after trimming. The extra length leaves room to adjust until the rim
sits against the Stick.

The little widening on each lead gives us a scale along the same axis
as the cut. From the lens tip to the far edge of that widening,
[Vishay’s drawing, p. 4](https://www.vishay.com/docs/81503/bpv10nf.pdf#page=4)
gives 11.9 mm. The tip to the rim measures 8.6 mm. In the
[before and after photo](https://media.kukas.me/i/86ce453f-3b54-4c68-8ef2-1995aecaccaf/image.webp),
the trimmed part spans about 824 pixels, with 708 pixels to the far
edge of the widening. That gives $11.9 × 824/708 - 8.6 ≈ 5.3$ mm
of exposed leg. The [second view](https://media.kukas.me/i/2c3b518a-f29f-4037-b55b-12e98409768a/image.webp)
gives $11.9 × 376/328 - 8.6 ≈ 5.0$ mm. Both drawing dimensions
carry ±0.3 mm, so use the [seated diode](../../crates/sw-desktop/assets/diode-fit.webp)
as the final check.

Use the outermost pair at the clear emitter end of the socket.
The **flat** on the BPV10NF rim identifies the cathode. It goes in
G5, the hole on the screen side of that pair. The marked leg is the
anode and goes in GND, on the back label side.
The label in the [K150 guide, pp. 1 and 12](../../SOURCES.md#board)
shows the same pair as G5 and GND, Hat2 positions 2 and 1. Use the
signal names to cross to the schematic, which numbers CN2 from the
other end. See [Vishay p. 4 and the K150 shell](../../SOURCES.md#board).

## Aim the optics

The shell is 24 mm wide. The 8-column header on 2.54 mm pitch puts
the first column 8.89 mm from center. The emitter aperture runs
from 4.07 to 7.43 mm, centered at 5.75 mm
from the side of the case. Thus the two axes differ by about 2.64 mm
across the header and 3.4 mm in height. Use the center of the header
opening for the diode axis. Its tip projects about 8.6–11.9 mm from
the socket depending on seating. The silicon lies 4.4 mm behind the tip.

**Aim the diode at the other infrared window.** With two Sticks, line
up the diodes. At 5 cm, facing squarely, that gives each Stick 96% of
the light it would receive with the gaps between lenses aligned. Center
the cases instead and that falls to 21%. The diode gives players an
easy landmark on the correct side of the case.

Why compare the gap as well? The lenses are 4.30 mm apart, with
radii of 2.5 and 0.75 mm. The middle of the gap is 3.03 mm from the
diode axis, toward the narrower beam. On the outgoing path the diode
itself can shade the LED. Along the line between them, light from the
near edge of the emitter has just $4.30 - 2.5 - 0.75 = 1.05$ mm of
clearance. A diode seated against the socket has its shoulder
$8.6 - 2.45 = 6.15$ mm above the emitter plane. The first rays hit
that shoulder at $\arctan(1.05/6.15) ≈ 9.7°$. Leave another 3.3 mm of
leg showing and the shadow starts at **6.4°**, well within the LED's
half-intensity angle. Seat it close and keep the ends parallel.

Run `infrared/run aiming`. Each entry below is incident µW/cm² per
axial mW/sr from the left device, using a 10 mm tip projection, smooth
component lobes and 90% transmission per original shell. Apply spectral
response separately. Distance runs from the tip or window on one end
to the tip or window on the other. Both screens face up. The default
aim point for this table is the gap on a Stick and the middle of the
window on an original.

| Facing pair | 2.5 cm gap | 5 cm | 10 cm |
| --- | ---: | ---: | ---: |
| Two originals | 129.6 | 32.40 | 8.10 |
| Original to Stick | 92.50 | 29.38 | 8.18 |
| Stick to original | 65.59 | 24.05 | 7.35 |
| Two Sticks, gaps aligned | 50.76 | 22.05 | 7.43 |
| Two Sticks, domes aligned | 45.55 | 21.17 | 7.33 |
| Two Sticks, cases centered | 0.95 | 4.64 | 4.49 |

Center the cases and each transmitter sits **15.14 mm** across the
header from the opposite receiver. The two offsets from center add.
Bringing the devices closer can make the link worse.

### Aiming by hand

The interesting differences appear off axis. The [geometry](../../infrared/bench/path.c)
rotates the apertures about the player's aim point. Follow rays from
a 1.5 mm circular LED pupil to the other receiver. Count rays that
clear the diode flange, barrel and spherical cap. Compare with the
other extreme of letting every ray through. At 2.824 cm, 9.78° yaw
and one device inverted, [one such placement](../../infrared/bench/standard.c)
has plenty of incoming light but loses most of the return beam when
aimed at the dome. Moving the aim point into the gap increases the
return from 2.37 to 46.13 µW/cm² at the same positioning error.

Try seating the diode without changing the grip. In these two
simulated visits, G5 receives ample light. The walker needs about
9 µW/cm² to see the reply. The last two columns give the effective
irradiance at the walker in µW/cm².

| Study and placement | Distance | Tip above socket | At G5 | As drawn | Seated at 8.6 mm |
| --- | ---: | ---: | ---: | ---: | ---: |
| `dome` 64489106 | 2.75 cm | 11.34 mm | 354.39 | 6.30 | 23.80 |
| `tilt` 64489008 | 4.20 cm | 10.72 mm | 246.50 | 3.89 | 24.94 |

Both players finish with the rim against the socket. The reverse
experiment is just as useful. Leave the diode raised and make its
body transparent to the ray calculation. The walker now gets 41.93
and 49.42 µW/cm² respectively. A stronger receiver on the Stick
would have left the walker in shadow.

Try `infrared/run sights --count 100000`. Compare the light reaching
both receivers to a common 9 µW/cm² before choosing a Stick receiver.
Replace one original at the same position. Use 3.6 mW/sr on the originals
and 8 effective mW/sr on the Stick. Vary tip spacing from 2.5 to 10 cm,
transverse errors up to 5.1 and 3.4 mm, window transmission from 80%
to 100% and pointing error up to 10°. Roll the right device upright or
inverted for yaw, then try continuous roll with the same pointing error
in any direction. Count placements where **only the original pair**
clears the reference in both directions.

| Orientation and fit | Aim at case | Aim at diode | Aim at gap |
| --- | ---: | ---: | ---: |
| Yaw, 8.6–11.9 mm projection | 1,837 | 218 | 0 |
| Any tilt, 8.6–11.9 mm | 978 | 656 | 54 |
| Any tilt, seated at 8.6 mm | 1,105 | 231 | 10 |

All the losses in the last two columns here are on the way **out**.
A weaker partner can reverse that trade. In the [same experiment](../../infrared/qualify/sight.c)
at 5 cm with a 0.9 mW/sr walker, any tilt and a seated diode, aiming
at the gap leaves 28 incoming shortfalls and clears every return.
The gap is a compromise between feeding the receiver and keeping the
diode clear of the outgoing beam. The [exchange tests](../../infrared/standard.md)
follow the light through both circuits, packet decisions and games.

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
