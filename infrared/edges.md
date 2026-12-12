# What can a quiet bit prove?

**A flash that affects three readings is worth designing for.** Two
hits can establish visibility for identical flashes with no margin to
spare. Three can leave an entire sample interval for movement of the
two edges combined. The hard part is knowing how far the edges can
move. A small change in light can make the entire response disappear.

Run `python3 tests/receiver.py --edges` for the [experiment](../tests/receiver/edges.c).
The [reader](edges.c) gets only a regular record, its cadence and two
limits on edge movement. This is a desktop study of the first visible
character. The [stream reader](joint.md) handles other questions,
including gaps. Neither inference runs on the LX7 here.

## Two messages with identical evidence

Take circuit A in darkness with ideal recharge, a 45 kΩ weak pull-up
and a falling threshold of 1.645 V. Use 240 MHz cycles. Float for 12,
pull down for 27, pull up for 24, pull down again and read after 33.
Repeat every 147 cycles. Start light ten cycles after a release.

- Send `FF`. The start hits three times.
- Send `FE`. Give the start the same light and the first data pulse
  the shorter, dimmer waveform below. The **entire 512-bit record**
  is identical. The conditional reader confidently returns `FF` twice.
  Here a short pulse has no common visible interval with the start.
- Keep the incident light fixed and add 60 cycles of float to each
  measurement. The records differ. This costs opportunities to sample.
- Instead raise the threshold just 1 mV. The same quiet search selects
  the same original setting. Now the reader gets `FE` right.

These replays integrate voltage continuously. Both 1 ns and 0.25 ns
maximum integration steps give the same distinctions. The routine
`--sweep` keeps the alias as a counterexample. No decoder can recover
the lost bit from that record alone.

### Another question in the dark

