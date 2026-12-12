# How much margin can the Stick see?

Two Sticks can both read nine highs in the dark and disagree about
every arrival of the same flash. Let the Stick vary the time spent
floating before it enables the pull. If the background is steady,
**the extra time needed to change a read measures distance to that
boundary in units the Stick can produce again.**

Run `python3 tests/receiver.py --headroom` for the full [experiment](../tests/receiver/headroom.c).
The routine sweep includes the examples, stream checks and visibility
calculation. The [desktop calibration](headroom.c) sees only quiet
counts. The observer also sees voltages and transmitted bits. No
receiver in the game uses these settings.

## Place the boundary

Use the [two circuit models](joint.md#how-much-margin-is-there), full
recharge, 240 MHz cycles and A(E) flashes. Irradiance is in µW/cm².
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
local scale. Linearity between boundaries is unnecessary for the
charge bounds below.

Start the search at R = 92, increasing it if the pull needs more
room. Use the shortest P giving nine highs there. If the reserve
doesn't fit, try one tick less pull. Cap R at 323 and check the
result. Set cadence G to max(201, R+52), allowing more recharge when
R moves earlier. Without two transitions by R = 1,997, fall back to
R = 149, G = 201 and the ordinary quiet count search. Report no
setting if even that fails. The waveforms use the [packed loop's
timing budget](g5.md#keeping-the-bits). The [compiled experiment](placement.md)
reserves six more cycles to align the writes and tests how the result
changes when the node starts below the rail.

At power 9 on B with 0.3 µA steady discharge, test 1,024 phases per
setting. Every row has nine quiet highs and G = 201.

| Threshold | R | P | Extra float ticks still high at read nine | Quiet / signal margin (mV) | Phases with two hits |
| --- | ---: | ---: | ---: | ---: | ---: |
| 1.402 V | 149 | 61 | 9 | 0.554 / 13.780 | 1,024 |
| 1.403 V | 149 | 60 | 285 | 15.564 / −1.134 | 0 |
| 1.402 V | 110 | 61 | 48 | 2.649 / 8.861 | 1,024 |
| 1.403 V | 92 | 61 | 48 | 2.616 / 7.590 | 1,024 |

The nominal plateau lasts 390 cycles. Since 390 ≥ G+R+8, every
arrival has a whole release-to-decision interval inside it. With
ideal resets and monotone response to light this gives the strongest
possible exposure at every phase. This explains the abrupt transition
from seeing everything to seeing nothing. The short A(E) example
(1.5 µs width and 0.1/0.15 µs ramps) leaves 330 plateau cycles. The
two placed windows still split at all 256 phases tested. A tail or
incomplete recharge can change this argument.

### Distinctions the receiver cannot make

On A with zero background, float time has no effect. Under the model,
all quiet single-pull queries at integer times depend only on the
integer crossing. Thresholds 1.648 and 1.649 V agree throughout
the 201-cycle pull range. At power 4.5 the first misses all 256
phases and the second sees all 256. Keeping P = 44 and moving from
(G,R) = (201,149) to (240,188) makes both visible. The smaller signal
margin rises from −0.323 to 1.100 mV. The Stick could try that longer
exposure. Quiet alone cannot tell it why it should.

### Tradeoffs across nearby thresholds

Move B's threshold ±16 mV in 1 mV steps. At each of 64 phases require
a hit, or separately two hits. The 2 mV column asks for at least one
hit with 2 mV on both sides of the ninth-read decision. This is a
sensitivity comparison with no assigned noise probability.

| Power | Reserve | Visible / split at every phase, out of 33 | Visible with 2 mV |
| ---: | --- | ---: | ---: |
| 4.5 | Fixed window | 15 / 9 | 7 |
| 4.5 | 1/10 | 33 / 19 | 6 |
| 4.5 | 1/6 | 33 / 13 | 33 |
| 4.5 | 1/4 | 33 / 0 | 25 |
| 9 | Fixed window | 29 / 15 | 21 |
| 9 | 1/6 | 33 / 21 | 33 |
| 18 | Fixed window | 33 / 31 | 29 |
| 18 | 1/6 | 33 / 23 | 33 |

One sixth is a working compromise chosen on this grid. At power 9,
recalibrating with the [voltage solver](../tests/receiver/reference.c),
digitized capacitance, nonlinear pull, bias-dependent gain and a
35 ns tail gives 31 to 33 with 2 mV across 32 phases. Changing only
B's background to 0.1 µA in the charge solver gives 21 to 31 but
reduces guaranteed splits from 14 to 7 on that grid.

Give the [same reader](joint.md) a quiet prelude and 32 bytes, 97i
modulo 256 starting at i = 0, one launch at 150.17 µs. At powers 4.5,
9 and 18 the fixed window completes 15, 29 and 33 streams out of 33
respectively. Placement completes all 33 at each power with no wrong
or unmatched deliveries. A dense first character gives many chances
to observe a split. These trials grant quiet calibration before traffic.

At power 9 change the steady background after tuning. Require the same
quiet count at both extremes and visibility at all 32 phases at the
dimmer background. Placement keeps 33/33 at ±10% and 17/33 at ±20%.
The fixed window keeps 25/33 and 21/33. Counting one quiet trial at
R+52 cycles per query gives 58–131 µs for placement alone. Allow more
for software, repeats and background estimation. Don't put this search
between transmission and a reply.

## What a received character can establish

**Width.** For depth d below quiet, assume a single interval of
responsive offsets shared by the training flashes. For any two readings
at least that deep within one character, their separation D is a
possible slot separation plus a difference in offsets. The interval
must be at least as wide as the distance from D to the nearest of
the nine intervals [kTmin,kTmax] for k = 0…8. Take the largest bound
from any pair. Use the [period limits](phase.md#give-back-the-clock)
without supplying the sender clock or the slot indices.

For example, two runs at indices 0–1 and 11–12 each establish 201
cycles at that depth. Together they establish at least 291, since
12×201 exceeds the longest bit by 291 and a fraction. A future
interval could lose 90 cycles of total width and still guarantee a
hit on a complete regular grid. A common translation costs nothing.
For a longest gap between usable sample centers H, require at least
H of surviving width. A local change that makes holes inside the
interval needs its own model.

**Depth.** A drop of d places the crossing at least d−1 read ticks
before the ninth read. A repeat can move that late and still register,
assuming a single falling transition and fixed sample times. A
one-count split can prove visibility with zero guaranteed delay
margin. If individual counts may be wrong, first reduce the evidence
to guaranteed depths and reserve room for error on the repeat and
in quiet, as in the [bounded-error argument](joint.md#what-the-reader-learns).

**Dimming.** For the passive charge model we can say more. Assume
constant positive background current B, fixed initial charge, a
resistive pull, voltage-independent photocurrent, no clipping, and
RC at least M ticks throughout the trajectory. Express charge in
units of one tick of B. Let U be the first extra float time that
makes read nine low, and L the last extra time still high at the
earlier read that went low under light. The earlier read is r = P+9−d
ticks after enabling the pull.

1. Two dark trajectories separated by L units at pull onset remain
   separated by at least L exp(−r/M) at that read. Their difference
   contracts at the secant slope of the discharge current versus charge,
   bounded by 1/M.
2. The illuminated trajectory went below a level still high on the
   second dark trajectory. The integrated photocurrent through that
   read must therefore remove at least L exp(−r/M) units. The passive
   pull can only reduce the difference created by illumination.
3. Spending U units entirely at pull onset suffices to trip read nine.
   The same dose arriving partly during the pull is at least as effective,
   since later charge differences have less time to contract. Thus a
   repeat retaining a fraction **U exp(r/M) / L** of the photocurrent
   pointwise suffices wherever the earlier drop reached depth d.
   Use only fractions below one with both boundaries measured.

This ratio cancels B. On the placed 1.403 V unit, U = 51 and L = 342
for a two-count drop. With M = 60 ticks (250 ns, below this model's
37 kΩ × 8.45 pF minimum), r = 68 gives **46.4% retained** rounded up.
For a third count the sufficient fraction falls to 24.7%. This is a
conditional bound on photocurrent. Variable gain, switching charge,
reset history or a changing baseline can invalidate it.

Combine the width and depth bounds. Across all bytes at 16 phases
each, power 18 gives 4,044 of 4,096 records establishing at least
201 cycles at depth two. Of these, 1,948 establish extra width too.
Power 9 gives zero records with that depth guarantee on the same
unit, even though all establish visibility at depth one. The test
checks the inferred sufficient fractions on 256 phases of another
isolated flash. The calculation assumes the character window and
repeatability of training flashes. It cannot tell whether the next
flash actually stays inside the allowance, or certify byte framing.

### How much does the observer know?

The observer can bisect the required power using the node voltage
under a full plateau. For this particular setting the first visible
drop needs about 2.306 µW/cm². At 18 the circuit therefore needs
about 12.8% of the original light. The reader can justify 46.4%
retained in the depth-two cases under the RC assumption above. At
9 the circuit needs about 25.6%, yet this reader can justify **no
dimming at all**. It has no access to the original power or the
plateau voltage. All three comparisons concern a single hit. Seeing
one hit is weaker than establishing framing and visibility from scratch.

## Which electrical uncertainties matter?

For that same 1.403 V setting the measured quiet bracket of 48–51
background ticks corresponds to 60–63.75 fC at pull onset in the
observer's circuit. Compare three scales.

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

At power 9 move the read instant symmetrically relative to a fixed
trajectory until quiet or a plateau hit changes. Placement buys about
0.69 and 0.68 ns on the two nearby units. The fixed settings give
0.145 ns and no separation. A change in pull timing also changes the
trajectory. Neither scale specifies real pad jitter.

The reset and shot examples alone are small against this charge
bracket. They leave input-buffer noise, coupling, supply motion and
the [relationship between CPU timestamps and pad actions](interrogation.md#an-entire-byte-can-look-identical)
open. An independent ±1 count error at every gate is a powerful test
of inference. It cannot estimate the incidence of any of those effects.
