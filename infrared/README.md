# From light to a reply

Start with [what we favor in a receiver and why](design.md).

## How to reason about a receiver

1. [What can the original pair do?](standard.md) Compare both directions
   of an exchange. [Where the light comes from](illumination.md) explains
   why two seemingly similar rooms can call for different measurements.
2. [What does the node store?](#what-the-node-stores) Follow charge through
   a reset, then ask [which differences reach software](g5.md).
3. [Where should the threshold fall?](headroom.md) Distinguish physical
   margin from what [the Stick can establish](placement.md) by changing
   one electrical action at a time.
4. [When does silence mean a blank bit?](phase.md) Use [quiet gaps](illumination.md#quiet-without-knowing-the-message)
   to infer the baseline and [both edges](edges.md) to bound visibility.
   Ask which [competing messages](joint.md) still explain the readings.
5. [What survives our turn to speak?](turnaround.md) Follow a conversation
   through shadow, switching, recovery and the first incoming flash.
6. [What can we know before answering?](conversation.md) Bring the
   measurements together through a trade and find the small amount
   of history that can settle a whole transmission.

## Reproduce the evidence

Run from the repository root. Only the spectrum calculation below
needs the [source cache](../SOURCES.md).

| Command | What it tests |
| --- | --- |
| `python3 tools/ambient.py` | [Spectrum, direction, background and crossing time](illumination.md) from the source curves |
| `python3 tests/optics.py` | [Light, RXD and serial behavior](../tests/optics/receiver.c) and [the diode circuit](../tests/optics/circuit.c), without any game code or packed game layouts |
| `python3 tests/peers.py` | [Timed peers](../docs/protocol.md) at the byte interface and [independent endpoints](../tests/peers/physical.c) communicating through light |
| `python3 tests/peers.py --standard > /tmp/peers.csv` | [Original pair comparisons](standard.md) including operating margins, recovery and retry behavior |
| `python3 tests/peers.py --envelope` | [Finished ports, required Stick output and discovery margin across start phases](standard.md#two-ways-to-account-for-loss) |
| `python3 tests/peers.py --conversation` | [Continuous G5 receiver against the original pairs](conversation.md#from-discovery-through-the-last-write) |
| `python3 tests/peers.py --life` | [Nonlinear circuit with weak walker, self-light and threshold changes](conversation.md#a-faint-walker-and-a-moving-instrument) |
| `python3 tests/peers.py --frontier` | [Electrical reserve, timing and quantization across settings](conversation.md#electrical-margin-and-visibility-can-disagree) |
| [Standalone sampler](../sim/README.md#standalone-g5-experiment) with `-- --conversation` | [Compiled placement, acquisition and timing disturbances](conversation.md#what-the-processor-has-actually-done) |
| `python3 tests/peers.py --turns` | [Time between speakers and memory across turns](turnaround.md#how-long-do-we-have) |
| `python3 tests/receiver.py` | [G5 measurements and desktop decoding](receiver.md), including a timing error that makes two bytes indistinguishable |
| `python3 tests/receiver.py --sweep` | Every byte at 16 phases, [full codes versus binary decisions](g5.md#how-much-does-one-bit-throw-away) and alternative diode and pad models |
| `python3 tests/receiver.py --edges` | [Hidden starts and electrical margin](edges.md), including one-read gates and quiet probes in darkness |
| `python3 tests/receiver.py --headroom` | [Electrical margin](headroom.md), placing the read window and bounding changes in later flashes |
| `python3 tests/receiver.py --joint` | [Stream acquisition, visibility and byte decisions](joint.md) on two circuits and nearby thresholds |
| `python3 tests/peers.py --joint` | [Desktop receiver in the original exchanges](joint.md#through-the-game-and-through-the-compiled-loop), including unlike Sticks |
| `python3 tests/receiver.py --cadence` | [Flash visibility](phase.md), clock uncertainty and exposure choice from quiet readings |
| `python3 tests/receiver.py --oscillator` | [Phase after a flash](oscillator.md) in an open-drain feedback loop |
| `python3 tests/receiver.py --feedback` | [Choosing electrical actions](interrogation.md) from possible bytes and routing unseen arrivals |
| `python3 tests/receiver.py --shape` | [Pulse order and timing margin](interrogation.md#move-the-load-while-the-light-arrives) under a changing electrical load |
| `python3 tests/receiver.py --map` | [Split pulse counts](discovery.md) versus phase, irradiance and unit, as CSV |
| `python3 tests/peers.py --substitute` | [G5 substitutions](standard.md#substituting-the-stick) against the original pairs |
| [Standalone K150 sampler](../sim/README.md#standalone-g5-experiment) | [What the LX7 stores](g5.md) when G5 drives, floats and pulls down through a pulse |
| [Standalone sampler](../sim/README.md#standalone-g5-experiment) with `-- --ambient` | [Quiet references during traffic and natural discharge](illumination.md) |
| [Standalone sampler](../sim/README.md#standalone-g5-experiment) with `-- --turn` | [G46 markers, reflected light and recovery](turnaround.md#keeping-a-clock-for-our-own-actions) |
| [Standalone sampler](../sim/README.md#standalone-g5-experiment) with `-- --placement` | [Quiet calibration on the compiled loop](placement.md), including finite recharge, restart phase and background drift |

See [what the peer models support](peers.md) before interpreting an
exchange. Here we ask what reaches the Stick in one direction and how
much it must emit in the other. Observing the circuit in these experiments
doesn't imply that firmware can obtain the same observations.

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
During drive both voltages are above the 2.475 V guaranteed high level.
Even the larger modeled droop would need to grow by over 5,600 times
to leave that region. A later discharge might reveal a residual as
a time shift. At 7 pF and 8.8 µA, 145 µV buys just 0.12 ns, versus
4.17 ns between adjacent S3 reads. Give a pulse wholly inside recharge
no credit in the digital link budget.

Doubling intensity to 8 mW/sr exposes another problem. Leaving G5 floating
from the beginning exhausts the modeled reverse bias on the start pulse
alone. Recharging between slots makes the inputs distinguishable again.
The node solver flags the first excursion outside its voltage range.
Voltage equality after that point is a property of its clamp.

**Could the pad retain a difference past zero?** Consider just the first
rectangular pulse at 17.6 µA. It removes 28.16 pC against roughly 27 pC
of initial charge. For the excess time only, try a floating diode with
constant 13 pF and forward current $I_s(\exp(-V/u)-1)$. Substituting
$z=\exp(V/u)$ gives a linear equation $C u\,dz/dt=I_s-(I_s+I_{light})z$.
BPV10NF p. 2 gives 410 mV typical open circuit at 850 nm and 1 mW/cm².
Borrowing 50 µA from the 870 nm short-circuit example gives
$I_s=50/(\exp(0.410/u)-1)$ µA. The [alternative calculation](../tests/optics/circuit.c)
with $u$ of 25.7 or 51.4 mV leaves about −89 or −60 mV at the next slot.
Those choices illustrate uncertainty in the diode law. Pad protection,
leakage, diffusion capacitance and stored charge could change recovery.
Use the solver up to clipping and keep later observability open.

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
A guarantee across the pad limits needs the full swing. A calibrated
instrument can instead [place reads relative to its own quiet crossing](placement.md)
and check [how much the next flash can change](headroom.md). Neither
calculation requires assigning a universal switching voltage.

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
At 5 cm and unit transmission the [high-input scenarios](peers.md) require
**0.2025/g mW/sr** for HSDL and **0.225/g mW/sr** for Kodenshi.
At 2.1 mW/sr and 10% response one receives the probe and the other
misses. Those inputs deliberately straddle the decision. For the
[placement comparison](standard.md#what-must-the-stick-send) solve for
the product $I g$ directly.

How much could the short-wavelength tail matter? Integrate the plotted
F1 spectrum (Everlight rev 4 figure 2, 20 mA, 25 °C) by trapezoids at
10 nm intervals. Try an imaginary receiver with unit sensitivity through
a cutoff and zero above it, normalized to a unit-response reference.
The [experiment](../tests/optics/receiver.c) prints the following estimates.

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
the walker answers FA/02 and the DS stand-in answers FA/01. With 50% return
transmission the [substitution test](../tests/peers/physical.c) gives
72 µW/cm² and 0.055 µA per µW/cm². The first pulse removes **6.73 pC**
from the A(E) walker or **7.52 pC** from the 6713 cartridge. The pad starts
ideally precharged. A second Stick illuminated by the 2.1 mW/sr source has
a separate 940 nm response. None of these experiments decodes on a Stick
or establishes the conditions for a successful player exchange.
