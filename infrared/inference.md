# When does silence mean a one?

One flash changes two adjacent readings separated by G. If the set of
release times that see a flash is one interval, it spans at least G.
Translate the interval anywhere on an intact G-spaced grid. An identical
flash must still be seen. Only now does a blank rule one out.

There are two ways to make that argument stronger. Keep the depth of a
hit to price a weaker repeat. Keep the positions of **both edges** of
every run to learn which clocks and response widths could explain them
all. The first uses a circuit law. The second needs very little physics.

## What depth can buy

Use the [ten-read experiment](measurement.md#place-the-boundary) with
nine quiet highs. Run `infrared/run headroom` for the numerical checks.

**Width.** For depth d below quiet, assume a single interval of
responsive offsets shared by the training flashes. For any two readings
at least that deep within one character, their separation D is a
possible slot separation plus a difference in offsets. The interval
must be at least as wide as the distance from D to the nearest of
the nine intervals [kTmin,kTmax] for k = 0…8. Take the largest bound
from any pair. Use the [period limits](#knowing-a-byte-without-knowing-the-clock)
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
in quiet, including both ends of the comparison.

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

## Knowing a byte without knowing the clock

Use three counts separated by four gates. Flag a hit when both outside
counts are positive, the middle is below nine, and left + right − twice
middle is at least two. With a steady quiet count this keeps a one-count
dip. The [curvature argument](illumination.md#quiet-without-knowing-the-message)
allows this threshold for locally linear quiet crossing time. Three buys
another half-spacing of curvature tolerance. A threshold of five excludes
a spurious contrast made solely by independent ±1 errors on a constant
integer baseline. It can also erase real flashes.

Group consecutive hits. The [reader](reader/listen.c) assumes a contiguous
8N1 train, one unknown bit period T within ±1.8% of 6250/3 cycles,
an intact grid, no spurious runs, and one interval of response per
pulse. Require adjacent pulses to leave a quiet gate between runs.
Allow each response edge to move by at most a = 60 cycles between
any two pulses, including unseen ones. The 60-cycle allowance is an experimental setting.
It includes changes in threshold, waveform
and electrical history to the extent that they act like edge movement.
Splitting a run or losing it altogether can violate the premise.

Opposing ±0.87% rates (IrPHY table 2) give relative offsets from
−1.725% to +1.755%. That motivates the clock band. Motion is different.
Tables 3 and 6 quote 6.5% relative to a pulse (106 ns), §1.4.2 relative
to a bit (564 ns). Appendix A compares leading edges within a byte.
Here a bounds **response** edges across an entire train. It includes
the receiver's own changes. Measure the budget that the words support.

Let S and E be the first and last hit times in a run. Consecutive
visible pulses under complete visibility are at most ten slots apart.
Rounding the first-hit difference to the nearest nominal slot count is
unambiguous here. Ten periods of clock error cost at most 375 cycles
and the leading edge contributes less than G + a. Their sum is below
half a bit. Even eleven shortest periods less G + a exceed ten and a
half nominal periods. A gap that long cannot masquerade as ten slots.

For each relative slot k form the two folded times

    s = S − kT
    e = E − kT.

Across pulses each set has spread at most G + a. Each pair gives two
linear inequalities in T. Intersect them all. An empty interval
contradicts the interpretation. Now ask if **any** surviving clock
allows

    max(e) − min(s) ≤ G + 2a.

If none does, every pulse must cover the common interval from
min(s) + a through max(e) − a, wider than one grid spacing. A hidden
start or a missing data flash is then impossible under the assumptions.
The two extremes can come from different characters. Every compatible
clock gives the same bits even when their values of T differ. This is
a sufficient test. [Individual blank slots](alternatives.md)
can sometimes be settled with less evidence.

Require start hits and empty stops. Allow a leading guard after local
transmission or placement to cover eight earlier slots. Compare two
deadlines. The early reader closes each character 8 × 2,121 + 1,000
cycles after its first hit, plus four gates for the right reference
and grid rounding. This assumes the last run fits that allowance.
The patient reader waits through 10 × 2,121 + G + a cycles after the
last start for a possible successor. It then publishes the whole train
or nothing. A new local transmission abandons outstanding evidence.
No later turn can rescue a decision we already needed. A wholly lost
train, an unseen prefix during acquisition, or a pause that looks like
a delimiter remains a separate problem.

The [synthetic controls](bench/listener.c) generate every byte
beside its complement, at nine phases, three clocks and two response
widths. They also expose the assumptions. Add a 1 µs pause between
dense characters and this particular common-clock fit fails. Put a
one-count dip on two gates in exactly the right empty slot and FF
becomes FE despite a convincing start. No command guess or checksum
enters the reader.

## How much history does the proof need?

Keep the all-pairs calculation as a reference. A second
[integer calculation](reader/clock_fit.c) keeps just the upper and lower
convex hulls of (k, S) and (k, E). Only points extreme for some
remaining T can constrain the next observation. New points arrive
in slot order. Drop points hidden behind a chord and trim ends whose
supporting slopes are outside the clock interval. A discarded point
cannot become necessary when that interval shrinks. Compare rational
bounds by cross multiplication. Check clock feasibility, endpoints and
visibility against the reference after every structurally valid update.

There is a useful memory bound. Measure time in gates so both coordinates
are integers. For a span of n slots, the first and last observations
alone limit possible slopes to an interval of length at most
2(1 + a/G)/n, less than 3/n. Suppose a trimmed hull has m segments with
positive horizontal lengths dᵢ. Consecutive slopes are distinct fractions,
so each separation is at least 1/(dᵢ dᵢ₊₁). This is at least
4/(dᵢ + dᵢ₊₁)². The sums of adjacent lengths total at most 2n, so by
convexity the separations total at least (m − 1)³/n². Thus

    (m − 1)³ < 3n.

For n below 1,840 even a 184-byte train needs at most 19 vertices per
hull, plus one scratch point for insertion. The ordinary runs peaked at
seven. The full clock calculation takes 692 bytes of 32-bit integer
state with the present layout. This bound covers the clock and visibility
calculation alone. The desktop reader retains all runs for comparison,
diagnosis and the early-decision experiment.

## How much repeatability does the reader need?

After accepting a train, replay its runs with different edge allowances.
As a grows, more clocks can fit and more clocks can admit a short
response. Two binary searches suffice. Find the least integer a that
passes the clock constraints, then the greatest for which visibility
still follows. Intersect across accepted trains, allowing a fresh clock
per train. This costs nothing in lookahead beyond that train.

The last three columns in the conversation experiments report the
largest lower bound (`needed`) and the smallest upper bounds for
one-character and longer trains separately (`single`, `multiple`).
The search stops at 124 cycles because the hull bound uses 2a < G.
An empty class also leaves that ceiling unchanged when another class
is present. These are budgets for the inference. The lower bound
cannot tell us the movement of a flash that left no evidence.

See [the conversation results](conversation.md) for the budgets.

### When even the length is ambiguous

One recurring discovery record has two hits per run, with first hits
at gates 0, 8, 33, 50 and 67. These are slots 0, 1, 4, 6 and 8. At
T = 67G/8, within the clock band, the folded first hits in gates are
0, −3/8, −1/2, −1/4 and 0. The last hits are exactly one gate later.
The guaranteed span at this clock is 1.5G − 2a. The all-clock test
still succeeds at 62 cycles. At 63 we can actually construct the
alternative.

Give each visible flash a response from −G/2 to G relative to its
slot, extended a quarter cycle on each end to avoid equality. Compare
two complete 8N1 transmissions.

- One wire byte `56` has exactly those five flashes.
- Start two slots earlier with `59 FF`. The first character adds a
  start at −2 and supplies the flashes at 0, 1, 4 and 6. The flash
  at 8 is now the second start. Move just the first start's response
  edges inward by 63 cycles each. Its interval lies strictly between
  gates −17 and −16. At 62 cycles both gates still see it.

The [constructed count records](bench/listener.c) are
identical at 63 even with quiet on both sides and the exact clock.
The ambiguity belongs to the assumed range of response edges. We
can narrow it by [measuring depth](measurement.md#choose-depth-before-width),
by changing the cadence, or by reasoning about legal messages in a
known protocol state. I prefer the first two. They work even for a
new peer whose message we have never seen.
