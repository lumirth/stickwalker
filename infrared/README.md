# From light to a reply

Run `python3 tests/peers.py` offline from the repository root. The
[exchange experiments](../tests/peers/physical.c) connect the
[original walker task and HGSS stand-in](../docs/protocol.md) through
light. The [circuit experiments](../tests/peers/circuit.c) ask which
differences survive at G5. All results below are conditional calculations.

## Where did the bit go?

Consider the [one pulse distinguishing 56 from 57](../docs/infrared-research.md#one-pulse-can-separate-two-explanations).
At a facing 5 cm, take 4 mW/sr, unit transmission, a 1.6 µs pulse with
0.4 µs ramps and a constant 0.055 µA per µW/cm². This gives 160 µW/cm²
at the diode and 14.08 pC per pulse. Start at 3.3 V, float through the
common start pulse, drive high at 4 µs and vary when we release G5. Read
at 15 µs, before the next common pulse. Assume ideal drive, no residual
response, no background, no leakage and the capacitance curve below.

| Release relative to the first data pulse | Extra discharge for 56 | What survives |
| --- | ---: | --- |
| At or before onset | 14.08 pC | 1.32 V versus 3.3 V. A 1.65 V comparator separates them. A 1 V comparator reads both high. |
| 1 µs into the pulse | 7.04 pC | Half the charge difference remains. |
| At or after 2 µs | 0 pC | Identical subsequent voltage for identical future actions and light. |

The last row loses the distinction during drive. In the first row a
digital read can lose it **after** the circuit preserved it. Changing
the decision threshold cannot help in the last row. These release times
use knowledge of pulse phase for diagnosis. A receiver would have to
find that phase for itself.

Even the exact equality depends on the drive model. PICO-1 table 3-4
gives a typical 40 mA high-drive point at 2.64 V with 3.3 V supply.
As a sensitivity check, replace the ideal clamp with a resistor through
that point, 16.5 Ω. At 8.8 µA the largest steady droop is only 145 µV.
This model retains a smaller, nonzero difference at the end of the ramp.
The output curve near the rail and the ability to observe such a small
difference are both unknown.

Doubling intensity to 8 mW/sr exposes another problem. Leaving G5 floating
from the beginning exhausts the modeled reverse bias on the start pulse
alone. Recharging between slots makes the inputs distinguishable again.
The conclusion about clipping depends on how we treat zero bias. Test
forward conduction and recovery before relying on what happens past it.

## What the node stores

[Diode and S3 sources](../docs/hardware/infrared.md#peer-to-stick) ·
[Solver](node.c) · [Operations](node.h)

The state is time and stored charge in pC. Advance it to the next action
with a specified load, retaining the position within the incident light.
For voltage in V, capacitance in pF, conductance in µS and time in µs,

$$
Q(V)=\int_0^V [C_{fixed}+s C_{junction}(v)]\,dv,
\qquad
\frac{dQ}{dt}=G(V_{bias}-V)-I_{background}-k E(t).
$$

- Interpolate differential capacitance between visual readings of BPV10NF
  figure 5 and the 11 pF zero-bias typical. Integrate each linear piece
  and invert the quadratic for voltage. Start with scale one and just
  2 pF fixed pad capacitance. Board, connector and lead contributions
  are open. Scale zero gives a linear capacitor.
- For a floating pad integrate each ramp exactly, splitting at current
  reversals. For a finite pull use fourth-order Runge–Kutta steps no
  longer than one eighth of the shortest RC implied by fixed capacitance.
  A 45 kΩ pull-up is a PICO-1 table 3-4 typical. Infinite conductance
  holds the bias exactly. Clamp stored charge at zero and supply, flagging
  any excursion. A sampling capacitor can connect, equilibrate and leave
  with its share of charge. Actual ADC and touch acquisition remain open.
- The signed background includes leakage. Approximate 875 nm with the
  870 nm, 5 V typical and use the separate 940 nm typical for Stick light.
  Holding either gain constant through discharge is an assumption. The
  model omits carrier tails, noise, hysteresis and peripheral timing.
- Check conservation across sample connection, splitting a ramp and
  equal exposures of different shapes. Compare a linear capacitor against
  the analytic RC solution and repeat the nonlinear pull with 1 ns steps.

From 3.3 V down to 0.825 V the curve needs about **18.25 pC**. A fixed
13 pF would require **32.18 pC**. With the same path and 5.5 mW/sr,
1.5 µs removes 18.15 pC and 1.6 µs removes 19.36 pC. Only the latter
reaches the guaranteed low region in this example. Using the 870 nm
short-circuit proxy of 0.050 instead gives 17.6 pC at 1.6 µs. Adding
2 pF requires another 4.95 pC, enough to miss that region even at 1.8 µs.
The actual GPIO switching point remains unknown.

## What the original peers see

[Candidate parts](../docs/hardware/peers.md#what-is-u5) ·
[IrPHY v1.4](../SOURCES.md#interfaces) · [Optical and serial model](light.c)

Serialize already masked bytes as 115200 baud 8N1. Each zero requests
one pulse. Model symmetric trapezoids starting at the slot boundary,
with width measured at half height. The receiver gets only a sequence
of linear irradiance spans. Gaps are dark. A listen interval starts idle.

| Independent choice at each end | Intensity | Optical width | Decision level | Recovery |
| --- | ---: | ---: | ---: | ---: |
| HSDL-3208 scenario | 8 mW/sr | 1.6 µs | 8.1 µW/cm² | 70 µs |
| KOI-6002A scenario | 3.6 mW/sr | 1.7 µs | 9 µW/cm² | 100 µs |

HSDL-3208 pp. 4–5 give high-power intensity at 50 mA and 25 °C, width
at 1.6 µs TXD, an in-band high input specification and typical latency.
KOI-6002A pp. 1–2 give width at 1.63 µs TXD and maximum latency. For
KOI the intensity and decision level come from **assuming** IrPHY low
power at the limits in tables 3–4. Neither row identifies the installed
part or measures its switching threshold. The trials assume awake units,
0.4 µs ramps and no optical propagation or electronic delay beyond the
threshold crossing and specified model blanking.

A rising crossing after recovery from the last transmitted character
starts an active-low RXD pulse. Ignore other crossings while low. Treat
a steady residual already above threshold as no contrast. Actual ambient
rejection, overload, gain control and wake transients remain open. H8
§14.6.2 accepts even a short pulse as zero. After input inversion, assign
edges to the nearest local slot from the first edge, discard a character
with a pulse in the stop slot and report completion after ten local bits.
Slot phase tolerance, framing recovery and the cartridge UART are
hypotheses. A sweep checks every byte at opposing ±0.87% clock offsets
with 1 and 4 µs RXD widths. A weak slot 1 changes 56 into 57. A probe
80 µs after sending retains five edges with 70 µs recovery and three
with 100 µs.

At 5 cm with unit transmission and no background, all four combinations
reach a shared walker token through FC, FA and F8. The cartridge trial
reads whole ranges at 4, 8 and 24 ms, then varies the optical gap between
the [36 and F4 writes](../docs/protocol.md#what-the-game-asks-the-walker-to-save).
The walker sees completed bytes rounded up to its next simulation unit.
Its task polls on those arrivals and idle watch edges.

**When do two writes become one?** If the last byte of 36 was read
$r$ units after a watch edge, dispatch is due in $5×225-r$ units.
The first byte of F4 takes 640 units after the gap. A pending byte wins
a tie. The first whole-unit gap giving separate handling is therefore
$486-r$ units. Testing both sides for every phase $0…224$ gives **35.54
to 65.92 µs** at the nominal clocks. On the short side the walker sees
one bad checksum and times out. On the long side it finishes with a
clean refusal. This constrains the effect of cartridge buffering while
leaving its actual timing open.

## What G46 must deliver

[Emitter, rail and spectral evidence](../docs/hardware/infrared.md#stick-to-peer)

A disabled rail or gate gives darkness. For an enabled path, vary the
intensity along the ray independently of the gate timing. A nominal
3/16-bit pulse occupies 9.375% of a 56 character across five pulses,
or 16.875% of a 00 character across nine. At 50 mA, R2 alone drops
only 0.495–0.505 V. With a nominal 5 V source the LED, switch and supply
losses would need to account for the remaining ~4.5 V at that current.
The schematic and continuous rating alone cannot establish switched
current, safe duty or radiant intensity. The 6 mm rank fixture gives
no phototransistor calibration.

For intensity $I$ in mW/sr, path transmission $T$ and distance $d$ in
cm, use the far-field approximation $E=1000 I T/d^2$. For a receiver
with effective response $g$ to the F1 spectrum relative to an in-band
reference, the intensity needed to reach decision level $H$ in darkness
is $H d^2/(1000 T g)$. Zero response or transmission prevents detection.
At 5 cm and unit transmission the two rows require **0.2025/g** and
**0.225/g mW/sr**. At 2.1 mW/sr and 10% response one receives the probe
and the other misses. Those inputs deliberately straddle the decision.

How much could the short-wavelength tail matter? Integrate the plotted
F1 spectrum (Everlight rev 4 figure 2, 20 mA, 25 °C) by trapezoids at
10 nm intervals. Try an imaginary receiver with unit sensitivity through
a cutoff and zero above it, normalized to a unit-response reference.
The [experiment](../tests/peers/physical.c) prints the following estimates.

| Assumed cutoff | Fraction of plotted area | HSDL scenario at 5 cm | KOI scenario at 5 cm |
| --- | ---: | ---: | ---: |
| 900 nm | 2.9% | 7.09 mW/sr | 7.88 mW/sr |
| 920 nm | 15.2% | 1.33 mW/sr | 1.48 mW/sr |
| 940 nm | 43.9% | 0.46 mW/sr | 0.51 mW/sr |

Both parts list **peak** sensitivity at 880 nm. Neither supplies this
cutoff or an effective gain for the F1. Even the first row supplies no
guaranteed minimum response. IrPHY's wavelength condition applies to
the peak of the transmitted spectrum. Keep the gain variable.

With 10% response and intensity 10% above each conditional requirement,
the walker answers FA/02 and the DS stand-in answers FA/01. For either
reply, with 50% return transmission, the first pulse removes 14.08 pC
with the HSDL emitter or 6.73 pC with the KOI scenario. The pad starts
ideally precharged. A second Stick illuminated by the 2.1 mW/sr source has
a separate 940 nm response. None of these experiments decodes on a Stick
or establishes the conditions for a successful player exchange.
