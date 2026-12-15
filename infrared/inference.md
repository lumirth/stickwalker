# Reading the bytes

The [sampler](design.md) gives us a time and a count between zero and
eight. More light usually means a smaller count. We need to decide
which dips came from flashes, which dips belong together, and which
bit each flash represents. The easy part turns out to be the clock.

## Borrow the clock for one byte

Imagine a sender transmits `56` in hex. The wire carries a start
bit, eight data bits least significant first, then a stop. Every
zero gets a flash near the start of its slot.

```text
slot       0   1 2 3 4 5 6 7 8   9
meaning  start     data         stop
wire       0   0 1 1 0 1 0 1 0   1
flash      *   *     *   *   *
```

Every 8N1 character starts with light. We can restart the timing
calculation there. Take the midpoint of each group of hits. Compare
its offset from the start with multiples of $6250/3$ CPU cycles,
one bit at 115200 baud. Allow 1½ bank periods of relative placement
error plus 2% clock difference per slot. Even at 468 cycles per
bank and the eighth data bit the allowance is

$$
1.5 × 468 + 0.02 × 8 × 6250/3 = 1035.33 < 1041.67
$$

cycles, just under half a bit. The implementation compares integers.
A new start must leave room for the stop after the last zero. Silence
can last longer between characters. Competing or out-of-time marks
invalidate the read. There is no search over likely game messages.

The [decoder](../main/infrared/read.c) starts with `ff` and clears
bits as marks arrive. It groups nearby low readings, takes the
midpoint of the first and last, and measures the elapsed cycles
$t$ since the start. The closest slot is
$\lfloor(3t+3125)/6250\rfloor$. For slot $k$, the clock term in the
error budget becomes exactly $125k$ after multiplying by three.
The calculation takes the same few integers for the last byte of a
144-byte reply as for the first. A single clock fitted across the
packet would also have to explain [pauses between writes](peers.md).

## Is four a low count?

Try `5 4 4 5`. A weak flash split across two exposures could do that.
So could a small change in the background. A later part of the
same packet might tell us which. That's a good reason to keep the
counts until the closing gap.

For a short flash, at least one of two samples separated by three banks
usually represents quiet. Take the larger of each pair. The smallest
of these maxima is evidence for how low quiet itself could have gone.
Also consider `4 5 4`. Two flashes would need a whole bit of
separation. One smooth flash strong enough to lower both sides
would lower the middle too. Allow four as a quiet observation.
A single step below that level can carry a bit. Also look for a dip
of two counts relative to shoulders within eight banks on either side.
This local comparison still works on a brighter stretch of the train.

One more comparison falls out of the feedback rule. Consider
`4 4 3 3 3 3 3 3 6`. The last three steps came with corrections. On
the same monotone voltage curve, advancing the reads one step can add
**at most one high**. At the final rise, two counts remain even after
paying for the tracker's motion. That tells us about a flash at the
tail of the threes. A rise only to five could come from the adjustment
and rounding. With unit spacing we get a second clue. If the
interval visibly shortens on a falling edge, a three **despite**
one step of advance would have been a two at the old delay. The
timestamps distinguish that case from a move hidden by a bus edge.

A shallow pair can also borrow evidence from the bit clock. Look for
other low counts on a stretch with the same bank period. If two
other slots have convincing dips, the pair falls on that clock and
the spaces between slots stay clear, the pair may carry a bit.
An equally low count halfway between slots weakens the argument.
The [closing gap](../main/infrared/read.c) provides another control.
When isolated one-count dips occur there too, the reader can exclude
that level on a steady baseline with the same cadence.

This is a local decision. A hand can shift the light between the
beginning and end of one long reply. The reader checks potential
leading characters against their own quiet level and looks for the
onset of a flash before trimming a clipped entry. After a gap longer
than 95.3 µs, a shallow dip needs another trigger to join the packet.
Otherwise a stray dip could append an extra `ff` to an acknowledgment.

## A bright flash can look shallow

Sometimes the train shows us enough light to insist on local contrast
throughout. A drop of five counts is strong evidence. So is a split
across adjacent banks with depths of at least three and four. On a
repeatable crossing the latter gives over five steps of total motion
after allowing one step of quantization on each side. It also samples
both sides of a recharge. A broad flash justifies keeping only
the bottom of each dip and the counts within one of it. At 468 cycles,
two banks either way are still under half a bit. This separates adjacent
zeros whose shoulders would otherwise touch.

