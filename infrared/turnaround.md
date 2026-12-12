# What survives our turn to speak?

We know the bytes we sent. We can also watch the pin that commands
the LED. That gives us a clock, a pattern of different gaps and many
copies of the same electrical action. The most useful experiment may
be to **keep measuring through our own transmission**.

Three questions require different evidence.

- When did the last switching edge pass?
- When would a quiet reading look the same as before?
- When would the same incoming flash give the same reading as before?

The second can be true while the third is false. Even then we may
have enough contrast to read the reply. My favorite use of the
transmitter is to [compare two histories](#two-gaps-that-give-the-game-away).
We can sometimes tell that something has changed before a single
reading escapes the old range.

## How long do we have?

Run `python3 tests/peers.py --turns`. A [write observer](../tests/peers/world.c)
records the bursts in the [original pair comparisons](standard.md).
For each outgoing burst, find the next incoming start before we send
again. Measure from the end of our last stop bit. Then ask what the
gap would be from the last high if we commanded a 3/16 pulse at the
start of each zero slot at the same rate.

| Conversation at a facing 5 cm | From end of stop, µs | From last high, µs |
| --- | ---: | ---: |
| Independent discovery probes, starts 150 µs apart | 63.19 | 78.93 |
| Walker trade, 52 subsequent changes of speaker at nominal rate | 119.74–144.15 | 138.18–178.47 |
| Same trade, rates displaced by ±0.87% in opposite directions | 125.91–146.87 | 144.18–171.50 |
| HGSS status and registration refusal, three incoming turns | 1,458–3,913 | 1,500–3,929 |

A final zero data bit leaves the rest of its own slot and the entire
stop bit. Each trailing one in transmission order adds a slot. With
`b` such ones, the tail is `(2 + b − 3/16) / baud`, at least 15.73 µs
at 115,200. The original walker pulse in this model lasts 1.775 µs
and leaves at least 15.59 µs. **Specify the origin.** ESP32-S3 TRM
v1.8 §26.4.7 places the UART high in cycles 9–11 of 16. That would
move the last fall half a bit later relative to serial completion.
Shifting the whole train preserves the intervals between flashes.

The [walker](../tests/peers/walker.c) runs the original protocol with
a modeled clock. The receive decision follows the last byte becoming
available, with watch-clock quantization. The sender also waits two
counts after a packet before draining the UART. A bare discovery probe
bypasses that path. The cartridge run assumes a 4 ms poll and a 1 ms
pause. These are successful examples under the [peer timing
assumptions](peers.md), far too little evidence for a fixed mute time.
An independently starting walker owes us no processing delay at all.

## The peer can shade the instrument

Imagine aiming at a device against a bright window. Moving closer
raises the peak of each flash but removes part of the background that
was helping discharge G5. Can the peak **including** background even
reach the old quiet current?

Take the [2,856 K cone](illumination.md#what-does-the-diode-face) at
1,000 unobstructed lux. Place a centered opaque disk of radius 2 cm
in front of it. Keep the disk's face dark except for our own light.
The walker emits 3.6 mW/sr toward us. For our separate outgoing path
take the [conditional](../docs/hardware/infrared.md#stick-to-peer)
2.1 mW/sr with a 10° half-intensity angle.

| Distance | Shaded quiet, µA | Peer peak added, µA | Own diffuse return, µA | Flashes marked with 20 cm setting | After placement | Readings changed by own return after placement |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| 20 cm | 21.780 | 0.405 | 0.0014 | 46 | 46 | 0 |
| 10 cm | 18.109 | 1.620 | 0.0147 | 0 | 46 | 0 |
| 5 cm | 8.257 | 6.480 | 0.0855 | 0 | 46 | 0 |
| 2.5 cm | 0.277 | 25.920 | 0.3462 | 46 | 46 | 103 |

At 10 and 5 cm the entire eight-byte reply leaves **identical
records** with the peer present and removed on the old floating
setting. Even the peaks are below the previous background. At 2.5 cm
the peaks clear it again. The old quiet count clips at nine in all
three nearer positions. That alone tells us to reconsider placement.
New quiet probes place five highs using free discharge at 20 cm and
a pull-down at the other distances. Now the peer changes 94, 105,
120 and 153 readings respectively. The [local comparison](illumination.md#quiet-without-knowing-the-message)
marks every flash in these four replays. This measures visibility,
one orientation and one start phase per row. It says nothing about
decoding or how quickly we can retune during motion.

For the [calculation](../tools/ambient.py), let `A(θ)` be the
diode's angular response including projection, and fit `cosⁿ θ` to
half intensity at 10°. The patch sees another three powers of cosine
from distance and projection. For [Lambertian reflection](https://cave.cs.columbia.edu/Statics/monographs/Radiometry%20and%20Reflectance%20FPCV-3-1.pdf#page=14)
with reflectance ρ = 0.5 and coincident axes, the equivalent return
in µW/cm² is

```
(2100 / d²) × 2ρ × ∫ cosⁿ⁺³ θ A(θ) sin θ dθ,  from 0 to atan(2/d)
```

Use cm and gains of 0.060 µA per µW/cm² at 940 nm and 0.045 for
the peer. A perpendicular mirror returning 4% instead gives 0.0504 µA
at 5 cm via a virtual source twice as far away. Actual device shape,
emitter offset, direct leakage, surface finish and near-field behavior
could change both results. The experiment supplies the incoming packet
independently. At 20 cm even the hypothetical outgoing axial peak is
only 5.25 µW/cm² before spectral losses, below the 9 µW/cm² peer
reference. A receiver comparison cannot promise a two-way link there.

## Keeping a clock for our own actions

Run the [compiled sampler](../sim/README.md#standalone-g5-experiment)
with `-- --turn`. The first walker handshake after discovery gives us
47 outgoing flashes in eight bytes (`50 a8 90 41 fc d2 30 17`).
The [experiment](../sim/examples/g5/turn.rs) schedules that pattern
on G46, then the 46 flashes of the corresponding eight-byte reply
122.45 µs after our nominal stop. Replay the same G5 actions with
each source removed separately. Only the observer gets those controls.

The LX7's `EE.GET_GPIO_IN` reads eight dedicated inputs at once. Route
G5 and G46 to inputs 5 and 6 (TRM §§1.5.2.2 and 6.11, signals 226
and 227). Keep G46 in place of the last of ten G5 bits. This costs
one sample and no extra instruction or record space. A marker every
249 cycles at 240 MHz is closer than either the 1.63 µs high or the
shortest 7.05 µs low. Two successive high markers bracket a whole
measurement inside one high. The same reasoning applies to lows.
A longer gap breaks that inference.

On specimen B at a steady 22.05 µA, five G5 samples read high in
quiet. Group each reading by the previous and current G46 markers.
Here are counts of readings that changed during the outgoing packet.

| Imposed cause | Low–low | Rising | Falling | High–high |
| --- | ---: | ---: | ---: | ---: |
| 0.405 µA return with 35 ns response | 0 | 36 | 33 | 27 |
| Input threshold 28 mV higher during high | 0 | 45 | 2 | 27 |
| 0.165 pC on each transition, opposite signs | 0 | 34 | 34 | 0 |
| Return plus transitions | 0 | 37 | 37 | 27 |

The current and threshold cases give precisely two highs in all 27
interior records. A brief disturbance alone leaves all 27 unchanged.
The edge example charges on the rise and discharges on the fall over
25 ns, on the scale of 50 fF times 3.3 V. These are competing
explanations, with deliberately chosen magnitudes. A sustained
electrical current identical at G5 to a photocurrent remains
indistinguishable. The marker cannot establish LED power or output.

## Two gaps that give the game away

Suppose extra current only discharges the node. At fixed timing and
load, no amount of reflected light can change five quiet highs to six.
In all three nearer placements the first complete low interval between
G46 markers gives nine highs, just 2.075 µs after the first high
marker. That is cause to check the old setting even if we never see
an echo. The changed placement was already present before the packet.

Now let the background change **during** the packet. Use the
[illumination ramp](illumination.md), 0.405 µA over 1.389 ms, starting
on our first flash. Try both signs and a steady control. Add a response
to G46 equivalent to 2 µA during a sustained high. For falling background
we get two very different answers.

| Response time | First count above five inside the train | Count just before reply |
| --- | ---: | ---: |
| 35 ns | Six at 195.05 µs | 7 |
| 86.81 µs | Never | 7 |

In the second case the accumulated response masks the falling
background. Look at just two readings inside the outgoing train.

- After pulse 2 we saw four highs.
- After pulse 32 we saw five. Both of the two most recent pulses
  are **younger** than their counterparts after pulse 2. There are
  also 30 earlier pulses available to contribute.

Equal pulses with a repeatable, additive, nonnegative, fading
effect on each read could only move the count down or leave it
alone. The count went up. We can reject that explanation 447.16 µs
after the first high marker, about 247 µs before finishing the
packet. Neither reading has to be quiet. Neither has to exceed five.
The [comparison](../sim/examples/g5/turn/inference.rs) uses the
known wire pattern and elapsed cycles. It starts four low markers
into each gap to avoid the immediate switching edges.

**Does unequal pulse width undo this?** The modeled highs last
390 or 393 CPU cycles after bus rounding. Match them newest first.
Comparing equal fractions along each high, the two younger pulses
have at least 0.340 µs advantage even allowing three cycles of
relative rounding. One extra pulse is at most 83.63 µs old.
Consider any exponential tail with time constant τ in µs, under
steady background, identical gain per unit high time and identical
measurement actions.

- At short τ the advantage alone suffices. Even a short high beats
  a long one if `390 exp(0.340/τ) ≥ 393`, up to about 44 µs.
- At long τ ignore the advantage. The two shorter highs could lose
  at most six cycles of integrated weight. One extra high contributes
  at least `390 exp(−83.63/τ)`, enough from about 20.1 µs onward.

The intervals overlap. Every such component gives the same ordering,
so **any positive mixture** of them does too. This argument assumes
the settled response at the read is an ordered function of these
weighted histories. Changing pulse power, signed switching effects,
a different reset history, timing error or a moving threshold can
also break it. The Stick has evidence against the joint assumptions.
Only the experimenter knows which one changed.

The test is asymmetric. Increasing background produces no reversal
here. A more restrictive [single-decay test](#can-we-learn-recovery-before-the-reply)
detects both directions of drift in the slow case, but also rejects
a stationary combination of two decays that preserves the ordering.
All six replays retain local contrast on every incoming flash.
I'd use a reversal to **recheck placement while continuing to listen**.
Silence from this test gives no assurance that calibration is current.

## Measuring a fraction of a count

An earlier read needs more light to move it. Our flashes keep
arriving at different points in the measurement. Can we estimate
the required exposure from that progression without knowing the
intensity of the return?

Suppose the fifth high occurs `m` cycles before the quiet crossing.
Three otherwise identical units are placed at five highs, the fifth
169 cycles after release. A separate voltage calculation gives the
first numeric column. It uses the same circuit model and resolves
the next crossing in steps of 0.001 cycle. The estimates beside it
use the packed readings and the outgoing wire pattern only.

| Falling threshold | Quiet reserve m | Sharp response, assumed immediate | 35 ns response, allow 0–9 cycles lost per read |
| --- | ---: | ---: | ---: |
| 1.400 V | 0.845 | 0.699–1 | 0.644–1 |
| 1.403 V | 0.527 | 0.438–0.786 | 0.251–1 |
| 1.406 V | 0.210 | 0.135–0.484 | 0.020–0.783 |

These examples deliberately give us a useful 0.405 µA return. Count
back `d = 0, 1, 2` cycles from the fifth read. With free discharge
at constant current I, the remaining charge is proportional to
`I(m + d)`. Even voltage-dependent capacitance cancels. At additional
current S, a rectangular pulse needs this many cycles of exposure

```
D(d) = k(m + d)                 k = I/S
```

We can measure the **slope** k from differences between the reads.
Then we can ask what fraction of that slope accounts for the first
read's exposure. A threshold jump acts too quickly to supply a
resolved positive slope here. Adding edge charge to the current
also spoils the fit. Failure to resolve a slope alone cannot diagnose
a cause.

For each rise subtract the intended slot time from the first high
marker's timestamp to get t. Absorb the constant timestamp offset
into the unknown origin B. The previous low and current high require
`t − 249 − 1.5 < B ≤ t + 1.5`, allowing rounding to the nearest bus
tick. The 47 intersections leave 10.7 CPU cycles in this example.
The read of interest is `5 + d` cycles before its marker.

- A surviving high puts a lower bound on `B + D(d)`. Credit only
  guaranteed exposure since release, less any allowed loss.
- A low puts an upper bound on it. Credit all the time since onset,
  even if some arrived during recharge.
- Difference every pair of bounds and divide by their read separation
  to bound k. Intersect the implied ranges of m with [0, 1]. These
  are outer intervals. Overlap can mean our inference is loose.

A different assumption is that one exponential response with unknown
time constant τ up to nine cycles applies throughout. The integrated
rise after t cycles is `t − τ + τ exp(−t/τ)` in equivalent bright
cycles. Use one shared origin `Q = B + τ`, bounding the exponential
remainder by its value at nine. Falling markers also constrain B.
On the trailing side, a high implies a lower bound on `D(d) − Q`.
For a fall y cycles after release and a read at T, the exposure is
at least `y + τ − τ exp(−(T−y)/τ)` up to the tiny incomplete rise.
The pulse began well before release. Leftover discharge from before
release can only increase exposure here. A low is harder to use for
that reason. The shared fit allows 0.1 exposure cycle for numerical
error and previous history, a sensitivity choice.

Shift the entire packet by one 80 MHz bus tick at a time through
all 83 alignments of the sampler. For each alignment, ask whether
the inferred lower bound for the 1.400 V unit exceeds the upper
bound for 1.406 V. A second view means intersecting each unit's
intervals from two replays, conditional on the same quiet reserve.
The last column counts all ordered pairs including repetitions.

| Evidence with 35 ns response | Single views separated / 83 | Two views separated / 6,889 |
| --- | ---: | ---: |
| Rising markers, independent loss allowance | 12 | 2,602 |
| Rising markers, shared exponential | 20 | 3,868 |
| Also date the falling G46 markers | 31 | 4,831 |
| Also use surviving G5 highs at the fall | 31 | 4,831 |

The useful extra evidence here was **better timing of our own
output**. In the first alignment the last two rows give 0.712–1
and 0.041–0.688, barely separated. An impressive result at one
alignment tells us little about the next. The second view is a
thought experiment about phase diversity. We don't get to repeat
an arbitrary packet, and the instrument has to justify carrying
the reserve forward. I'd keep this as a diagnostic. It needs a
repeatable return of suitable strength, stable clocks and no
competing electrical change.

## Can we learn recovery before the reply?

Counting the last changed reading between pulses can be wildly
optimistic. Often the next pulse arrives before recovery. A better
question is whether the **ordering** of the readings fits the memory
we think we have.

Take equal pulses with a single decaying response, initially at
rest. In a low interval after a pulse, the remaining current is
proportional to a sum over all earlier pulse starts x.

```
z(t) = Σ exp(−(t − x) / τ)
```

Unknown constant gain, pulse duration and timing origin multiply
every sample by the same factor. For the same G5 action and background,
any surviving high at a particular read requires less disturbance
than any low at that read. This is a testable hypothesis about the
whole instrument. It can fail if resets retain significant independent
history.

Take only the outgoing train up through its final high marker.
Start at the fourth low marker of each completed gap, giving 442
observations. Try 1,201 logarithmically spaced time constants from
1 µs to 10 ms. For each of the first five reads require the largest
z giving a high, reduced by 1%, to be below the smallest z giving
a low, increased by 1%. The allowance tests sensitivity to small
departures such as rounded pulse widths. It has no probability
interpretation. Propagate the fifth read's bracket from the last
high marker until the residual falls through it. Only now inspect
the held-out gap.

| Imposed current at sustained high and time constant | Compatible τ on grid, µs | Predicted return to five, µs | Observed bracket, µs |
| --- | ---: | ---: | ---: |
| 60 µA, 2 µs | 1.00–3.16 | 13.34–13.68 | 12.45–13.49 |
| 2 µA, one character (86.81 µs) | 83.18–90.50 | 99.95–173.58 | 112.05–113.09 |
| Same character response plus 60 µA, 35 ns | 83.18–90.50 | 99.95–173.58 | 112.05–113.09 |
| Same character response plus 60 µA, 2 µs | None | — | 112.05–113.09 |

A well constrained time constant can still leave a poor prediction
of when the count will change. The converse also happens. The fast
component alone reaches the second low marker. It disappears before
we start fitting. A longer second component defeats the single
decay explanation.

In the character case the latest change inside the training gaps
was at low marker 65. In the held-out gap it was at 108. During the
reply the entire quiet control now looks identical with and without
the disturbance. **Add the same incoming light and five readings
differ.** Local contrast flags 81 readings without memory and 82
with it. Both cover all 46 flashes with no stray flags. A small
remaining offset can move a lit reading across a boundary without
ever moving quiet. The useful question is whether it costs evidence
for the reply.

## When does a previous packet matter?

The [turn observer](../tests/peers/standard.c) carries three normalized
states for each sender through the entire conversation. Each starts
at zero and follows `τ dz/dt = u − z`, with u one during our highs
and zero otherwise. Inspect z at the next incoming start. Choose
τ on the scales of a character, header and page. These are ways of
asking how far back to look, without assigning any particular
mechanism to a power rail.

| Outgoing packets on one side | 86.8 µs | 694 µs | 11.8 ms |
| --- | ---: | ---: | ---: |
| First two consecutive 136-byte sends, 551 then 553 flashes | 0.01667 both | 0.06221 both | 0.05534 → 0.06614 |
| First two eight-byte acknowledgments on the other side, 37 flashes each | 0.01638 both | 0.04511 both | 0.02409 → 0.01307 |
| 112-byte status before the last cartridge turn | 0.00000 | 0.01042 | 0.04461 |

The short histories agree to the shown precision. The long ones
move in opposite directions on the two walkers. Even the millisecond
cartridge pause leaves much of a slow response. Time since the last
edge alone throws away exactly the information that distinguishes
these cases.

## What the simulator did

The K150 runs the [sampler](../sim/examples/g5.S) under the
[illumination study's costs](illumination.md#what-we-charged-for)
and specimen B reset stress. The observer checks every marker at
instruction issue and the complete reply against a no-peer replay.
A flag compares a reading to its neighbors four gates away. Each
changed reading must map to an occupied slot in the full reply.
Counts of flags, changed readings and distinct flashes answer
different questions.

G46 is a scheduled digital **input** in this experiment. Both edges
round to the nearest APB tick. The optical and electrical effects are
separately imposed at G5, with transient currents averaged over each
CPU cycle. We have yet to establish active output readback timing,
driver behavior, supply interaction or how much light returns. The
guest neither drives the UART nor pays for FIFO service, simultaneous
board traffic or inference. Quiet placement uses fresh 15 µs queries
outside the packet. We have no evidence yet that we can change those
settings seamlessly while transmitting. A useful next comparison
would keep G5 actions continuous and ask how cheaply we can check
**both sides** of an old quiet boundary during the gaps, before the
first possible reply.
