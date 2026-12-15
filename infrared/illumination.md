# When the room discharges the diode

A quiet interval in a conversation can be electrically bright. The
useful question is **when would this node cross if the peer sent
nothing?** Sometimes the Stick can answer by letting go of G5. Sometimes
the answer is already in the conversation, before we know a single bit.

## What does the diode face?

A lux meter weights light by human vision. The BPV10NF has its own
spectral filter and a narrow field of view. Start with spectral
irradiance on a plane facing a distant source. Integrate it twice.

- Weight by the [CIE photopic curve](../SOURCES.md#illumination) and
  multiply by 683 lm/W to get illuminance.
- Weight by [Vishay figure 6](../SOURCES.md#board) relative to
  940 nm. Each equivalent W/m² gives 100 µW/cm². Use 0.060 µA per
  µW/cm² at 940 nm as a typical 5 V scale.

Illuminate a plane to **1,000 lux** with either an axial beam or a
uniform cone. In the last column a dark object blocks the center of
that cone. Leave the remaining radiance unchanged.

| Spectrum | Axial beam | Uniform cone out to 40° | Same cone with central 20° blocked |
| --- | ---: | ---: | ---: |
| Attenuated ASTM G173 direct normal | 11.45 µA | 4.53 µA | 1.95 µA |
| 2,856 K thermal source | 58.49 µA | 23.15 µA | 9.96 µA |

For the cone, integrate the normalized angular response from figure 7
over solid angle. Divide by the incident plane integral. With axial
symmetry the multiplier is
$2\int_{\theta_0}^{40°} A(\theta)\sin\theta\,d\theta / \sin^2(40°)$.
The plotted response already includes projection. The right side of
the curve gives 0.57 at 20°, near the tabulated half response. The
integrals give 0.396 and 0.170. A facing object can therefore change
the background by many times the signal we're trying to see. Moving
closer changes more than inverse square loss.

These examples use the [pinned spectra](../SOURCES.md#illumination)
and [BPV10NF](https://www.vishay.com/docs/81503/bpv10nf.pdf) figures
on p. 3. Run `python3 tools/sources.py fetch` once, then
[`python3 tools/ambient.py`](../tools/ambient.py) with Poppler installed.
The calculation integrates 400–1099 nm with separable angle and
wavelength response at fixed bias.
For scale, unattenuated direct sun in this linear calculation would
produce about 1.1 mA. The [IrPHY facing condition](../docs/hardware/infrared.md#operating-conditions)
is much gentler. Its 490 µW/cm² gives 14.7 to 29.4 µA at 30 to
60 nA per µW/cm². This is well within reach of original pairs in
the [link calculation](standard.md). It can also drain the Stick's
diode in a fraction of a microsecond.

## Getting closer can make the flash harder to see

Imagine a player holding a walker in front of a bright window. As it
comes closer the signal gets stronger. But the walker itself shades
the diode. If the player moves after calibration, could *the peak
including the flash* be lower than the previous background?

Take the 2,856 K cone above at 1,000 unobstructed lux. Represent the
other device by a centered disk of radius 2 cm. It emits 3.6 mW/sr
toward us. Use 0.045 µA per µW/cm² for the walker and 0.060 for the
background. On the way out, let the Stick send 2.1 mW/sr with a
10° half-intensity angle. The last column estimates how much of
**our own** light reaches us after one diffuse reflection.

| Distance | Shaded background | Walker flash alone | Peak during reception | Reflected Stick flash alone |
| ---: | ---: | ---: | ---: | ---: |
| 20 cm | 21.780 µA | 0.405 µA | 22.185 µA | 0.0014 µA |
| 10 cm | 18.109 µA | 1.620 µA | 19.729 µA | 0.0147 µA |
| 5 cm | 8.257 µA | 6.480 µA | 14.737 µA | 0.0855 µA |
| 2.5 cm | 0.277 µA | 25.920 µA | 26.197 µA | 0.3462 µA |

At 10 and 5 cm even the peaks are below the 20 cm background. At
2.5 cm the inverse square law wins again. A receiver that simply
memorized the reading at 20 cm might appear to have a peculiar
dead zone. A fresh measurement at 5 cm would see a signal sixteen
times as strong as the first one. That's why the firmware
[rechecks the timing](design.md#leaving-room-to-follow-the-light)
while it still owns the turn.

For the [calculation](../tools/ambient.py), let `A(θ)` be the
diode's angular response including projection, and fit `cosⁿ θ` to
half intensity at 10°. The patch sees another three powers of cosine
from distance and projection. For [Lambertian reflection](https://cave.cs.columbia.edu/Statics/monographs/Radiometry%20and%20Reflectance%20FPCV-3-1.pdf#page=14)
with reflectance ρ = 0.5 and coincident axes, the equivalent return
in µW/cm² is

```
(2100 / d²) × 2ρ × ∫ cosⁿ⁺³ θ A(θ) sin θ dθ,  from 0 to atan(2/d)
```

Use cm and gains of 0.060 µA per µW/cm² at 940 nm and 0.045 for
the peer. A perpendicular mirror returning 4% instead gives 0.0504 µA
at 5 cm via a virtual source twice as far away.
The calculation isolates one reflection. Emitter offset and window
shape matter at short range. At 20 cm even the outgoing axial peak
is only 5.25 µW/cm² before spectral losses, below the 9 µW/cm² peer
reference. A strong incoming signal tells us little about the return
path without [both beams](standard.md#two-ways-to-account-for-loss).

## What sets the time?

A reset puts charge on the diode, pad, connector and leads. For an
ideal floating node let $Q=\int_{V_t}^{V_r} C(V)\,dV$ be the charge
between reset and trip. With constant background $I_b$, time to the
falling edge is $Q/I_b$. Adding current $I_s$ for that whole interval
advances it by the fraction $I_s/(I_b+I_s)$. A partial flash buys less.
For example, use the figure 5 capacitance curve with 4 pF of wiring
and pad, a reset to 3.3 V and a threshold of 1.403 V. That gives
16.83 pC. A signal of 0.405 µA is the walker at 20 cm above.

| Background | Free crossing in 240 MHz cycles | Advance for 0.405 µA |
| ---: | ---: | ---: |
| 22.05 µA | 183.17 | 3.30 |
| 25 µA | 161.56 | 2.58 |
| 45 µA | 89.75 | 0.80 |
| 60 µA | 67.31 | 0.45 |

A CPU cycle here is 4.17 ns. In the last row the effect is less
than half a cycle. Increasing the read rate alone won't help much.
We have another control. A pull-up supplies $(V_{dd}-V)/R$. At
1.403 V and 45 kΩ this offsets 42.16 µA. Below that background a
continuous pull-up can hold the node high indefinitely. Just above
it the last part of the discharge takes a long time. A tiny flash
can move the crossing considerably. So can a tiny drift. The
[bright-light setting](design.md#finding-a-fraction-of-a-read)
spends only part of the measurement under the pull-up.

## Quiet without knowing the message

Consider repeated identical measurements, a single sender, and pulses
separated by at least $T$. Suppose the release times a pulse can
influence lie in a common interval of width $W$ relative to its onset,
including residual charge and switching history. Pick a separation
$D$ with $W < D < T-W$. One pulse cannot affect both releases and
different pulses cannot be that close. **At least one must be quiet.**
Half a bit maximizes the permitted width.

For example, a bit lasts 8.68 µs. Try a pair of measurements 4.15 µs
apart. Any response confined to a window shorter than 4.15 µs
satisfies both tests. A 5 µs response could straddle both measurements.
Remember to include the time the circuit can retain charge after the
optical pulse ends. The optical pulse width alone is too optimistic.

With a steady background, if light can only turn high reads into lows,
the bitwise OR of the two sets of reads recovers the entire quiet pattern.
If all we have is a count, take the higher of the two counts. This is
the idea behind the [paired calibration](../main/infrared/aim.c).
Its fixed separation of four banks is a useful way to reject an isolated
flash. The stronger guarantee above depends on the actual spacing and
response width.

### A changing background

Take three counts $a,b,c$ separated by
$D$. Express crossing time in read spacings from the first sample.
For a falling crossing giving $n$ highs, $n-1 < t \le n$. At zero
only the upper bound survives and at eight only the lower one survives.

Suppose the quiet center would cross at most half a spacing earlier
than the mean quiet time of its neighbors. If the center were quiet,
its time would be at most $b$. The neighbors' quiet times exceed
$a-1$ and $c-1$, even if light advanced either crossing. Thus
$a+c-2b < 3$. Flag a possible flash when

$$a>0,\quad c>0,\quad b<8,\quad a+c-2b \ge 3.$$

This rejects a linear drift in crossing time. It costs one future
observation $D$ away. The inequality alone needs no pulse spacing.
With the spacing bound and no competing disturbances, a hit also
identifies **two particular quiet observations** under every possible
byte interpretation. A blank gives no such guarantee. This is a way
to learn from the gaps even while frame alignment remains open.

The distinction is useful. The inequality can reject a slow drift
without locating any definitely quiet readings. To use those readings
as a calibration we also need the spacing argument.

### An abrupt change

If the **quiet count** is monotone over the three instants, its middle
value lies between its neighbors. Light can only lower a neighbor.
Consequently

$$b < \min(a,c)$$

also proves that the center changed. Even a one-count dip suffices.
This test rejects an arbitrarily large monotone step, handles clipped
counts and uses two comparisons. Curvature handles a different shape.
It can tolerate a little reversal and recognize a center that ties one
neighbor on a steep ramp. The two tests agree in a steady room on a
drop of two. A periodic disturbance can defeat both.

## What can impersonate a flash?

[K150 wiring](../docs/hardware/sticks3.md) puts the diode on CN2
between G5 and ground. The relevant voltage is local to that path.
For a small supply movement, a reset tracking the rail contributes
$C(V_r)\,dV$ to discharge charge. A threshold tracking a fraction
$k$ of the rail contributes $-k C(V_t)\,dV$. On the floating example above at
22.05 µA, +10 mV at reset alone delays crossing 0.90 cycles. At the
threshold supply alone it advances it 0.45. Together they delay it
0.45. A shared displacement of all potentials leaves the differences
unchanged.

Compare that movement to two sources of random noise. At 300 K
and 8.45 pF the charge scale of an [equilibrated RC](https://www.ti.com/lit/an/sbaa185/sbaa185.pdf#page=3)
is $\sqrt{kTC}=0.187$ fC RMS, or 0.022 mV. For independent
photoelectrons the [shot noise](https://www.hamamatsu.com/content/dam/hamamatsu-photonics/sites/documents/99_SALES_LIBRARY/ssd/si_pd_kspd9001e.pdf#page=6)
in an integrated charge $Q$ is $\sqrt{eQ}$. Even at 16.83 pC that's
about 1.64 fC before any discharge weighting.

Now couple a 3.3 V edge to the pin through just 15 fF. That's nearly
50 fC, about 5 mV on 10 pF. Repeat the edge at the same point in
every bank and calibration can absorb the displacement. Let it occur
once and it looks like light. A [board load with its own clock](node.md#a-neighbour-with-its-own-clock)
is a more revealing experiment than adding that much independent
noise to every read.

## What our own transmitter can tell us

The Stick knows exactly which slots it commanded on G46. It could
sample that signal alongside G5 using a second dedicated input.
A change confined to transitions suggests coupling. A change
throughout a high could be reflected light or a supply shift.
An equal current at G5 produces the same observations either way.
We can still learn something about recovery without separating them.

Take the wire sequence `50 a8 90 41 fc d2 30 17`. Number the slots
from zero. Its first two flashes occupy 0 and 1. Flashes 31 and 32
occupy 50 and 51. Compare two readings at the same point in a G5
measurement, one 5 µs after the start of flash 2 and the other
4.5 µs after the start of flash 32. Both fall in the dark.

Line up the flash histories newest first. In the second reading the
newest **two** flashes are each half a microsecond younger. There are
also thirty earlier flashes that can contribute. Suppose equal flashes
leave additive disturbances which only discharge the node and fade
with age. The second reading must show the same number of highs or
fewer. If it gives five highs where the first gave four, something
else changed. Neither reading has to be quiet. Neither needs to lie
outside the ordinary tracking band of four to six.

The [transmitter](../main/infrared/transmit.c) uses 130 ticks of
the 80 MHz clock per flash. Even if one pulse lasted an extra bus
clock, the argument survives for exponential tails. At 240 MHz a
short pulse would have 390 cycles, a long one 393. Allow just 0.45 µs
of age advantage after rounding. For a decay time $\tau$ in µs,

* $390\exp(0.45/\tau)\ge393$ up to about 58 µs. A younger short pulse
  outweighs an older long one.
* At longer times, ignore the advantage. The two short pulses lose at
  most six cycles of weight. One additional pulse in slot 42 is less
  than 83 µs old, contributing at least $390\exp(-83/\tau)$. That
  covers the deficit from about 20 µs onward.

The ranges overlap, so the ordering holds for every positive mixture
of these decays. This is one way a future instrument could test for
change during its own transmission. Today's firmware takes the simpler
route of checking the background before sending and tracking it on
reception.

[Next · Measuring a flash](design.md)