At the strong end even the first read can arrive late. Two adjacent
zero counts mean the interval of phases yielding zero spans a full
bank for a repeatable flash. Two such flashes in the message make
an isolated shallower dip suspect. Estimate the surplus width in
banks by the fraction of zero runs spanning two or more readings.
When that reaches one third, start by looking for zeros. Otherwise
allow one high as well. This estimate works best when phases spread
across the bank.

Now try two fragments from a train that usually reaches zero.

```text
5   1   5          four highs missing in one measurement
5   4   1   5      five highs missing across two measurements
```

The second fragment tells us something the first cannot. The drop
extends past a recharge. The second bank started from a freshly charged
pin and still lost a high read. We keep the deeper count as **one** flash. The same
holds if the counts arrive in the opposite order. Require at least
five highs on both outer banks and use the lower of those two counts
as the local baseline. The two banks share the same lamp and can
share a disturbance, so the evidence lies in the shape of the dip.

A lamp can also change the depth of many flashes within a single
reply. Look for a split bottom with **two nonzero counts adding up to
four or less**. Even at four highs in quiet the flash has removed at
least four between the two banks. Use ordinary contrast for the train.
In particular, `6 3 1 4 6` presents as much evidence as `6 2 2 6`.
The split depends on where the flash landed against recharge.

Try `infrared/run distance --first 38817358 --count 1 --noise-mv 2`.
At 10 cm, 29.45 µW/cm² of signal rides on a 490 µW/cm² lamp with 5%
ripple. Some flashes give two zeros, then a split reads `2 1` in an
eight-byte reply and `3 1` in the next 136 bytes. Insisting on a zero
would change a data bit in each. It would also leave a hole between
clean exchanges at 8.75 and 11.25 cm.

[Counterexamples in the reader tests](../tests/receive.c) help place
the dividing line. An isolated four-count dip can still be followed
by a bit that depends on one count. Repeated drops of four or a
two-plus-three split carry more evidence. Keep the original counts
in a [report](../docs/reports.md) so a different rule can be tried
on the very same observations.

## When does silence mean a one?

Consider a different reader that tries to prove every flash would
be visible. Suppose the set of sampling times that would register
a particular flash forms one continuous interval. If **two adjacent
samples** a period $G$ apart see it, the interval spans at least
$G$. Slide that interval anywhere over an unbroken regular grid.
It must still contain a sample. Identical flashes cannot hide in
the gaps. A single hit alone gives no such guarantee.

Depth buys a different kind of margin. On a falling crossing, a loss
of $d$ highs puts the crossing at least $d-1$ read spacings before
the last quiet high. We can now tolerate that much delay on a repeat
at the same phase. To reason about *every* phase, measure the width
of the response at a chosen depth.

Take a grid of 201 cycles and two runs reaching that depth at indices
0–1 and 11–12 within a byte. Each run alone establishes 201 cycles.
The two extreme observations are 2,412 cycles apart. If the sender
period is within 1.8% of nominal, even the longest bit takes only
2,120.83 cycles, and two of the shortest take over 4,090. The
distance to the nearest possible slot separation is at least 291
cycles. The interval can lose 90 cycles of total width and still
cover the grid, provided it stays connected. A common translation
costs nothing.

### How much light could we lose?

A passive circuit gives a useful bound even without knowing the
background current. Start each measurement from the same charge,
float in a steady positive background $B$, then discharge through
a resistor. Assume the photocurrent is independent of voltage, the
trajectory stays away from clipping, and $RC$ is at least $M$ ticks.
Calibrate by extending the quiet float, in units of one tick of $B$.

* Let $U$ be the first extra duration that turns the last quiet high
  into a low.
* Find an earlier read, $r$ ticks into the pull, that also went low
  under the flash. Let $L$ be the last extra duration that still
  leaves this read high in quiet light.

A charge difference of $L$ at pull onset retains at least
$L\exp(-r/M)$ at the earlier read. The resistor contracts differences
at a rate of at most $1/M$ per tick. The flash beat that trajectory,
so it removed at least that much charge by then. A dose delivered
later has less time to decay. A repeat retaining a fraction of at
least $U\exp(r/M)/L$ of the photocurrent at every instant will still
trip the last quiet high. The unknown $B$ cancels.

