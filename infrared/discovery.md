# What can we learn without knowing the Stick?

Two Sticks can have different thresholds, pulls and capacitances. Even on
one Stick, the same flash can give one reading, two smaller readings, or
two saturated readings. Which comparisons still mean the same thing?

Run `python3 tests/receiver.py --sweep` for the calculations here.
`python3 tests/receiver.py --map` writes the split-pulse intervals to CSV.
All powers are irradiance at the diode. The [component evidence](../docs/hardware/infrared.md)
doesn't supply a distribution over units, environments or users.

## A flash measured in time

Float a charged diode under steady illumination $B$. For a moment, give
all incident light the same voltage-dependent responsivity $S(V)$ and
let light be the only discharge current. Write $P(t)$ for extra light.

$$
C(V)\dot V=-S(V)(B+P(t)) \qquad
\int_{V(t)}^{V_0}\frac{C(v)}{S(v)}\,dv=Bt+\int_0^t P(u)\,du .
$$

After the flash, extend a background-only exposure until the two exposures
give the same endpoint. The extra time is $\Delta t=\int P(u)\,du/B$.
**Neither curve needs to be known.** Even the endpoint voltage can be
unknown. From the same initial state, apply the same pull for a fixed
time after each exposure. Find the exposure duration at which one
digital read changes state. This selects a common endpoint wherever the
readout is monotone and uncensored.

The [voltage experiment](../tests/receiver/equality.c) searches durations
on a 240 MHz grid with a 1.7 µs rectangular flash of 18 µW/cm² over
12 µW/cm². The prediction is 2.55 µs, or 612 ticks.

| Independent voltage integration | Pull ticks | Background ticks | With flash | Difference |
| --- | ---: | ---: | ---: | ---: |
| Digitized C(V), 2 pF, 45 kΩ, 1.65 V | 37 | 1373 | 761 | 612 |
| Smooth C(V), 4 pF, nonlinear 37 kΩ pull, 1.4 V, varying gain | 65 | 1423 | 811 | 612 |
| Second unit with 0.3 µA extra discharge | 58 | 1407 | 991 | 416 |

The third measurement sees a different reference current. If $S$ is
constant, additive leakage $I$ replaces $B$ by $B+I/S$. Different
spectra, history-dependent response, motion and incomplete reset can
also change the comparison. The experiment grants repeatable flashes and
control of both durations. A single unknown flash can't be replayed.

This gives another way to think about selective recharge. During a float,
all histories of equal dose collapse onto one state. Keeping the charge
can increase sensitivity while erasing pulse order. Precharging nearer
the digital threshold reduces the dose required to cross it and the
available background headroom by exactly the same charge. A time-varying
load can preserve order, since early and late charge then decay differently.

## A reset can reveal timing

The [fast circuit](../tests/receiver/pad.c) releases G5 every 2.5 µs,
enables a weak pull-down, and counts ten high reads starting at cycle
548 of 600. Assume complete recharge. Call the drop in count relative
to the quiet reading on either side of the reset $L$ and $R$.

For a rectangular pulse of width $w$ straddling an unread gap $g$, the
visible portions have lengths $(w-g)/2-x$ and $(w-g)/2+x$ at offset
$x$ from the gap center. If both counts are proportional to dose,

$$
x=\frac{w-g}{2}\frac{R-L}{R+L}.
$$

The common scale cancels. For $w=1.7$ and $g=0.2$ µs the multiplier is
0.75 µs. The [phase sweep](../tests/receiver/explore.c) uses actual ramps
and a nonlinear circuit, with the flat top midpoint measured from
2.4 µs past release. It starts every 31.25 ns and narrows observed
transitions to 0.25 ns. Narrow excursions between equal endpoints can
escape. These fractions describe phase lengths, not likelihoods.

| Unit and power | Sum | Both counts between 1 and 8 | Largest ratio error there |
| --- | ---: | ---: | ---: |
| A, 9 µW/cm² | 2–3 | 38.6% | 278 ns |
| A, 18 | 5–6 | 50.4% | 161 ns |
| B, 18 | 3–4 | 38.0% | 288 ns |
| A, 36 | 9–11 | 37.2% | 111 ns |
| B, 36 | 6–8 | 50.0% | 173 ns |
| A, 72 | 9–18 | 0% | — |

A uses the visual capacitance curve, 2 pF fixed, 45 kΩ, 1.65 V and
0.055 µA per µW/cm². B uses 4 pF, 37 kΩ, 1.4 V, 0.045 and 0.3 µA
extra current. Both use 3.3 V. A pull beginning during a flash weights
the late portion differently. A count of nine means the first read was
already low. It says little about the remaining light.

