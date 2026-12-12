# What the compiled sampler can learn

**Keep the time driving high constant while measuring the effect of
extra float time.** Otherwise even a perfectly dark node can look like
a useful source of background current. On restart, leave room to see
the quiet crossing move in either direction.

Run the [standalone sampler](../sim/README.md#standalone-g5-experiment)
with `--placement` for the comparisons below. The short controls also
run in the ordinary G5 experiment.

The [host search](headroom.c) requests a schedule and sees a count.
The [experiment](../sim/examples/g5/placement.rs) runs the assembled
[packed loop](g5.md#keeping-the-bits) on the K150 model for each request.
It moves assembled NOPs across the pull, the ten reads and the drive.
Every trial starts fresh. Discard two published gates, take the maximum
of the next seven and keep track of disagreements. The [desktop reader](joint.md)
gets a fresh quiet prelude before each burst. Only acquisition runs on
the LX7. The cost of switching programs and online processing is open.

Use the [voltage solver](../tests/receiver/reference.c) with digitized
capacitance, a linear pull and constant gain. Use A(E) light at nominal
clock. Power is irradiance in µW/cm². The main specimen follows B with
4 pF fixed capacitance, 37 kΩ pull, 0.045 µA per µW/cm², 0.3 µA background
and falling threshold 1.403 V. Recharge through 2 kΩ unless specified.
The drive resistances stress the model. They have no assigned likelihood
on G5. Both specimens use a 3.3 V supply and a rising threshold of 58%
of supply.

## A quiet count can measure the wrong thing

Use the [two-transition search](headroom.md) with a sixth of a count
spacing in reserve. In the desktop model, recharge always reaches the
rail. Here the next exposure inherits the previous voltage. Keeping a
minimum cadence by spending unused float time on recharge changes two
things together. Increasing float gives the background more time to
discharge the node **and** gives the driver less time to reset it.

Turn off all light and leakage. With 4 kΩ recharge, sweep the falling
threshold from 1.384 through 1.416 V in 1 mV steps. Variable recharge
produces an apparent reserve on 8 of 33 units. Every repeated count on
those probes agrees. Holding drive time at 87 cycles gives zero such
reserves. The search still finds a quiet count. Keep that fallback
distinct from a measured reserve.

Now put the background back. Send eight bytes, 97i modulo 256 from
i = 0 at 150.17 µs. Each cell counts complete streams at powers **4.5 / 9**
out of 33. Compare the same launch and read shift in each column.

| Recharge | Fixed window | Placement, variable drive | Fixed 60 cycles | Fixed 87 cycles |
| --- | ---: | ---: | ---: | ---: |
| Ideal | 14 / 29 | 33 / 33 | 30 / 33 | 32 / 33 |
| 2 kΩ | 15 / 30 | 33 / 33 | 30 / 33 | 33 / 33 |
| 4 kΩ | 15 / 31 | 19 / 29 | 31 / 33 | 33 / 33 |

No wrong or unmatched deliveries in this grid. Some runs went entirely
quiet. Others refused a byte. The 87-cycle search took 736–1,621 µs
of simulated probe time. Reserve this work for discovery. The fixed
window uses R = 149 with 30 drive cycles. The variable column uses
30 + max(0, 149 − R). Changing the reset budget also changes the cadence
and the sampled phases. The dark control isolates the confound. These
stream totals alone cannot assign a cause or select an optimum.

Fixed time still allows charge left by the previous flash to affect the
next gate. The reserve reported here is extra quiet float time on this
schedule. Applying the [charge bound](headroom.md) would also require
bounding the starting state and checking that a flash has a repeatable
response.

## Make phase mostly disappear

Use nine CPU cycles per register access and a three-cycle pad delay
[rounded up to an APB edge](phase.md#the-other-clock). At 240 MHz the
first read is nominally at R, with P cycles since enabling the pull.
The direct loop issues pull at R−P, pull-off at R+13 and drive at R+22
relative to release. A one-cycle adjustment can move the electrical
pull by zero or three cycles. Only one of three launch residues found
the requested quiet count on the main specimen.

Round R−P **up** to a multiple of three. Move the reads with it.
Budget six extra cycles before pull-off, so pull-off and drive are
always at R+19 and R+28. All writes now share one residue, including
the next release. With 87 drive cycles the cadence is R+115. With
R ≤ 1,997 the packed span R+50 fits 11 bits, even for long quiet probes.

Hold the launch residue throughout each search. All three find R = 239
with 48 extra float cycles still high. Start listening again on each
residue. If we keep the original reads, three of nine combinations hit
the ceiling of ten. Move the ten reads two cycles later **without moving
any write**. The quiet count is now observable in all nine.

| Calibration launch | P | Quiet at restart 0 / 1 / 2 |
| ---: | ---: | ---: |
| 0 | 59 | 7 / 9 / 8 |
| 1 | 61 | 5 / 7 / 6 |
| 2 | 60 | 6 / 8 / 7 |

Why it works here matters more than the values. An unknown common
delay shifts the crossing index for quiet and lit gates equally.
Subtracting from the newly observed quiet count cancels the shift
until a crossing clips. Hold light fixed relative to release, sending
00 61 C2 23 at power 4.5 and 120.17 µs plus the pad shift. Within each
row every depth through 500 µs agrees across all three restarts. All
nine bursts decode. A changing delay within a burst or an independently
late pull can still [change the evidence](interrogation.md#an-entire-byte-can-look-identical).

Cycling through residues **between** search queries loses the setting
at all three initial phases. The first reconstructed CCOUNT modulo three
exposes the mismatch here. Alternatively take the minimum over three
distinct residues per query. All three starting orders find the same
setting as launch zero and the fixed-delay control, costing 2,517 µs
instead of 839 µs. I favor keeping a single residue during the search.
That assumes a stable clock relationship and a common time origin.

## Ask a second question before reusing a setting

On the main specimen, add 48 and 51 float cycles to the selected R.
Read nine is high then low. Test a wider interval too, using 24 and 96
extra cycles. Each pair costs two 20 µs quiet probes here. Keep the same
calibration phase. Change the background, then send the same four bytes
at power 4.5 with launch zero.

| Background change | Operating quiet | Close pair | Wider pair | Bytes delivered |
| --- | ---: | --- | --- | ---: |
| −50%, −30% | 7 | 9, 9 | 9, 9 | 0 |
| −20% | 7 | 9, 9 | 9, 9 | 4 |
| −10%, −5%, −1% | 7 | 9, 9 | 9, 8 | 4 |
| None | 7 | 9, 8 | 9, 8 | 4 |
| +1%, +5% | 7 | 8, 8 | 9, 8 | 4 |
| +10% | 7 | 8, 8 | 8, 8 | 4 |
| +20% | 6 | 8, 8 | 8, 8 | 0 |

The wider pair asks whether the boundary still lies roughly between
half and twice its old distance. It can prompt recalibration before
quiet changes. It also flags working cases. Neither pair measures
the next flash or guarantees that the background stays put.

Quiet itself is an assumption. Inject two zero bytes at power 36 into
each fresh calibration probe, starting at 0 through 7.35 µs in 1.05 µs
steps. At backgrounds 0, 0.1 and 0.3 µA, the maximum-count search
reproduces the clean result including reserve in 0, 4 and 8 of eight
starts respectively. In darkness it finds apparent reserve in all eight.
Within-probe disagreement withholds the reserve in all 24 trials.
Uniform contamination could escape that check. These repeated launches
test a controlled disturbance. Live acquisition remains open.

## More light per reading can cost evidence

With zero background use A, 2 pF fixed, 45 kΩ, gain 0.055 and thresholds
1.638 through 1.662 V in 1 mV steps. Give the quiet fallback more float
time at the same pull and 87 drive cycles. Send the same four bytes at
120.17 µs. Count any drop after 120 µs and complete bursts separately.

| Cadence | 264 | 303 | 363 | 438 |
| --- | ---: | ---: | ---: | ---: |
| Any drop at 4.5 | 15 | 20 | 25 | 25 |
| Complete at 4.5 | 12 | 12 | 12 | 10 |
| Complete at 9 | 25 | 25 | 25 | 24 |

Longer exposure looks attractive for noticing a peer. For deciding
bits I'd keep the opportunities to see a split. One launch per setting
cannot establish coverage over arrival phase. A claim about visibility
still needs [evidence from the light](headroom.md), especially when
there is no electrical reference in the dark.