For example, $U=51$, $L=342$, $r=68$, $M=60$ give a sufficient
fraction of 46.4%, rounded up. If the ratio exceeds one the bound
tells us nothing about dimming. There can be substantial physical
margin that the digital observations alone cannot establish.

### Learning from both edges

Let a flash in slot $k$ have its first and last observed hits at
$S_k$ and $E_k$. On a complete grid with one run per visible flash,
try a common bit period $T$ and subtract the time of the slot.

$$
s_k = S_k - kT,\qquad e_k = E_k - kT.
$$

Suppose each edge of the response can move by at most $a$ between
any two flashes, including unseen ones. Sampling rounds the edges by
less than a bank. Each set of folded times therefore has spread at
most $G+a$. Every pair gives two linear inequalities in $T$. Intersect
them. For a surviving clock, every flash must cover at least the
interval from $\min(s)+a$ to $\max(e)-a$. If

$$
\max(e)-\min(s) > G + 2a
$$

for every surviving clock, no flash can hide under these assumptions.
The two extremes can come from different characters. We may agree
on every byte without agreeing on the oscillator frequency.

### Why only a few observations can constrain the clock

Plot slot number horizontally and first hit time vertically. A trial
clock $T$ draws a line of slope $T$. Subtracting $kT$ asks how far
above or below that line each point lies. Imagine sliding a ruler with
that slope down from above until it touches a point. Slide a second
ruler up from below. Only the points the rulers can touch can set
the spread. As we change the slope, those points trace the upper and
lower **convex hulls**. Do the same for the last hits.

This also tells us which measurements we can forget. A point under a
chord between two other points will never make the top ruler stop.
A point extreme only at clock rates we have already excluded can go
too. New evidence can only narrow the range of clocks.

How much memory could the remaining points take? Measure hit times
in whole sampling periods $G$, assume $a<G/2$ and let the observations
span $n$ slots. The first and last alone limit the slope to an interval
of width at most $2(1+a/G)/n$, less than $3/n$.

Consider one hull after trimming it to this interval. Each of its $m$
segments has a positive integer horizontal length $d_i$. Its slope
is an integer divided by $d_i$. Consecutive slopes are distinct, so
subtracting them over a common denominator gives a separation of at
least

$$
\frac{1}{d_i d_{i+1}} \geq \frac{4}{(d_i+d_{i+1})^2}.
$$

The sums in the denominators count each length at most twice. Together
they total at most $2n$. Since $1/x^2$ is convex, the smallest total
separation would come from sharing that length equally among the
$m-1$ gaps. That gives

$$
\frac{(m-1)^3}{n^2} \leq \text{total separation} < \frac{3}{n}.
$$

A contiguous 144-byte train spans fewer than 1,440 slots. So
$(m-1)^3 < 4320$ and a hull needs at most **18 vertices**. Even the
more ambitious calculation can fit in little memory. In the firmware
we restart at each start bit, which lets us dispense with the hulls
entirely.

### Where even the length is ambiguous

On a 249-cycle grid consider two hits per flash with first hits at
indices 0, 8, 33, 50 and 67. With $T=67G/8$ these fit the five
flashes of `56` above. The folded first hits in grid periods are
0, −3/8, −1/2, −1/4 and 0. The last hits are one period later.

Give each flash a response from $-G/2$ to $G$ relative to its slot,
extended a quarter cycle at each end. Now try `59 ff` starting two
slots earlier. Its first character supplies the flashes at 0, 1, 4
and 6. The one at 8 is the second start. There's only one extra flash,
the start at −2. Its center in slot time is −16.75 grid periods.
Move both its response edges inward by 63 cycles and the interval
fits strictly between samples −17 and −16. At 62 cycles both samples
still see it.

Even a perfect clock and quiet on both sides leave the two messages
indistinguishable in this example. Better evidence can come from
depth, a shorter gap between measurements, or a tighter bound on
how much the response can change. The production design spends most
of its effort on the first two. The game applies its own
[protocol rules](../docs/protocol.md) to the resulting bytes.

[Next · The other end of the link](peers.md)
