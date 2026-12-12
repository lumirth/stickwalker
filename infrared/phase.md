# When does silence mean a blank bit?

A flash that reaches two adjacent readings can tell us something about
flashes we haven't seen yet. Imagine sliding a single flash past one
exposure. Suppose the offsets giving a detectable drop form one interval
of width $W$, the same for every exposure and flash. Repeat the exposure
every $G$ cycles. Two hits from the same flash put two points $G$ apart
inside the interval. **Every arrival phase must then give at least one
hit** in an uninterrupted train. At an exact boundary the observed
endpoints themselves are included.

This argument needs neither a calibrated gain nor an exact sender clock.
It needs a reason to trust both hits and to expect the response to repeat.
Missing samples, motion, varying pulse widths and residual charge can
break it. A single hit leaves the width open. [Depth and spacing](headroom.md#what-a-received-character-can-establish)
can establish how much width could be lost and still guarantee a hit.

Run `python3 tests/receiver.py --cadence` for the [desktop experiment](../tests/receiver/cadence.c).
The [compiled control](#the-other-clock) uses the same inference on a
different circuit calculation.

## The attraction of 625 cycles

At 240 MHz the [nominal walker bit](../docs/hardware/peers.md#walker-clocks)
lasts $T=6250/3$ cycles. Write $T/G=m/n$ in lowest terms. Consecutive
8N1 starts visit $n/\gcd(n,10)$ phases. The stop is exactly nine bits
after the start, so they share a phase when $n$ divides nine.

| Cycles | Readings per bit | Distinct start phases | Gates to stop |
| ---: | ---: | ---: | ---: |
| 600 | 125/36 | 18 of 36 | 31.25 |
| 625 | 10/3 | 3 of 3 | 30 |
| 375 | 50/9 | 9 of 9 | 50 |
| 250 | 25/3 | 3 of 3 | 75 |

At 625, seeing three successive starts teaches us how to see a flash
at every data phase. At the exact clock, three isolated one-count drops
at readings 1, 34 and 68 settle an entire string of FF bytes. After
one, two and three characters the first byte's possible extra flashes
have masks DB, 92 and 00. Erase reading 11 and bit 2 remains open.
A stop is a required blank. Its alignment alone proves no visibility.

## Give back the clock

The [reader](phase.c) gets initial-high counts from ten reads per gate,
a regular cadence, one to three contiguous characters and a bound on
period error. The first flash center lies within one bit of the first
gate center, on or after it. This grants coarse acquisition and length.
It does not give the reader the actual phase, gain, quiet count or bytes.

- Allow each count an independent integer error of at most $e$. Take
  the lowest consistent quiet count, the peak minus $e$ clamped at zero.
  Any higher solution can be capped there. Each gate now has a minimum
  and maximum possible drop. Erasures impose no constraint.
- Assign mandatory drops to ordered non-stop slots. A flash can affect
  gates within 600 cycles either side of its center. This encloses the
  half spans of a 625-cycle gate plus a 2 µs flash. Distinct flashes
  cannot give adjacent hits here since $T-1200>625$ even at −1.8%.
  Intersect the resulting intervals for the first center, eliminating it
  pairwise to bound $T$.
- For each depth, take the smallest interval containing all required
  offsets $iG-kT$ reaching at least that depth. The intervals nest.
  They give a common weakest response. A proposed flash fits exactly
  when this response respects every gate's upper bound. Starts and
  assigned flashes must fit. Other flashes can be tried one at a time
  with every remaining data slot blank.
- Ordering changes only at $T=(i-j)G/(k-l)$. Use rational arithmetic
  and one interior point between successive changes. A tie can only
  add constraints for a fixed assignment. Test singleton periods
  explicitly. Union the possibilities **per bit** across solutions.
  Combining arbitrary bits from those masks can give an impossible word.

On [unit A](discovery.md#a-reset-can-reveal-timing), send `91 F7 4A`
with the A(E) waveform at 4.5 µW/cm². Use complete recharge, a first
read 52 cycles before the next release and 44 cycles after pull onset.
Repeat at 48 evenly spaced starts over one cadence. Each entry counts
fully determined correct triples. The first three columns use **the
same samples**. For the last two, change the transmitted period and
keep the ±1.8% search. These are sensitivity experiments.

| Cycles | Exact | ±1 ppm | ±1.8% | Sender −0.87% | Sender +0.87% |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 600 | 41 | 41 | 41 | 46 | 18 |
| 625 | 48 | 18 | 18 | 42 | 41 |
| 624 | 42 | 42 | 35 | 46 | 41 |
| 375 | 48 | 48 | 48 | 36 | 48 |
| 250 | 48 | 45 | 45 | 48 | 48 |
| 249 | 48 | 48 | 48 | 48 | 48 |
| 200 | 48 | 48 | 48 | 48 | 48 |

All other outcomes here were ambiguous. Even a tiny timing change lets
an unknown response boundary fall between two formerly identical phases.
The counts describe what this response family can prove. They do not
predict how often physical flashes land at a boundary. Payload matters
too. With only starts lit at 249 cycles the last two columns fall to
20 and 40.

## A flash on the boundary

On unit B, begin ten reads 60 cycles after pull onset. Release every
625 cycles. Send `FF FF FF` or `FF FF BF` at 5 µW/cm² starting at cycle
488. The extra flash in slot 27 is exactly 90 gates after the start at
nominal baud. It changes reading 91. Shorten both messages' bit periods
by one part per million. The extra flash moves just 0.05625 cycles
earlier and **all 100 counts agree** between messages. Both have three
drops, at 1, 34 and 67. Insisting on the exact clock now gives a unique
wrong answer for the second message.

This deliberately selected edge illustrates a discontinuity. The
[charge](node.c) and [voltage](../tests/receiver/reference.c) methods
agree under the same equations. Neither establishes picosecond accuracy
for a physical Stick.

## Let the quiet readings choose the exposure

Keep releases 625 cycles apart. Move the pull and reads together, giving
unused time to recharge. Call the first read cycle plus 52 the length.
In B's 0.3 µA background the quiet count falls from nine to eight between
lengths 542 and 543. That extra cycle removes only 0.00125 pC. A weak
flash can now miss the next count boundary almost everywhere.

| Length | Width at 4.5 µW/cm² in cycles, charge / voltage | Phase coverage |
| ---: | ---: | ---: |
| 542 | 920.19 / 920.13 | 100% |
| 543 | 32.71 / 32.71 | 5.2% |

Find the last length before the transition from quiet readings and
back off by one thirty-second, rounded down. At length 526 both
messages above are uniquely readable even with ±1.8% period uncertainty.
The third start now gives two adjacent drops.

Try 20 steady background currents from 0.05 to 1 µA in 0.05 µA steps.
18 show a transition in lengths 220–625. For these, require a stable
quiet code and $W\ge625$ for a one-count drop at 4.5 µW/cm² at the
center and both indicated extremes. The final row grants a preview of
the brighter background during tuning. It searches for the longest
length still above the original full-length quiet code at that extreme.

| Choice | ±2% | ±5% |
| --- | ---: | ---: |
| Full length | 6/18 | 0/18 |
| Right at the quiet edge | 0/18 | 0/18 |
| Back off 1/32 | 17/18 | 0/18 |
| Back off 1/16 | 10/18 | 5/18 |
| Observe the excursion | 18/18 | 8/18 |

This is a way to spend measured background headroom. It assumes quiet
access, monotone discharge and a suitable read delay. It gives no
bound on unseen fluctuations. The width scan checks connectedness every
four cycles and refines the edges. Narrow holes or islands could escape.

## Why shorten a gate?

For rectangular light of width $w$, unread gap $g$ and minimum required
overlap $h$, sliding the pulse gives $W-G=w-g-2h$ whenever both pulse
and exposure can supply $h$. The excess width is independent of cadence.
Even with ramps and a nonlinear pull, on A with zero background the
early edge stays fixed once the flash ends before the pull. The late
edge moves with the pull once the flash starts after release.

At 9 µW/cm² a one-count drop gives $W-G$ near 232 cycles for 200 through
625. At 200 that means **two readings at every phase**. Yet at 18 µW/cm²
a 200-cycle gate never gives a three-count drop. Allow one count of error
on either side and no hit is forced. At 249 cycles, 39 of 48 nominal
triples resolve with that allowance and the wide clock search. The cost
of shorter gates also includes more frequent service and storage.

## The other clock

Run the [standalone K150 probe](../sim/README.md#standalone-g5-experiment).
Use the [dedicated loop](g5.md#dedicated-input), nine-cycle register
accesses, delay 38 and finite recharge. Send `00 91 F7 4A` at 2.11 µs.
Give the host three characters' worth of complete gates starting with the
first timestamp at or after 83 µs. Cross 4.5, 9, 18 and 144 µW/cm² with
the three sender periods above, one launch per case. All seven cadences
resolve all twelve triples with a fixed three-cycle pad delay.

Now round pad actions up to an 80 MHz edge after that delay. Leave CPU
timing unchanged. At 625 and 250 cycles the unlit counts repeat 9, 8, 7.
At 200 they repeat 7, 8, 9. The stationary model has no fit in any of
those lit trials. Estimating the quiet count separately by CCOUNT modulo
three and clipping drops to the common range recovers 11, 11 and 12
triples respectively. At 600, 624, 375 and 249 one bus phase repeats
and all twelve resolve directly.

This is a timing hypothesis. The simulator doesn't establish the silicon
delay. A regular CCOUNT trace alone cannot certify equal exposures.
Competing traffic can also change instruction timing. The question for
a live sampler is which repeated measurements can establish visibility
while the peer is already sending.

## Learning quiet while receiving

Suppose the timing effect repeats every three gates. At 625 cycles a
stop still shares its start's bus phase, 30 readings later. But the
three starts repeat their optical alignments after **100** readings.
That moves each alignment on by one bus phase. Covering all combinations
now takes nine starts. The same applies at 250 cycles with 75 and 250
readings respectively. A matched start and stop can cancel a repeatable
offset once framing is known. Can we learn the quiet level even earlier?

Let $D$ be the spacing of successive readings of **the same kind**. The
support bound above permits a flash to affect a span of at most 1200
cycles. Suppose centers of successive flashes are separated by at least
$T_{min}=12275/6$ cycles, even across characters. Two useful cases follow.

- If $D+1200<T_{min}$, successive affected readings must share a flash.
  At most $1+\lfloor1200/D\rfloor$ in a row can do so.
- If $1200<D<T_{min}$, affected readings in a run must come from distinct
  flashes. Each step moves the reading earlier relative to its flash by
  at least $T_{min}-D$. At most $1+\lfloor1200/(T_{min}-D)\rfloor$ fit.
  At 625 cycles, $D=1875$ and eight can fit. The ninth ensures a quiet
  observation somewhere in the run.

One more reading than the maximum run guarantees a quiet reading per
kind. With stable baselines, light only reducing counts and no errors,
take each kind's maximum. No frame timing or identification of individual
quiet gates is needed. At 625, 250 and 200 cycles the sufficient windows
cover 27, 9 and 12 total gates respectively. The first takes about 70 µs.

The [compiled probe](../sim/examples/g5.rs) checks every sliding window
after ten startup gates against the same program run without light. All
79,680 per-phase maxima matched across both timing hypotheses and seven
cadences. These windows overlap. The calculation grants regular sampling
and one source. Tails, interference, changing background and incomplete
recharge can invalidate the bound. Learning a steady count also doesn't
tell us whether that count is sensitive to a dim flash.

Give [the inference](phase.c) each phase's own baseline **and its own
nested response intervals**. Keep the clock, flash assignments and data
common. The same twelve triples resolve at every cadence under both
timing hypotheses. The decoder still gets the coarse three-character
window. Only the quiet estimate was tested without framing.

There is a cost to admitting distinct responses. Try a single character
with counts of nine everywhere except eights at readings 1 and 2. With
one common response these two hits imply FF. Allow three repeating
responses and **each data bit can take either value**, even though all
three quiet levels agree. A useful split flash must teach us something
about the exposures we will actually repeat.
