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

Here are three ways to deliver the same **unobstructed** 1,000 lux to
the plane. The last column then covers the middle of the field with a
dark object, leaving the remaining radiance unchanged.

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
The calculation truncates the response to 400–1099 nm, separates angle
from wavelength and ignores bias dependence. Neither cone describes
a particular device's shadow. The spectra say little about a particular
LED lamp. Unattenuated direct sun would extrapolate to about 1.1 mA,
far beyond the use I'd make of this linear calculation.

The [IrPHY facing surrogate](../docs/hardware/infrared.md#operating-conditions)
gives 22.05 or 26.95 µA using the two receiver gains below. Its overhead
tungsten condition specifies a different plane. I'd investigate tens
of µA because a lit scene can put us there and the [original-pair
model](standard.md) can still communicate at the facing reference.
Use 45–60 µA to study what happens as background takes over. We
don't know how often players encounter those currents.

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
In the [full-reset calculation](headroom.md#place-the-boundary), take
B at 1.403 V and 25 µA. Float, then pull down. Each row has nine quiet
highs. The last extra float keeping read nine high is zero cycles and
for read eight it's three. Both calibration brackets agree on all rows.

| First read / preceding pull in cycles | Quiet margin | Best hit at worst phase | Second hit at worst phase |
| --- | ---: | ---: | ---: |
| 92 / 23 | 13.97 mV | −1.52 mV | −7.35 mV |
| 95 / 22 | 11.42 mV | 1.49 mV | −4.60 mV |
| 98 / 21 | 8.47 mV | 4.91 mV | −1.39 mV |
| 101 / 20 | 5.10 mV | 8.75 mV | 2.25 mV |

Our search chooses the first. It misses all 128 phases of a 9 µW/cm²
A(E) pulse. The last sees at least two hits on every tested phase.
The three-cycle control step has become too coarse. See
[`bright`](../tests/receiver/headroom.c) in the `--headroom` run.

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
[One earlier bound](phase.md#learning-quiet-while-receiving) allows
1,200 cycles of influence, too wide to justify this trick in general.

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

## A calibration the Stick could ask for

The [experiment](../sim/examples/g5/ambient.rs) slides ten reads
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
its schedule. Reprogramming, settling and keeping up with a live
conversation through a search remain open.

For reception use a nominal A(E) burst starting at 25 µs, sixteen
bytes $97i$ modulo 256 from $i=0$. Score the 88 flashes individually.
Compare steady background with a rise of 0.405 µA over the 1.389 ms
burst. Use a weak 9 µW/cm² signal, equivalent to the same increment
on B. The local comparison produced zero stray flags in these rows.

| Unit and background (µA) | Pull-up onset after release | Read spacing in cycles | Steady hits | Rising hits |
| --- | ---: | ---: | ---: | ---: |
| A 26.95 | Off | 1 | 88 | 77 |
| B 22.05 | Off | 1 | 88 | 88 |
| B 25 | Off | 1 | 88 | 88 |
| B 45 | 69 | 4 | 88 | 88 |
| B 50 | 60 | 2 | 88 | 88 |
| B 60 | 45 | 1 | 0 | 40 |
| B plus 3 pF, 50 | 72 | 2 | 88 | 88 |
| B plus 3 pF, 60 | 54 | 1 | 88 | 87 |

Three comparisons shape my judgment.

- At 45 µA, floating loses every weak flash and continuous pull-up
  can't place the crossing. With delayed pull-up, moving enable by
  three cycles shifts the crossing by 17. Consecutive reads see only
  33 flashes on the ramp. Four-cycle spacing sees 88. A fixed test
  for fewer than five highs sees 88 too, plus 860 stray readings.
- At 50 µA leaving the pull-up on throughout gives 80 hits on the
  ramp with consecutive reads and 88 at spacing two. I'd favor that
  simpler electrical action here. At 60 µA spacing two loses every
  weak flash, even on steady background.
- At 60 µA the selected setting gives a useful single-bit distinction
  on all 88 steady flashes. The conservative comparison rejects every
  one. Drift can move a crossing *into* a more useful quantization
  interval. Adding capacitance can help by lengthening the discharge,
  though it also changes reset and the chosen timing. We cannot infer
  which effect dominates from this substitution.

At 36 µW/cm² all eight selected settings register all 88 flashes on
the ramp without stray flags. At 576 on steady B at 22.05, 45 and
60 µA the same holds. With 3.6 mW/sr and the [ideal path](standard.md),
9, 36 and 576 µW/cm² correspond to 20, 10 and 2.5 cm respectively.
We have tested specific clocks and phases, counting flashes. Byte
correctness, repeatability and usable range require other evidence.

## What can impersonate a flash?

[K150 wiring](../docs/hardware/sticks3.md) puts the diode on CN2
between G5 and ground. The relevant voltage is local to that path.
For a small supply movement, a reset tracking the rail contributes
$C(V_r)\,dV$ to discharge charge. A threshold tracking a fraction
$k$ of the rail contributes $-k C(V_t)\,dV$. On ideal floating B at
22.05 µA, +10 mV at reset alone delays crossing 0.90 cycles. At the
threshold supply alone it advances it 0.45. Together they delay it
0.45. A shared displacement of all potentials leaves the differences
unchanged. These are sensitivities. We have no measured rail spectrum
or lead impedance.

With no peer on B at 45 µA, delay the pull-up by three cycles every
time. Quiet count moves from five to one and local contrast stays
silent. Delay it once and obtain a false hit. Both interventions have
identical guest timestamps to the undisturbed run. A sudden 0.405 µA
step produces three false hits while the equal ramp produces none.
Even the [filtered peer model](../tests/optics/receiver.c) can read
an abrupt 9 µW/cm² increase as FF and ignore the ramp. A false hit
alone tells us little about acceptance of a frame.

The Stick's own G46 emitter switches a separate powered path through
Q1. Reflected light, recovery from forward bias and electrical movement
relative to local ground could all follow the same transmission.
A quiet pair spanning that transition has no presumption of a common
baseline. I'd start by comparing identical G5 actions after transmit
with the optical return present and blocked, then separate the supply
and timing effects. The present experiment imposes timing and current
changes independently. It generates no such coupling from board traffic.

## What we charged for

Run the [standalone G5 experiment](../sim/README.md#standalone-g5-experiment)
with `-- --ambient`. The [compiled loop](g5.md#keeping-the-bits) writes
one 32-bit record every 249 cycles, about 3.86 MB/s at 240 MHz. We move
assembled NOPs between dedicated reads. All four register writes remain,
even for constant bias. Price those at nine cycles apiece, other
instructions at one, pad action three cycles after issue rounded up to
an APB edge. Pricing writes at six or twelve instead changes the guest
timestamps and gives quiet counts nine or one on the same 45 µA setting.
The host does inference. This run charges no concurrent service,
cache misses or buffer drain.

Use the [voltage solver](placement.md) with a 30-cycle, 4 kΩ reset stress,
3.3 V supply and rising threshold 1.914 V. A and B use respectively
2 and 4 pF additional load, 1.65 and 1.403 V falling thresholds,
0.055 and 0.045 µA per µW/cm². Use a separate linear 45 kΩ pull-up.
These are hypotheses. Shot noise, switching charge, supply coupling
and an optical tail are absent here.

Replay the identical actions with the peer removed. Check that each
changed count decreased and maps to an occupied nearest bit slot.
Count a flash once if any flagged reading changed in its slot.
Count every other flag as stray. No comparison pair changed at both
ends in these replays. A release as late as 796 cycles after onset
still changed on B at 60 µA. A pulse width plus one extra release
period would have underestimated its reach. The observer can audit
this assumption. A Stick cannot replay the conversation without light.
