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
wavelength response at fixed bias. Unattenuated direct sun would extrapolate to about 1.1 mA,
far beyond the use I'd make of this linear calculation.

The [IrPHY facing surrogate](../docs/hardware/infrared.md#operating-conditions)
gives 22.05 or 26.95 µA using the two receiver gains for [B and A](node.md). Its overhead
tungsten condition specifies a different plane. I'd investigate tens
of µA because a lit scene can put us there and the [original-pair
model](standard.md) can still communicate at the facing reference.
Use 45–60 µA to study the transition through pull-up balance.

## What sets the time?

A reset puts charge on the diode, pad, connector and leads. For an
ideal floating node let $Q=\int_{V_t}^{V_r} C(V)\,dV$ be the charge
between reset and trip. With constant background $I_b$, time to the
falling edge is $Q/I_b$. Adding current $I_s$ for that whole interval
advances it by the fraction $I_s/(I_b+I_s)$. A partial flash buys less.
For B with a full reset, figure 5 plus 4 pF gives 16.83 pC.

| Background | Free crossing in 240 MHz cycles | Advance for 0.405 µA |
| ---: | ---: | ---: |
| 22.05 µA | 183.17 | 3.30 |
| 25 µA | 161.56 | 2.58 |
| 45 µA | 89.75 | 0.80 |
| 60 µA | 67.31 | 0.45 |

**An earlier crossing can invalidate a perfectly repeatable calibration.**
In the [full-reset calculation](measurement.md#place-the-boundary), take
B at 1.403 V and 25 µA. Float, then pull down. Each row has nine quiet
highs. The last extra float keeping read nine high is zero cycles and
for read eight it's three. Both calibration brackets agree on all rows.

| First read / preceding pull in cycles | Quiet margin | Best hit at worst phase | Second hit at worst phase |
| --- | ---: | ---: | ---: |
| 92 / 23 | 13.97 mV | −1.52 mV | −7.35 mV |
| 95 / 22 | 11.42 mV | 1.49 mV | −4.60 mV |
| 98 / 21 | 8.47 mV | 4.91 mV | −1.39 mV |
| 101 / 20 | 5.10 mV | 8.75 mV | 2.25 mV |

This single-pull search chooses the first. It misses all 128 phases of a 9 µW/cm²
A(E) pulse. The last sees at least two hits on every tested phase.
The three-cycle control step has become too coarse. See
[`bright`](studies/headroom.c) in the `infrared/run headroom` run.

**Change the slope.** A pull-up supplies $(V_{dd}-V)/R$. At B's
threshold and 45 kΩ this offsets 42.16 µA. Below that background the
continuous pull can hold the node high indefinitely. Just above it
the last part of the discharge takes a long time. A tiny flash can
move the crossing considerably. So can a tiny drift. Enabling the
pull after a free fall gives some of that sensitivity within a short
measurement. It also creates a new timing dependency.

## Quiet without knowing the message

Consider repeated identical measurements, a single sender, and pulses
separated by at least $T$. Suppose the release times a pulse can
influence lie in a common interval of width $W$ relative to its onset,
including residual charge and switching history. Pick a separation
$D$ with $W < D < T-W$. One pulse cannot affect both releases and
different pulses cannot be that close. **At least one must be quiet.**
Half a bit maximizes the permitted width.

With a stationary quiet response and light only changing highs to
lows, OR the two raw sample words to recover the complete quiet word.
This even works when an illuminated probe falls and rises again
under the pull-up. Reduce to a crossing count only after checking
the reconstructed word has a single high prefix. In these trials
we pair releases four periods apart, 996 cycles or 4.15 µs.
Check this choice against a sender-free replay. For instance, an
interval 1200 cycles wide would invalidate it.

What about a drifting room? Take three counts $a,b,c$ separated by
$D$. Express crossing time in read spacings from the first sample.
For a falling crossing giving $n$ highs, $n-1 < t \le n$. At zero
only the upper bound survives and at ten only the lower one survives.

Suppose the quiet center would cross at most half a spacing earlier
than the mean quiet time of its neighbors. If the center were quiet,
its time would be at most $b$. The neighbors' quiet times exceed
$a-1$ and $c-1$, even if light advanced either crossing. Thus
$a+c-2b < 3$. Flag a possible flash when

$$a>0,\quad c>0,\quad b<10,\quad a+c-2b \ge 3.$$

This rejects a linear drift in crossing time. It costs one future
observation 4.15 µs away. The inequality alone needs no pulse spacing.
With the spacing bound and no competing disturbances, a hit also
identifies **two particular quiet observations** under every possible
byte interpretation. A blank gives no such guarantee. This is a way
to learn from the gaps even while frame alignment remains open.

### A weaker assumption in another direction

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

## A calibration the Stick could ask for

The [experiment](lx7/ambient.rs) slides ten reads
until five are high under free discharge. Try enabling the pull-up
two APB ticks before that crossing, rounding down to a bus edge.
Move the enable one bus tick later and locate the new crossing. If
both fit, spread the five earlier reads over at least the observed
shift, keeping the sixth read fixed. Verify the new quiet count.
Otherwise keep the free measurement. The shift measures sensitivity
to our own action. Using it to select spacing is a heuristic.

Each query starts a fresh 15 µs trial. During calibration send a zero
byte at 5 cm, alternating its start between 3.6 and 7.8 µs. OR words
3 and 7, indexed from zero. Every answer and setting matched a separate
run without the sender. The search sees only those answers and knows
its schedule.

Run `infrared/run ambient`. Send sixteen bytes (97i modulo 256) at
9 µW/cm². Increase background by 0.405 µA across the 1.389 ms train.
The [compiled loop](lx7/sample.S) collects ten reads, the host compares
the same words four ways. The observer repeats each run with the peer
removed, checks that the changed readings line up with occupied slots
and counts distinct flashes seen out of 88. Neither local rule flagged
a stray gate in these rows.

| Circuit, µA | Up onset / read spacing in cycles | Curvature, steady | Curvature, ramp | Valley, ramp |
| --- | --- | ---: | ---: | ---: |
| A, 26.95 | Off / 1 | 88 | 64 | 88 |
| B, 22.05 | Off / 1 | 88 | 88 | 88 |
| B, 25 | Off / 1 | 88 | 88 | 88 |
| B, 45 | 84 / 6 | 88 | 80 | 88 |
| B, 50 | 75 / 3 | 0 | 23 | 88 |
| B, 60 | 60 / 2 | 0 | 0 | 82 |
| B plus 3 pF, 50 | 102 / 3 | 88 | 76 | 88 |
| B plus 3 pF, 60 | Off / 1 | 0 | 0 | 66 |

At 50 µA, even the first fixed read rule (fewer than five highs)
sees every flash on the ramp, along with **567 stray gates**. Local
order rescues the shallow evidence. At 60 µA leaving the pull-up on
continuously with consecutive reads recovers all 88 on B with the
valley rule. With the extra capacitance, calibration falls back to
floating. The ramp moves the crossing into a useful interval.

The [reset](node.md#recharge-separates-two-questions) matters. Repeat
with the slow 4 kΩ control. At 45 µA the chosen pull-up moves to 69
cycles and spacing to four. Curvature now finds all 88 on the ramp.
At 50 µA it also finds all 88. A good result with this driver alone
would make the cost of discarding one-count dips nearly invisible.
At 36 µW/cm² curvature finds all 88 on the ramp on every row with
both drivers. I'd use strong light to check timing and weak light
to decide which numerical distinctions deserve to survive.

## What can impersonate a flash?

[K150 wiring](../docs/hardware/sticks3.md) puts the diode on CN2
between G5 and ground. The relevant voltage is local to that path.
For a small supply movement, a reset tracking the rail contributes
$C(V_r)\,dV$ to discharge charge. A threshold tracking a fraction
$k$ of the rail contributes $-k C(V_t)\,dV$. On ideal floating B at
22.05 µA, +10 mV at reset alone delays crossing 0.90 cycles. At the
threshold supply alone it advances it 0.45. Together they delay it
0.45. A shared displacement of all potentials leaves the differences
unchanged.

Delay every pull-up on B at 45 µA by three cycles. Quiet moves from
five highs to one, still locally quiet. Delay it once and it looks
like a flash. Both runs keep identical guest timestamps. A single
0.405 µA step takes quiet from five to three on the code-zero model
and five to two on the 4 kΩ control. Curvature flags zero and three
times respectively. Neither transition crosses below both neighbors.
[Our own transmitter](turnaround.md) gives a useful clock for changes
that follow our actions.

## What we charged for

The [sampler](g5.md#keeping-the-bits) publishes one word per 249 cycles.
Use 240 MHz, nine cycles per bus write, one per other instruction,
a three-cycle delay to the pad rounded up to an 80 MHz edge and a
30-cycle drive. Use the [voltage model](node.md) with a 1.914 V rising
threshold and a separate 45 kΩ pull-up. The host selects settings
between short queries. Continuous acquisition during a search is a
separate [engineering problem](design.md).
