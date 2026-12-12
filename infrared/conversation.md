# What can we know before we have to answer?

Think of two different losses of information. Light can leave no
distinction at the input pin. Or a decision we need now can be obvious
ten characters later. The remedies are quite different. A more patient
reader helps only with the second loss.

## Three meanings of a missing pulse

Send eight FF bytes, then repeat with FE in place of the fourth FF.
These are wire values. One extra flash distinguishes the entire message.
Start at 210.1 µs. Use the [A(E) waveform](peer.c) at 9 µW/cm² throughout.
Feed the same light to the [filtered original receiver](peers.md) with
its serial port and to B with a BPV10NF. The original model gets both
messages right in all four cases.

| Background at G5 | Falling threshold | Measurement | Are the 1,150 nine-bit words identical? | Desktop answer |
| --- | --- | --- | --- | --- |
| 22.05 µA | 1.398 V | Float | No | Both correct |
| 45 µA | 1.398 V | Float | **Yes** | Withhold both |
| 45 µA | 1.403 V | Float | No | Withhold both |
| 45 µA | 1.398 V | Delayed pull-up | No | Both correct |

Run [the paired experiment](../tests/peers/instrument.c) with
`python3 tests/peers.py`. Each record includes calibration, the start
of every character and time beyond the last stop. The input falls
monotonically during each bank of reads in these trials, so counting
initial highs preserves every bit. In the second row even unlimited
lookahead through the record cannot recover the message. In the third
there is a distinction, but that alone doesn't establish which other
messages could have produced it. In the fourth we changed what we
asked the diode.

The 45 µA case is an engineering probe beyond the facing reference.
It corresponds here to 1,000 µW/cm² of settled in-band background.
The filter has no model of ambient-dependent gain loss. This is a
conditional compatibility gap, with no estimate of its prevalence.

## Choosing an instrument

Use 240 MHz cycles. A gate starts when G5 stops driving high. Repeat at
G = 249 cycles, or 1.0375 µs. Disconnect the weak pull at 210, drive
high at 219, then release on the same 80 MHz phase. Read G5 nine times
one cycle apart and G46 once. Slide the reads independently of the
writes. This keeps the [reset](placement.md) and the previous gate's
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

[Placement](listen.c) gets counts, never voltage or pulse dates.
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

## Electrical margin and visibility can disagree

For a chosen read index, the observer can ask how far the threshold
could move. Start with quiet voltage minus trip. For each arrival phase
take the largest trip minus illuminated voltage at that same index
across gates. Take the minimum of quiet and all these phase margins.
A positive result buys separation for a single binary decision per gate,
assuming unchanged trajectories and a valid falling transition. It says
nothing about timing variation before the read or the width of the run.
The Stick doesn't know these voltages.