**Saturation can still tell time.** For identical rectangular exposures
and a symmetric flash, the two responses are mirror images even through
the same nonlinear monotone readout. Across repeated flashes, take any
count reached on both sides. The midpoint of its two transition offsets
locates the reset center. At 288 µW/cm² every phase saturates at least
one side, yet the largest midpoint offsets across levels were 7 ns on
A and 28 ns on B. This uses the whole sweep. It does not grant that
precision to one observation.

## The start bit as a clock

Every character supplies the same start flash. For contiguous 8N1
characters of period $T$, suppose a particular count first becomes
visible at an unknown displacement $A$ from the initial start. Each
observation brackets its boundary between neighboring sample centers.

$$
l_i < A+iT \le h_i \quad\Rightarrow\quad
\frac{l_j-h_i}{j-i} < T < \frac{h_j-l_i}{j-i},\quad j>i.
$$

Intersect those bounds for every pair. The trailing edge has its own
displacement. Each other count has its own too. **The clock is shared
even when the displacement is unknown.** The derivation requires a
stable connected interval at each level. It needs no proportionality,
pulse symmetry or common transfer curve between Sticks.

The [experiment](../tests/receiver/explore.c) takes six samples around
each start recognized online. It compares a fixed schedule to extending
the recharge after each decoded character by 229 of 600 cycles. This
extra hold changes the phase of the next observation. It is a desktop
control experiment. The table gives the width of the feasible **bit**
period in ns on A at 18 µW/cm².

| Character and schedule | 4 starts | 16 | 64 | 136 |
| --- | ---: | ---: | ---: | ---: |
| 87.5 µs, fixed | 166.67 | 33.33 | 7.94 | 3.704 |
| 87.5 µs, extra hold | 41.67 | 6.25 | 0.216 | 0.060 |
| 115200 baud, fixed | 125 | 3.25 | 0.523 | 0.221 |
| 115200 baud, extra hold | 125 | 5.95 | 0.121 | 0.058 |

87.5 µs is exactly 35 gates. The fixed schedule always sees the same
part of each isolated start in a string of FF bytes. At nominal baud the
character already advances by 13/18 of a gate modulo one gate. The
payload changes every character. Extra hold can actually cost information
early. Both units at 18 and 288 µW/cm² reach the same final widths in
the nominal case. These are bounds inside a noiseless experiment.
Inter-character gaps, missing starts or changing light can invalidate
the shared displacement. The idea worth taking forward is that we can
move a boundary to learn something, even when we can't calibrate it.

## Which bits does a later character clarify?

The [desktop decoder](envelope.c) keeps every compatible first-byte bit
value for a contiguous burst beginning with a visible start. For each
trial timing, multiply the fractional overlap of a 1.7 µs flash and
a 2.30 µs exposure by an unknown gain. Each lit observation gives an
interval for that gain, one-sided at saturation. A mandatory start or
a reading inconsistent with empty forces a pulse. Intersect those gain
intervals. Every optional pulse can be tested against that common interval
because all other optional pulses may be absent. This projects whole
bit strings without enumerating them. The resulting masks are marginal
possibilities. Their combinations need not be jointly possible.

Use one count of error, five possible baselines within half a count of
the largest observed reading, 25 ns phase steps over ±2.25 µs and bit
periods at 0.02% steps over ±1.8%. This is a finite search in a response
family. A high-censored background, unrecognized start or empty search
doesn't establish physical impossibility. Compare the [framing search](receiver.md)
which allows different message lengths and errors.

Feed only the samples delivered by each successive character end for
`91 ff 00 b6` at +0.6% baud. At 9 µW/cm² bits 0 and 7 of the first
byte are initially ambiguous. By the third character, only bit 0 remains
ambiguous. At 18 µW/cm² the first byte is already determined and the
clock interval narrows from 226 to 30 ns by the fourth character.
An entire erased data slot stays ambiguous through a later start.
Lookahead is valuable only when the reply can wait.

The [online reader](stream.c) asks a narrower question. Assume each
pulse produces at least one drop of two or more counts, with no spurious
drops. Give each hit a possible flash-center interval using a full gate
and up to 2 µs optical duration. Enumerate its possible data slots with
continuous phase and ±1.8% bit-period uncertainty. Intersect the timing
bounds as above. Refuse a missing gate inside a frame or conflicting
bytes. Commit after the last possible data hit. This assumes a valid
stop and does not validate framing on arbitrary interference.

With the fast circuit at 9 µW/cm², a split pulse can produce two drops
of one. In a 136-byte changing payload the online reader gave 28 correct
bytes, 33 wrong, 36 decisions away from a wire boundary and 29 refusals.
At 12.7 µW/cm² it read all 136 correctly. **A clean timing fit is unsafe
when a pulse can disappear.** Keep the original counts, missing intervals
and times available to the next experiment. The [peer substitutions](standard.md#substituting-the-stick)
and [compiled sampler](g5.md#dedicated-input) answer separate questions.
