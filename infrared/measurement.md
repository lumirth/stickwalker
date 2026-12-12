# Where to spend a read

A digital read near the quiet crossing is remarkably sensitive. The hard
part is keeping quiet and light on opposite sides of it on someone else's
Stick. Start with [circuits A and B](node.md) and a 9 µW/cm² walker.
One flash contributes about 0.84 and 0.69 pC respectively. At 240 MHz the
[one-cycle issue model](g5.md#dedicated-input) lets us ask a new
question every 4.17 ns during a burst.

## Place the boundary

Run `infrared/run headroom` to isolate a single pull after full reset.
Use 240 MHz cycles and A(E) flashes. Irradiance is in µW/cm².
Release G5 at zero. Start the pull P cycles before the first of ten
consecutive reads at R. At quiet count nine, read nine at R+8 is high.
The flash must make it low. Define quiet margin as voltage above
threshold at this read. For each arrival phase take the greatest
voltage **below** threshold among its gates, then the worst phase.
A negative result means an invisible flash at some phase.

Hold P fixed. Increase R in steps of three cycles. Find the last R
with read nine high, then with read eight high. Back off from the first
boundary by one sixth of their separation, rounded to whole steps.
This spends some sensitivity on keeping quiet high. The spacing is a
local scale. The decision uses only the crossing order.

At power 9 on B with 0.3 µA steady discharge, test 1,024 phases per
setting. Every row has nine quiet highs and a period G of 201 cycles.

| Threshold | R | P | Extra float ticks still high at read nine | Quiet / signal margin (mV) | Phases with two hits |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1.402 V | 149 | 61 | 9 | 0.554 / 13.780 | 1,024 |
| 1.403 V | 149 | 60 | 285 | 15.564 / −1.134 | 0 |
| 1.402 V | 110 | 61 | 48 | 2.649 / 8.861 | 1,024 |
| 1.403 V | 92 | 61 | 48 | 2.616 / 7.590 | 1,024 |

The two fixed settings agree about quiet yet 1 mV decides whether they
see the signal at all. The last two use the extra float test. In this
ideal experiment the 390-cycle plateau exceeds G + R + 8. Every launch
places a full exposure under that plateau. At the fixed 1.403 V setting
even this best possible exposure misses. One cannot average one's way
out of that error.

At zero current, extending a perfect float tells us nothing. At 4.5
µW/cm² two A thresholds, 1.648 and 1.649 V, agree on every quiet
integer pull in 201 cycles and disagree on all 256 flash phases.
Lengthening (G,R) from (201,149) to (240,188) with P = 44 makes both
visible. **Sometimes the useful thing to learn is which action covers
both possibilities.**

## A repeating measurement

Use 240 MHz cycles. A gate starts when G5 stops driving high. Repeat at
G = 249 cycles, or 1.0375 µs. Disconnect the weak pull at 210, drive
high at 219, then release on the same 80 MHz phase. Read G5 nine times
one cycle apart and G46 once. Slide the reads independently of the
writes. This keeps the [reset](node.md#recharge-separates-two-questions) and the previous gate's
effect on the next one repeatable. It doesn't guarantee a full reset.

Why this neighborhood? Imagine an ideal integrator open for T of every
G cycles. Let D = G − T and let a rectangular pulse last W. In the worst
phase its best overlap with any opening is

    min(T, max(0, (W − D)/2)).

Center the pulse on a dead interval. If a whole opening fits, that's
already as much as any opening can see. Otherwise the two adjacent
openings share what remains, and any displacement increases the larger
overlap. At fixed D, once G reaches (W + D)/2, longer gates buy no
more guaranteed overlap. With W near 408 and D near 50 the bend is
near 229 cycles. The real gate weights late and early charge differently.
Even the nominal dead time can admit light through imperfect recharge.
Use this calculation to choose where to look, then compare actual gates.

[Placement](instrument/placement.c) gets counts, never voltage or pulse dates.
Each question holds one setting for eight gates at this cadence.
Compare gates 4 and 8, and separately 3 and 7, numbering from one.
The larger of each pair estimates quiet if at most one is affected and
light can only advance the crossing. See [when that holds](illumination.md#quiet-without-knowing-the-message).
The neighboring pair can expose a disturbance that repeats every other
gate. A common disturbance on all four looks can escape both.

- **Start by floating.** Aim for five highs. If quiet still gives more
  at the latest read bank, find the latest pull-down that gives at most
  five. Move the reads earlier to center the crossing where possible.
- **Discharge early when the pull is long.** Start at cycle 12, float
  in the middle, keep at least 11 cycles from the final pull to the
  nominal first read. A resistor bleeds off part of a voltage difference
  accumulated before it turns on. Doing more of this work early leaves
  more of the subsequent light-induced difference intact. The final
  slope still gives us a clock in darkness.
- **Try moving the same load.** For early segments of at least 36
  cycles, compare with putting all the down time at the end. If that
  gains one stable high, try moving just 12 cycles later. If that also
  gains one, move another 12 to get clear of the transition. Keep the
  new placement if it still gives that high. Prefer the stable single
  pull if the two pairs disagree in the split trials. This is a heuristic
  for choosing a boundary. With no current during the float,
  redistributing the same pull cannot change the quiet answer.
- **Slow a very early free crossing.** If the centered free bank starts
  before cycle 100, try a weak pull-up six cycles before its last high,
  rounding onset down to a bus edge. Search again with onset fixed.
  Try consecutive reads. If the pairs disagree during that search,
  try four-cycle spacing, moving the reads around the same midpoint.
  Accept a final count from three through seven on both pairs or revert
  to floating. This version of the [ambient probe](illumination.md#a-calibration-the-stick-could-ask-for)
  uses a 45 kΩ up assumption. It can fail when the up current balances
  the background.

## Bounding the loss before decoding

[Run the comparison](bench/margin.c) with `infrared/run frontier`.
Transmit eight FF bytes. Change the fourth to FE, adding a single
data flash. Start at 210.1 µs on B with 45 µA background. The filtered
original receives both messages. Keep all 1150 gate counts from placement
onward. Change the falling threshold −16 through +16 mV in 1 mV steps.
For each offset repeat the complete calibration.

| At 9 µW/cm² | Identical records | Different but undecided | Both messages correct |
| --- | ---: | ---: | ---: |
| Free discharge, code-zero drive | 7 | 12 | 14 |
| Delayed pull-up, code-zero drive | 0 | 0 | 33 |

Here is a stronger result than trying more phases. Freeze the schedule
after calibration. Compute two periodic steady states, one under quiet
and one under **continuous peak**. With the same time-dependent load,
scalar node voltage and monotone photocurrent, solutions cannot cross
in the wrong direction. At equality the brighter trajectory has the
smaller derivative. The ordering survives every load change including
reset. From a settled quiet start any sequence of flashes up to that
peak lies between these states. The same ordering holds for the sampled
levels as each recharge returns the input high.

At offsets −9 through −7 and +10 through +13 mV **both bounding words
agree**. All seven erasures apply at every phase, even to a longer or
denser train. The sites repeat for a simple reason. At 45 µA a cycle
costs 187.5 fC, about 19 mV near this crossing. Extra photocurrent of
0.405 µA over about 90 cycles buys only 152 fC. Some placements of
the read grid fit entirely around the excursion. A 2 kΩ reset changes
which settings miss. At −5 mV it erases a difference the stronger
driver preserves. Fixed extra drive improves settling. It cannot choose
a good quantization boundary for us.

## What a quiet word buys

That perfect second row hides a useful assumption. Hold B's 37 kΩ
pull-down fixed and vary its pull-up independently. At 45 µA the
balance resistance at the central threshold is

$$
R_* = (3.3-1.403) / (45 \times 10^{-6}) = 42.16\ \mathrm{k\Omega}.
$$

A stronger pull can hold quiet above threshold indefinitely. A slightly
weaker one can still push the crossing past our last read. At 43 kΩ the
net current at threshold is just 0.88 µA. Every extra cycle spent
floating removes 187.5 fC. The last part of the assisted fall spends
only 3.7 fC per cycle. Move the switch **later** to reach the crossing
**earlier**. At 52 kΩ we already have 8.52 µA to spend near the trip
point. Switching very late can put the crossing before the bank opens.

Repeat the same 33 comparisons. Count settings at which the reader
accepts both entire messages correctly. Take the last bus edge at or
before the last free high. Start the pull-up two bus ticks before that
edge, one before it, or on the edge. A bus tick is three CPU cycles.
Retain the free setting if the assisted search fails.

| Pull-up | Two ticks | One tick | Last edge | Choose from quiet, binary search | Choose from quiet, use whole word |
| --- | ---: | ---: | ---: | ---: | ---: |
| 37 kΩ | 14 | 14 | 14 | 0 | 14 |
| 42 kΩ | 14 | 14 | 14 | 0 | 14 |
| 43 kΩ | 14 | 21 | 33 | 2 | 33 |
| 45 kΩ | 33 | 33 | 33 | 33 | 33 |
| 52 kΩ | 33 | 33 | 26 | 33 | 33 |

Both adaptive columns first try two ticks. If both pairs still give
at least eight highs at the late end of the search, try the last edge.
Neither gets the resistance. At 43 kΩ each keeps the pull-up on 30
settings and uses free discharge on three. **Why such different scores?**

The binary search uses only which side of five the answer fell on.
At 43 kΩ it can spend 190.9 µs calibrating. The first start arrives
at 210.1 µs. To distinguish it from a data flash, the [reader](reader/listen.c)
wants enough history to cover eight earlier slots, about 71 µs plus
the local comparisons. At −8 mV, delaying the sender by exactly 100
gates preserves phase and lets the same slow search recover both
messages. There was already enough electrical contrast.

Use the whole quiet word. With consecutive reads starting at cycle
$r$, a prefix of $n$ highs followed by a low puts the last high at
$r+n-1$ when $n>0$. Move the first read to $r+n-5$ and verify the
prediction. Even a clipped word rules out several positions. Use this
shortcut when the two quiet estimates agree. The longest search now
takes 124.5 µs at 43 kΩ and 91.3 µs at 45 and 52 kΩ. We bought time
to observe the sender by interpreting **our own calibration** better.

At 37 and 42 kΩ both policies return to free discharge. Trying harder
to center a crossing that lies beyond the bank wastes listening time. I'd keep
the ability to turn the pull-up back off within the gate available for
the next comparison. Follow [the same change through a trade](conversation.md#when-calibration-changes-the-outcome).
The three fixed timings and both adaptive searches run in
`infrared/run frontier`. The [timing control](bench/margin.c) also runs
in `infrared/run check`.

## Choose depth before width

For each of the same 33 thresholds slide one flash across 48 phases.
A hit is a drop from quiet. For each read compare its quiet voltage
reserve with the deepest crossing at that read for each launch, then
take the smaller margin across both signs and all phases. The last
two columns count thresholds with at least 1 mV by that criterion.

| Unit, background µA | Measurement | Missed / 1584 | Drop ≥2 | Last quiet high / 33 | Previous high / 33 |
| --- | --- | ---: | ---: | ---: | ---: |
| B, 0.3 | Late down | 0 | 127 | 29 | 0 |
| B, 0.3 | Early split | 0 | 989 | 31 | 15 |
| B, 0.3 | Tuned split | 0 | 1181 | 31 | 17 |
| B, 22.05 | Float | 0 | 1584 | 30 | 33 |
| B, 45 | Float | 336 | 0 | 22 | 0 |
| B, 45 | Late up, consecutive | 0 | 1584 | 5 | 33 |
| B, 45 | Late up, spaced by four | 0 | 1584 | 26 | 33 |
| A, 45 | Float | 816 | 0 | 14 | 0 |
| A, 45 | Late up, consecutive | 0 | 1584 | 26 | 33 |
| A, 45 | Late up, spaced by four | 240 | 0 | 25 | 0 |

My first choice in strong background is consecutive reads and keeping
the penultimate high. It has a better worst margin on **both** units
here. At 0.3 µA it would throw away useful signals. Keep the word until
there is a reason to throw out a bit. The extra spacing buys dynamic
range during drift, a [different experiment](illumination.md).

The width columns in the output multiply average changed gates by G
and subtract G. Averaging over a uniformly shifted grid measures the
length of the response set. A finite phase sweep approximates that
integral. Two disjoint lobes of response can have ample total length
and still admit an invisible flash. [Inference](inference.md) needs
a connected interval or a separate argument for the holes.

## How far above noise?

Compare the 48–51 tick bracket on B at 0.3 µA, or **60–63.75 fC**
at pull onset, with three scales.

- At 300 K and 8.45 pF, an [equilibrated linear RC](https://www.ti.com/lit/an/sbaa185/sbaa185.pdf#page=3)
  gives √(kTC) = 0.187 fC RMS or 0.022 mV. This is a reset reference.
- Treat the background and a full power-9 gate as Poisson photocurrent.
  Integrating 0.705 µA over 100 ticks gives √(eQ) = 0.217 fC RMS before
  discharge weighting. See [Hamamatsu §2-4](https://www.hamamatsu.com/content/dam/hamamatsu-photonics/sites/documents/99_SALES_LIBRARY/ssd/si_pd_kspd9001e.pdf#page=6)
  for the underlying shot-noise model.
- A [switching charge](https://www.analog.com/en/resources/analog-dialogue/articles/ask-the-applications-engineer-26.html)
  removing 80 fC at every pull gives 2.77 mV quiet margin after retuning.
  Introduce it only after calibration and quiet flips by 0.82 mV.
  This is a sensitivity probe. No G5 injection magnitude is assumed.

The PICO input leakage limit of 50 nA would move 50 fC in 1 µs.
A steady offset goes into quiet placement. A change between placement
and measurement can spend almost the entire bracket. I would prioritize
keeping switch order, load and bus phase fixed over averaging many
reads to beat shot noise. The [compiled timing comparison](g5.md)
tests a disturbance that software timestamps can miss.