Run `python3 tests/peers.py --frontier`. Use the [voltage calculation](../tests/receiver/reference.c)
at 1 ns maximum step with [A and B](edges.md#how-long-does-charge-persist).
Vary falling threshold by −16 through +16 mV in 1 mV steps, rising
threshold fixed. Recalibrate each time. Try 48 equally spaced arrival
phases after quiet has settled. Use 9 µW/cm² A(E) light below. The width
estimate is G times the mean number of changed gates per pulse. Averaging
a shifted sampling grid integrates the length of the response set.
A finite phase grid approximates this integral. Separate lobes would
count toward length without establishing a continuous interval.

| B background | Mode | Phases with no drop / 1,584 | Drop ≥2 | Thresholds with ≥1 mV at last quiet high / 33 | One read earlier |
| --- | --- | ---: | ---: | ---: | ---: |
| 0.3 µA | 0, single pull | 1 | 122 | 29 | 0 |
| 0.3 µA | 1, early split | 0 | 1,034 | 31 | 16 |
| 0.3 µA | 2, choose split | 0 | 1,178 | 31 | 18 |
| 22.05 µA | 2, float | 0 | 1,584 | 30 | 33 |
| 45 µA | 2, float | 354 | 0 | 22 | 0 |
| 45 µA | 3, delayed up, tight | 0 | 1,584 | 6 | 33 |
| 45 µA | 4, delayed up, spaced | 0 | 1,584 | 28 | 33 |

On nominal B at 0.3 µA the early split gives 9.52 mV at the last high.
Moving the load reduces that to 1.95 mV but increases estimated width
beyond G from 135 to 327 cycles. At 45 µA a shallow slope can put the
last high very close to the threshold even while an earlier high has
generous margin. A binary sampler would have to choose which question
to ask in advance. Nine reads let us revisit that choice. Even the
preferred spacing can reverse. Under the same 45 µA, A loses 240
phases with spaced reads and none with consecutive reads. The two
schedules have different room to place the bank and different
quantization boundaries.

At 0.3 µA the chosen setting on B gives 336, 1,178 and 1,512 deep
responses at G = 201, 249 and 297. Longer gates also give fewer
opportunities to establish timing. The short 7.2 µW/cm² alternative
leaves only 421 deep responses at 249. At 4.5 with ordinary width, 112
phases have no drop at all. A successful experiment at 9 gives no
license to extrapolate to arbitrarily weak walkers.

## What to keep from a conversation

The [instrument](../tests/peers/instrument.c) keeps charge and input
state through placement, transmission, waiting and reception. It can
also retain delayed photocurrent. Only gate-relative integration time
and the cursor through that gate's light restart. Reusing a quiet result
requires exact recurrence of voltage, carrier state, input level, load,
threshold and schedule on the same circuit. The fast comparison uses
a 5 pF junction plus fixed loading, a linear resistor, exact ramp
integration between events and clipping at zero. The slower comparison
uses digitized capacitance, forward conduction and 40 pF extra below
zero. Neither estimates actual board interference.

During our own send keep measuring. Use the known local transmit
interval to withhold observations from the peer reader. Four clipped
counts in a row trigger another search while we speak. A new setting
can outlast that turn. Drop claims about the peer's clock and visibility
across the interruption. A long quiet interval can reestablish a local
baseline but cannot establish the next sender's power.

This is intentionally less than a diagnosis of the disturbance.
[Gap ordering](turnaround.md#two-gaps-that-give-the-game-away) can
contradict a particular recovery model even when quiet is in range.
It can't identify the next response. The desktop scheduler knows its
own transmission boundaries. In the compiled experiment the G46 bit
dates local activity, with no guarantee about optical intensity.
Neither is a remote timing input.

## Knowing a byte without knowing the clock

Use three counts separated by four gates. Flag a hit when both outside
counts are positive, the middle is below nine, and left + right − twice
middle is at least two. With a steady quiet count this keeps a one-count
dip. The [curvature argument](illumination.md#quiet-without-knowing-the-message)
allows this threshold for locally linear quiet crossing time. Three buys
another half-spacing of curvature tolerance. A threshold of five excludes
a spurious contrast made solely by independent ±1 errors on a constant
integer baseline. It can also erase real flashes.

Group consecutive hits. The [reader](listen.c) assumes a contiguous
8N1 train, one unknown bit period T within ±1.8% of 6250/3 cycles,
an intact grid, no spurious runs, and one interval of response per
pulse. Require adjacent pulses to leave a quiet gate between runs.
Allow each response edge to move by at most a = 60 cycles between
any two pulses, including unseen ones. We chose 60 to study sensitivity.
It includes changes in threshold, waveform
and electrical history to the extent that they act like edge movement.
Splitting a run or losing it altogether can violate the premise.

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
a sufficient test. [Individual blank slots](edges.md#does-a-flash-fit-in-the-gap)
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

The [synthetic controls](../tests/peers/listener.c) generate every byte
beside its complement, at nine phases, three clocks and two response
widths. They also expose the assumptions. Add a 1 µs pause between
dense characters and this particular common-clock fit fails. Put a
one-count dip on two gates in exactly the right empty slot and FF
becomes FE despite a convincing start. No command guess or checksum
enters the reader.

## How much history does the proof need?

Keep the all-pairs calculation as a reference. A second
[integer calculation](clock_fit.c) keeps just the upper and lower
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

| Accepted trains | Needed | Single | Multiple |
| --- | ---: | ---: | ---: |
| Ordinary unlike Sticks, linear | 4 | 62 | 83 |
| Dim walker on B, nonlinear | 0 | 62 | 124 |
| Same with +2 mV | 0 | 62 | 65 |
| Same with alternating ±2 mV | 53 | 62 | 124 |

The last two rows have the same peak voltage change. One puts
pressure on the ability to infer visibility. The other forces the
clock calculation to accommodate movement in the observations
themselves. The intersection across both is just 53 through 62.
There is no physical guarantee that a lies in it.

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

The [constructed count records](../tests/peers/listener.c) are
identical at 63 even with quiet on both sides and the exact clock.
This is a counterexample in the response model. It doesn't establish
that a particular electrical circuit will produce those intervals.
For a known protocol state we could also ask which messages are legal.
That would spend information the independent reader doesn't have.

## From discovery through the last write

Run `python3 tests/peers.py --conversation`. The [paired trials](../tests/peers/standard.c)
first run the [ordinary originals](standard.md#ordinary-reference-points),
then replace one or both endpoints. Keep the pinned walker foreground,
the fixture data, the serial and optical peers, and the checks on gifts,
identity, icons and history. HGSS here is the controller and game
stand-in through discovery, status and registration refusal. It checks
the 104-byte status payload. It doesn't exercise a whole stroll.

| Substitution, linear circuit | First attempt | G5 bytes published | Trains with a triple / accepted | Max extra µs to first request / finish |
| --- | ---: | ---: | ---: | ---: |
| Left A | 13/13 | 21,073 | 343/351 | 61.0 / 1,159.7 |
| Right B | 12/13 | 19,853 | 328/329 | 30.5 / 1,129.2 |
| Both, A and B | 13/13 | 42,562 | 652/689 | 91.6 / 2,227.8 |
| A facing HGSS | 12/12 | 288 | 36/36 | 0.0 / 30.5 |

A triple means three consecutive hits on one flash. Compare times
only among completions, against the original pair in the same row.

The independent observer found no incorrect or unmatched publication
in 83,776 bytes. It matches the last stop within 25 µs and checks train
boundaries and every byte. A correct publication doesn't imply the
other device heard a reply. The outgoing fixture supplies 2.1 mW/sr
with unit relative gain. At 15° right yaw through quarter transmission
the right Stick needs **4.325 mW/sr effective**. That explains both the
miss and recovery on tripling only its output. Reducing the response
to a tenth leaves 0.21 against 0.225 required on axis at 5 cm.
Use the [outgoing budget](standard.md#what-must-the-stick-send)
to compare other emitters or receivers. The [start phase comparison](standard.md#when-a-completed-trade-hides-a-weakness)
shows why passing a trade at one start can also mislead.

Across the unlike Sticks, 23 character prefixes lacked a proof when
their bytes were due. Refusing to resume until the next train would
suppress 1,296 bytes. Every prefix settled by the later deadline.
A much simpler rule that waits for three hits on a single pulse
would miss 37 trains. Even asking for one pair of runs sufficient
under independent bit periods and up to 1 µs extra per possible
character boundary adds none here. That test concerns visibility
alone. It doesn't make the common-clock reader tolerant of pauses.

The [scheduler](../tests/peers/world.c) delays publication by 10 local
µs plus 0.25 µs per byte. It then passes the staged bytes through
successive foreground calls at one tick. The existing
[protocol](../docs/protocol.md) collects bytes and acts after a gap.
This moves receive timer updates, and it can change which writes
merge. The controller's two closely queued terminal writes stay in
the experiment. A facing trade also completes at 100 and 600 µs
fixed service cost in the linear comparison. That result doesn't
price decoding on the LX7 or establish such a budget for HGSS.
There is one pending train, with an assertion against overlap.

### A good cadence can sit near a bad ambiguity

Keep both Sticks and the linear circuit. Increase the reader's allowance
to 63 cycles, one past the [framing example](#when-even-the-length-is-ambiguous).
Run the whole exchange again. Change G by two APB periods either way.
Recalibrate each time. Leave the drive duration and clock band alone.

| G | First attempt | Eventually complete | Longest extra time to finish |
| ---: | ---: | ---: | ---: |
| 243 | 12/13 | 13/13 | 123 ms |
| 249 | 2/13 | 13/13 | 932 ms |
| 255 | 11/13 | 13/13 | 395 ms |

The circuit hasn't suddenly grown noisier at 249. We asked for a
stronger conclusion from the same evidence. The original retry timing
gives another chance at a different phase. Counting only eventual
completions would hide almost a second of extra waiting.

Changing G changes both the electrical placement and the ratio T/G.
For instance, the competing period 67G/8 at 249 lies inside the clock
band. At 243 it's below the band, and at 255 it's above. Other
coincidences remain. The experiments don't isolate their contributions
or establish an optimum. I'd compare neighborhoods of cadences by
their effect on short acquisitions as well as on long weak messages.

## A faint walker and a moving instrument

Run `python3 tests/peers.py --life` for the nonlinear controls.
The reported shorter range with an original walker motivates lowering
its outgoing light independently. An aligned source with 3.6 mW/sr
and no window loss gives 144 µW/cm² at 5 cm. Dividing only its light
by sixteen gives 9. The same peak would occur at four times the
distance if everything else held. In use the other direction, alignment,
window transmission and the shadow [change too](illumination.md).
The earlier observation cannot distinguish those causes.

On B at 0.3 µA the dim trade publishes 1,621 correct bytes from 8,575
flashes. Impose 1,500 µW/cm² peak local return during our own sends.
15,027 gates cross below zero in the model. The drive, carrier state
and turn timing suffice to recover in this case. A separate loaded
circuit with a 52 kΩ nonlinear pull, 5 pF extra loading, 4 kΩ drive
and 35 ns carrier tail completes the facing trade. The magnitude of
return and the forward conduction model are sensitivity choices.

Several changes teach different lessons even with the same receiver.

- Alternate 9 and 7.2 within each incoming burst, starting bright.
  Use the filtered original for the comparison. The trade completes
  and 4,283 observed flashes reach peak contrast only two. Requiring
  stronger evidence from every pulse would throw away real data.
- Move B's falling threshold up 2 mV throughout. **Every** flash now
  peaks at two. None of the 27 trains contains a triple. The complete
  reader still settles all 51 initially uncertain prefixes in time.
- Leave that circuit alone. Increase the allowed movement from 60
  to 63 cycles. The Stick withholds the probe. After two extra probes,
  the [roles reverse](../docs/protocol.md#from-the-first-byte-to-a-session).
  The original walker sends the first status request. Both finish,
  121.8 ms later than the originals. The Stick now reads 1,653 bytes
  in 26 accepted trains, all multi-character. Their upper allowance
  is 70. Even at 66, beyond what the initial 27 trains could support,
  this new exchange completes. A retry changed the inference problem.
- Alternate the same 2 mV magnitude in sign on successive gates.
  With one calibration pair the nonlinear trade fails. Using both
  pairs selects a single late pull and completes it. In the linear
  circuit the preference reverses. One pair wins on the first attempt,
  two take two extra probes. This is precisely why I'd keep the
  electrical alternatives available to the running receiver.
- Step background up by 5 µA at the first long local send in the linear
  circuit. Holding calibration fixed yields only the probe. A single
  search triggered by clipping restores the exchange. This is a
  substantial change of operating point. Smaller changes can leave
  a plausible quiet count while erasing a distinction.

### A foil that wins, then loses

Use the dim walker at 45 µA on B, falling threshold 1.398 V. Give
the filtered original 1,000 µW/cm² of steady background. At fixed
threshold the delayed up starts at cycle 78, the first read at 159.
The trade works even at contrast five. Now move the threshold by
±2 mV, reversing every three gates throughout placement and reception.
The half-bit reference no longer samples the same phase of the disturbance.

| How we choose four-cycle spacing | Contrast 2 | Contrast 3 | Only the fourth read |
| --- | --- | --- | --- |
| Ask for wide spacing immediately | Miss | Miss | First try |
| Start tight and widen after the quiet pairs disagree | First try | Two extra probes | Two extra probes |

The first search puts the fifth read at cycle 164. The second puts
it at 161. The same early bit now asks a different question. In the
first search, keeping only the third read also costs two extra probes.
The binary foil uses the same placement queries and preserves just
one read during reception. Its two values are mapped to adjacent
counts, so all its hits necessarily have peak contrast two.

There is no frequency estimate for such a disturbance on the board.
We used two patterns because synchrony changes what the instrument
can learn. A larger threshold tolerance assigned independently to every
sample would hide this distinction. [Noise and switching scales](headroom.md#which-electrical-uncertainties-matter)
inform which effects to vary. A fixed offset, a disturbance locked to
the measurement, and a slow change of illumination deserve different
models even when their peaks agree.

## What the processor has actually done

Run the [G5 example](../sim/README.md#standalone-g5-experiment) with
`-- --conversation`. The [host](../sim/examples/g5/conversation.rs)
asks the same placement questions using separate runs of the assembled
loop. It verifies the issue times of both pulls, disconnect, drive
and release. The final program runs through a continuous 136-byte
burst starting at 107.8 µs, byte i equal to 71i modulo 256. Only words
from guest SRAM reach the reader. Repeat at 9 and 144 µW/cm².

All ten bursts give 136 correct bytes. They cover A in darkness,
B at 0.3, 22.05 and 45 µA, and BT light on A at 26.95 µA. The 45 µA
case uses 1.398 V. In this comparison the CPU issues at 240 MHz,
memory-mapped IO costs nine cycles, other instructions cost one,
and the assumed pad action follows issue by three cycles rounded
up to the next APB edge. The [cost and timing alternatives](g5.md)
are consequential.

- Reprice IO at six or twelve without retuning. On the split loop G
  becomes 231 or 267. Quiet clips at nine or zero. On the other loop
  it becomes 237 or 261. The timestamps expose this change.
- Stall one pull by three execution cycles during an eight-byte
  control. Reject the changed timestamp span or cadence. Instead
  delay only the pad application of eight pull writes near the first
  data pulse on B. All timestamps agree. Four counts change. Here the
  reader withholds the message. [Other histories can alias](interrogation.md#an-entire-byte-can-look-identical).
- The peak production rate is about 964,000 words/s. At four bytes
  each, one 136-byte wire train costs roughly 45.5 kB before guards.
  Waiting for the end to publish doesn't imply waiting to compute.
  The [integer fit](clock_fit.c) can advance as each run ends.

The peer world has continuous electrical history and causal foreground
decisions but no instruction pricing for the search or solver. The K150
experiment prices acquisition and stores real guest records but restarts
between questions and runs inference on the host. Neither demonstrates
a live producer and consumer, actual supply motion, a distribution of
unit parameters or the price of sharing the bus. Those are the next
engineering questions. See [what I'd build](design.md).
