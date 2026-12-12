# What a G5 read can distinguish

Run `python3 tests/receiver.py --sweep` from the repository root.
The [world](../tests/receiver/world.c) turns light into readings. The
[receiver](receive.c) sees release times, delivery times, integer codes
and missing samples. The [observer](../tests/receiver/main.c) knows what
was sent. These are desktop experiments. No firmware schedule has been
shown to produce these exact schedules. The [standalone K150 sampler](g5.md)
tests what a separate instruction-driven schedule actually delivers.

## A difference that survives a change of diode model

Start two identical nodes at 3.3 V. Float one through an isolated light
pulse that removes charge $q$. Now pull both down with the same net
discharge current $I(V)>0$. If the falling threshold is below both
starting voltages and the current depends only on voltage, the two
trajectories take exactly the same time through the lower voltage range.
Subtracting the crossing times cancels that entire segment.

$$
t_{dark}-t_{lit}=\int_{Q_0-q}^{Q_0}\frac{dQ}{I(V(Q))}
\approx \frac{q}{I(V_0)}.
$$

The approximation holds for small changes in current. Threshold cancels
exactly under these conditions. Capacitance still affects the upper segment.
Pull strength and steady background still enter the denominator.

Take 36 µW/cm² for 1.7 µs with the [870 nm proxy](../docs/hardware/infrared.md#peer-to-stick),
giving 3.366 pC. Use 2 pF fixed, a 45 kΩ pull-down, zero background
and a 1.65 V threshold. The small-signal estimate is 45.9 ns.
[Integrating the full curves](../tests/receiver/reference.c) gives the
following modeled times in ns. Extra digits expose numerical differences.

| BPV10NF capacitance | Dark | Lit | Difference | Dark margin at 212.5 ns |
| --- | ---: | ---: | ---: | ---: |
| [Visual readings](node.c) | 218.864 | 168.970 | 49.894 | 6.364 |
| [Digitized figure 5](../tests/receiver/fig5.inc) | 213.108 | 163.079 | 50.029 | 0.608 |

The difference barely changes. A single read at the last high tick of a
12.5 ns grid is perilously close to switching in darkness. Moving half
the pulse into the pull breaks cancellation too. With the digitized curve
the shift is 31.31 ns at 1.65 V and 37.89 ns at 1.20 V.

To verify the 27 samples, run `python3 tools/bpv10nf.py` with Poppler and
the [pinned PDF](../SOURCES.md#local-copies). It follows the vector path
on page 3 and adds the 11 pF table value at zero bias. The 0.002 pF check
tests reproduction of the drawing. Vishay gives a typical curve.

## What the measurements cost

Each gate releases a charged pad for 3.75 µs and allows 250 ns to drive it
high again. Results arrive 100 ns after the exposure. Fixed operations
are prearranged. Adaptive decisions need another 250 ns and skip releases
they can no longer arm. These are assumptions. In particular an 80 MHz
clock alone cannot establish 12.5 ns control of a pull at G5.

The [A(E) probe](peer.c) sends 0x56 at nominal baud, 3.6 mW/sr, facing
the diode with unit transmission. Counts are phases with a unique correct
answer out of 16 evenly spaced starts over each acquisition cadence.

| Measurement | 5 cm | 10 cm |
| --- | ---: | ---: |
| GPIO level at end of float | 0 | 0 |
| First falling edge in 12.5 ns bins | 0 | 0 |
| First edge with pull during final 750 ns | 12 | 9 |
| Voltage after sharing with 2 pF initially at zero, 8 bits every 10 µs | 0 | 0 |
| Calibrated pull, fixed cadence | 16 | 15 |
| Calibrated pull, one gate per bit after first hit | 0 | 0 |
| Calibrated pull, two gates per bit after first hit | 4 | 3 |

At 10 cm the floating level and edge never change. Voltage varies but
the decoder uses only whether a code fell below the quiet code, including
for edge times. Those rows leave information unused. See the [S3 sources](../SOURCES.md#processor-and-tools),
PICO-1 tables 3-4 and 3-5 and TRM chapters 6, 37 and 39. The voltage probe
assumes charge sharing and an ideal quantizer. ADC performance with an
external capacitor does not establish acquisition accuracy on this node.

Calibration binary-searches pull durations up to 1 µs for the longest
that still reads high in quiet. The regular schedule starts at 43.4 µs.
Four identical positive codes are required as reference. Quiet startup,
stable background and full recharge all need challenging.

## When a wrong byte looks certain

Shorten the exposure to 2.5 µs, keeping 250 ns recharge. At 10 cm across
all 256 bytes and 16 phases, the stationary model resolves 3712 cases
correctly and leaves 384 ambiguous. It also recovers 60 eight-byte header
cases across three emitters and a synthetic 136-byte burst at +0.317% baud.

Now start 0x57 at 76 µs. Start the pull **12.5 ns early on just the gate
released at 84.65 µs**. Every reported code and time equals the undisturbed
0x56 transcript. A decoder trusting the stationary model gets it wrong.
Mark that gate missing and both bytes survive. Shortening the calibrated
pull by a tick avoids this particular error at a cost in sensitivity.

As a separate check, allow any one hit to be false on a fixed schedule.
Veto the answer if changing that hit to quiet admits silence, another
burst or an unfinished candidate. On undisturbed 0x56 at 10 cm the
2.75 µs schedule falls from 16 unique correct answers to zero. A 1.25 µs
schedule retains 7 of 16. This tests one extra hit only. The timing
excursion is a counterexample, with no assigned probability.

## What a unique answer means

Search one contiguous 8N1 burst of 1–136 bytes after calibration. Assume
every pulse changes exactly the gates released in $(φ+kT,φ+kT+w]$ for
slot $k$, with a common effective span $w$ of 0.25–6 µs. Search nominal
115200 baud and offsets ±0.435% and ±0.87%. Propose one more period by
bracketing both edges of changed runs with adjacent releases and rounding
the slot count between runs. Other clocks can escape the search.

At each period the intervals are disjoint. Slide their left edges back
until one touches a valid release or the calibration boundary. An open
left edge still excludes that contact. Keep the right edges fixed where
possible, then shrink the span to cover the last required hit in each
slot or the minimum span, whichever is larger. No new quiet constraint
is introduced. Thus testing these contacts covers continuous phase and
span for completed strings under this model. Missing gates impose no
constraint. Enforce start and stop bits, retain both values for unseen
data, and require agreement on length and every bit with no pending
continuation. Counts of placements have no probabilistic meaning.

The observer scores the prefix delivered by 110 µs past the known wire
end, before the earliest [five-count dispatch](../docs/protocol.md#walker-time)
assuming an immediate read at the stop midpoint. Tests compare earlier
prefixes and 200 µs lookahead. Online burst detection, reply processing
and execution time are open. A stale checksum never licenses a repair.

## How much depends on the circuit?

The [voltage solver](../tests/receiver/reference.c) steps independently
of the [charge solver](node.c). Compare both with the discharge integral,
halve the step and check recharge. At 2.5, 5, 7.5 and 10 cm with four starts
each and a 2 kΩ recharge stress case, both solvers give the same readings
for the same equations. Four cases exhaust the reverse bias.

Try forward conduction, extra storage below zero, a 35 ns response tail,
bias-dependent sensitivity, alternative capacitance, nonlinear pull and
hysteresis. Some change codes even when the byte survives. After a strong
isolated pulse, rising past 1.65 V takes 12.7 ns with a clamp and 24.3 ns
with forward conduction and 40 pF extra storage in this stress case.
These are sensitivity probes. The [diode evidence](README.md#where-did-the-bit-go)
leaves recovery, protection and pad loading uncertain. See [the split-pulse
experiments](discovery.md) for what remains observable across different
responses and [the prototype plan](../TASKS.md#7-engineer-the-port).