For that pair try 12 cycles floating, 48 down, 27 up, then 22 down
to the read. The answers differ even without light. At the finer
step the observer sees +0.400 and −0.600 mV relative to threshold.
A single pull with arbitrary extra float has [no such fine control](headroom.md#distinctions-the-receiver-cannot-make)
in ideal darkness. The weak pull-up puts charge back in proportion to
how far the voltage has already fallen. Its effect depends on *when*
we turn it on.

Sweep each of A and B ±16 mV in 1 mV steps, zero background, ideal
recharge. Record the last high tick under a single pull. Then record
it for each combination of 12 through 48 cycles in steps of three
for the first pull-down and pull-up. The plain probe distinguishes
**two** groups on A and **three** on B. The 169 shaped probes together
distinguish all 33 settings on each. For each neighboring pair the
observer finds at least one probe with over 0.25 mV clearance on
both sides. The successful probe depends on the pair.

That's information available in principle. It assumes exact timing,
a fixed circuit and repeatable switching. It doesn't identify absolute
voltage across different circuits. In zero light, changing only diode
responsivity leaves **every** quiet answer unchanged in this model.

## Does a flash fit in the gap?

Let G be the time between releases. Measure response by release time
minus pulse onset. Every pulse in a character must cause a hit over
some shared closed interval [L, R]. Additional hits are possible up to
a cycles earlier and b cycles later. Each allowance is less than G.
Require all hits within ±600 cycles of onset, a constant quiet value,
intact samples and no spurious hits. A hit means a lower count than
quiet. One bit per gate suffices here.

For first and last hit times S and E relative to that pulse, the quiet
neighbors and the two hits imply

    S − G < L ≤ S + a
    E − b ≤ R < E + G

A run of n hits therefore establishes at least (n−1)G − a − b cycles
of common response. A width of G covers every phase. We can do better
by combining runs, or by asking only about slots where light could
actually have arrived.

Date runs relative to the first. Round first-hit differences to the
nearest nominal slot. Over eight bits, clock error costs at most 300
cycles and the leading edge costs less than G+a. Keep their sum below
half a bit. At the supported cadences different pulses have at least
one quiet sample between them. Use one unknown period T per 8N1
character, 6250/3 cycles ±1.8%. Intersect the constraints on L and R
across runs to limit T.

For a missing pulse at relative slot k to hide in the open gap from
iG to (i+1)G, **every** observed run j at relative slot h must allow

    iG < Sⱼ + (k−h)T + a
    Eⱼ + (k−h)T − b < (i+1)G

Here Sⱼ and Eⱼ are record times relative to the first hit. Intersect
these strict inequalities at one common T. Every endpoint denominator
divides 3,360. A grid twice as fine preserves endpoints and interiors.
A surviving gap is a reason to withhold judgment. Some surviving
alternatives may be impossible for other reasons.

Try an invisible start one through eight slots earlier. For each
hypothesis use only runs whose first hit precedes the earliest possible
next character. This prevents borrowing a later character's evidence
to dismiss an earlier start. Require a guard of eight maximum periods
plus 1,200 cycles, rounded up to whole gates, before and after the
first hit. Take the maximum of the leading guard as quiet. This can't
rule out a wholly invisible earlier character.

The routine sweep also generates records directly from these rules.
Vary the cadence, clock, shared interval and fringe hits. Include the
next character. Whenever the first character contributes light that
registers, require its true origin to survive and every decision to
agree with that origin and byte.

For a simple example, give every transmitted pulse just one hit at
the preceding grid point, G = 201, a = b = 0, nominal bit period.
Across 256 bytes and phases 0, 15, …, 195, **448 of 3,584** are
determined given the start. Only **22** survive unknown framing.
At phase zero, `40` settles even without universal visibility. For
`01` an earlier start survives. I'd spend more effort getting
stronger evidence from the start than squeezing more out of single hits.

## How long does charge persist?

Use the [voltage solver](../tests/receiver/reference.c) with digitized
capacitance, 3.3 V supply, forward conduction and 40 pF extra below
zero. The rising threshold starts at 58% of supply and moves with
the falling threshold. These are comparison circuits. The drive
resistances stress recharge. No distribution over Sticks is assumed.

| Circuit | Fixed pF | Pull kΩ | Falling V | Gain µA per µW/cm² | Background µA | Drive kΩ |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| A | 2 | 45 | 1.650 | .055 | 0 | 2 |
| B | 4 | 37 | 1.403 | .045 | .3 | 2 |
| C | 5 | 52 nonlinear | 1.320 | .050 + .001 per volt | .1 | 4 |
| D | 3 | 40 | 1.800 | .030 | .6 | 4 |

C adds a 35 ns carrier tail. Use [A(E)](peer.c) at 4.5 µW/cm² with
1.7 µs FWHM and .05/.10 µs ramps. Alternate with 3.6 µW/cm²,
1.5 µs and .10/.15 µs ramps. The 20% dimming is a sensitivity
question. We have no such repeatability guarantee from a sender.

Sweep release offset ±1,032 cycles every 24 and refine detected edges
to about .01 cycles. Narrow holes or islands can escape this scan.
Compare the stronger pulse after quiet with one following heavy
discharge and sustained light ending 1,619 cycles before onset.
Across the four circuits and schedules below the edge shift was
unresolved at this precision. The intervening recharges matter.
Light within one pulse can still affect several successive gates.

We can bound that memory on B. Compare two histories after the light
goes out. Under the same load the larger charge Q has the larger
voltage V. Background cancels, floating cannot increase the difference
and a pull reduces it. During drive through resistance r,

    d(ΔQ)/dt = −ΔV/r ≤ −ΔQ/(r Cmax)

since ΔQ is the integral of differential capacitance between the
voltages. This works even as capacitance changes. Above zero B has
at most 15 pF, so the slowest drive time constant is 30 ns or 7.2
ticks. From −0.5 V allow up to 55 pF until zero. At least 1,649.7 µA
charges it there in under 4.01 ticks. Even an 18-tick drive then
reaches over 2.8 V, resetting the digital input too.

The earliest release we consider is 600 ticks before the next onset.
Subtract the longest pulse (426 ticks) and those 600 ticks from
the shortest bit period. At least 1,019 quiet ticks remain. Since
each drive ends at a release, at least floor(1019/G) full drives
fit. Discard 4.01 ticks from *each* to allow negative starting voltage.
The remaining charge difference as a fraction of the initial one is
at most exp(−2 × 82.99 / 7.2) < 1.0 × 10⁻¹⁰ at G = 354, drive 87.
At G = 117, drive 18, exp(−8 × 13.99 / 7.2) < 1.8 × 10⁻⁷. One short
drive alone gives a much weaker bound. The calculation assumes B's
linear loads, identical subsequent currents and uninterrupted timing.
A carrier tail such as C's needs separate treatment. Even a small
charge difference could change a read exactly on a boundary.

## Let the inference choose the measurement

On B with 87 cycles of drive the shorter flash moves the two edges by
20.9 and 60.8 cycles. Try a = 36 and b = 72 as a common sensitivity
test. Project the sampled response intervals onto 256 bytes at 16
phases and the two clock limits plus nominal. Alternate pulse type
by slot and phase. Each row has 12,288 trials. The observer checks
that where the two intervals fit the assumed motion, no delivered byte
is wrong. Counts are decisions on this grid, with earlier starts
allowed. They carry no probability interpretation.

| Circuit and measurement | G | Quiet mV | Strong / short width in cycles | Determined | With a = b = 72 |
| --- | ---: | ---: | ---: | ---: | ---: |
| B, single pull, drive 87 | 354 | 2.82 | 543 / 461 | 160 | 101 |
| B, split pull, drive 87 | 306 | 2.64 | 515 / 442 | 917 | 392 |
| B, one read, 1/6 reserve | 117 | 2.82 | 394 / 321 | 11,520 | 4,269 |
| C, one read, 1/6 | 174 | 1.80 | 507 / 445 | 10,080 | 10,080 |
| D, one read, 1/6 | 108 | 4.23 | 0 / 0 | 0 | 0 |
| D, one read, 1/12 | 120 | 2.21 | 389 / 317 | 11,520 | 4,352 |

In the first row 9,983 trials have a split. Of the 160 decisions
only 78 establish universal visibility. Local reasoning helps, yet
the larger gain comes from buying more samples with each flash.

The first two schedules use the [aligned timing](placement.md) with
the ninth calibration read as the decision. The split adds an early
pull from tick 12 to 39 and gets its own quiet search. It can help
even with fewer cycles of exposure. On D at drive 87 only the split
shows the short pulse. On C at drive 60 the single pull resolves
3,812 versus 2,343 for the split.

The proposed faster schedule spends one read per release. Across
quiet trials find the last high tick, then [place it](headroom.md)
using two extra-float transitions a read tick apart. Hold drive fixed
within each search. Try drives 18 through 48 in steps of three and
prefer the shortest cadence of at least 108 cycles, the sum of the
edge allowances. This changes reset, placement and cadence together.
The result compares designs, and cannot isolate the value of removing
nine reads. Continuous voltage replays with a following character
settle 12/12 on B and 9/12 on C with 1/6 reserve, and 12/12 on D
with 1/12 reserve. All delivered bytes are correct.

## Can we choose a useful setting in darkness?

With finite recharge we can extend the pull **after** the read and
watch the next gate. This finds a transition on 19 of 33 thresholds
on A and all 33 on B. Ideal recharge erases that clue.

With ideal recharge try two pull-downs separated by a weak pull-up.
Trade three cycles between the pull-downs and change the pull-up
duration to hold the final pull onset fixed. Seek a high with a low
partner. Prefer similar early down and up times, then shorter cadence.
This uses quiet answers alone. Try the [45 kΩ typical](README.md#what-the-node-stores)
and vary the pull-up independently to 30 and 60 kΩ.

| Dark sweep, 45 kΩ | Short width ≥ G, of 33 | Quiet under 1 mV | Determined | Wrong among determined |
| --- | ---: | ---: | ---: | ---: |
| A, plain | 5 | 1 | 17,856 | 2,784 |
| A, paired | 31 | 6 | 81,920 | 2,512 |
| A, paired plus 60 float | 33 | 6 | 44,400 | 0 |
| B, plain | 8 | 2 | 26,608 | 2,704 |
| B, paired | 28 | 11 | 63,295 | 0 |
| B, paired plus 60 float | 29 | 11 | 33,807 | 2 |

Use four phases per threshold here, 101,376 trials per row. Include
all decisions, even outside the assumed edge motion. Every paired
search found a transition. The resulting settings can still lose the
short pulse or leave very little quiet margin. Changing B's pull-up
from 45 to 60 kΩ gives all 33 short widths at least G, with 15 quiet
margins below 1 mV.

I'd use the extra switches first as calibration instruments. The
one-read and weak pull-up schedules are timing hypotheses. They still
owe us a realizable sequence of writes and reads, including switching
uncertainty, injected charge and the cost of keeping up with the data.
The next discriminating question is whether a quiet probe can select
a short, simple receive setting with room for weak light **and** for
movement of the quiet crossing.
