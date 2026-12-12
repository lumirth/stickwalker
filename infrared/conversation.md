# What can we know before we have to answer?

Consider a trade between two unlike Sticks. A flash looks like a dip
in nine digital reads. The dip is distinct, but could a second flash
fit between the gates? The answer can change when the next character
arrives. That matters because the game can wait for a packet.

## Follow the evidence

1. [Run the original pair](bench/standard.c). Each sender chooses its
   own bytes and time. In the next run, replace one endpoint or both.
   Keep the same foreground and starting saves. Charge each original
   walker for its [EEPROM traffic](peers.md). A substituted Stick uses
   RAM storage so we can isolate the cost of the link.
2. [Keep sampling](bench/instrument.c). Carry voltage, input state and
   carrier response through search, waiting, our own sends and replies.
   Reuse a quiet answer only at an exact electrical fixed point under
   the same actions. A send breaks remote inference. Four consecutive
   clipped counts during it trigger a fresh placement search.
3. [Read the counts](reader/listen.c). Compare a decision at each stop
   with waiting through the latest possible next start. Deliver the
   complete train on the second schedule. Charge 10 µs of service at
   nominal rate plus 0.25 µs per byte. That is a budget in the desktop
   experiment. [Compiled acquisition](g5.md) prices instructions separately.
4. [Audit the publication](bench/observer.c). Find the sender's matching
   last stop within 25 µs. Check train length, order, every byte and
   single use of that transmission. A match is solely an observer result.
   Check both endpoint outcomes and the stored data independently.
   A pair can agree on a bad checksum-protected message. [Two cancelling
   bit errors](../docs/protocol.md) suffice.

## Who heard whom?

Run `infrared/run conversation`. Use the [ordinary placements](standard.md#ordinary-reference-points)
with the fast linear circuit, a 249-cycle gate, 60 cycles of allowed
edge movement, A in the left position, B with 0.3 µA on the right.
For outgoing light use the diagnostic 2.1 mW/sr fixture, unit spectral
response for the original receiver and the 940 nm gain scale for G5.

| Substitution | First try | Received bytes | Trains with a triple / accepted |
| --- | ---: | ---: | ---: |
| Left | 13/13 | 21,073 | 342/351 |
| Right | 12/13 | 19,853 | 328/329 |
| Both | 13/13 | 42,562 | 652/689 |
| Left facing HGSS | 12/12 | 288 | 36/36 |

All 83,776 published bytes matched. The turned right Stick needs
**4.325 mW/sr effective** through the quarter path. Tripling just its
output recovers that row. Conversely a peer response of 0.1 at the
fixture intensity leaves 0.21 mW/sr effective, below the 0.225 required
even at 5 cm on axis. A perfectly good incoming reader can still leave
the player waiting. [Price the return path separately](standard.md#what-must-the-stick-send).

A triple is three hits on one flash. These particularly simple
[visibility witnesses](inference.md) settle most trains. For unlike
Sticks 32 character prefixes lacked a proof at their early deadline.
Blocking the rest of each train on first refusal would withhold 1448
bytes. **Every one was available by the train deadline.** No new
transmission was needed. 1473 early decisions used evidence from
previous characters. The short history we should preserve is within
the transmission we are receiving.

## What one success can hide

At the [62 to 63 cycle ambiguity](inference.md#when-even-the-length-is-ambiguous)
give the reader one more cycle of freedom. The same unlike pair now
finishes first try on **2/13** rows. Move G by two APB ticks in either
direction at that same allowance. At 243 it finishes 12/13, at 255
it finishes 11/13. The thresholds of a sufficient test can create a
cliff even with perfectly distinct incoming flashes.

For a different view run `infrared/run envelope`. Put A on the left at
20 cm with the right peer turned 15°, finished-port levels, filtered
peer, a 490 µW/cm² facing background and outgoing intensity 1% above
the direct requirement. Incoming peak is 9 µW/cm². Keep the original
1 ms stagger, then separately slide each discovery byte through every
integer launch phase after settling. Use a 130 µs decision horizon.

| G | Circuit | Extra probes in trade | 56 accepted | 57 accepted | Largest allowance covering all phases, 56 / 57 |
| ---: | --- | ---: | ---: | ---: | ---: |
| 243 | Linear | 0 | 111 | 52 | 0 / 0 |
| 243 | Curved | 0 | 237 | 137 | 34 / 0 |
| 249 | Linear | 12 | 128 | 128 | 17 / 0 |
| 249 | Curved | 0 | 219 | 219 | 41 / 31 |
| 255 | Linear | 0 | 48 | 48 | 0 / 0 |
| 255 | Curved | 0 | 179 | 174 | 36 / 0 |

Every row had all expected marks at every phase. Replaying those same
counts under rigid response edges resolves every byte. With no background
the linear 249 case resolves both at every phase even with the 60-cycle
allowance. The bright comparison loses **inferential margin**. Compare
that with [an actual erasure](measurement.md#bounding-the-loss-before-decoding),
where the raw words agree for all phases. Better inference can help only
if the measurement has kept a difference.

## A weak walker

Run `infrared/run life`. Hold the devices at 5 cm and reduce the
walker's output sixteenfold. The Stick receives the same 9 µW/cm² as
on axis at 20 cm while the return path retains its short-distance
advantage. On B at 0.3 µA use the curved circuit and impose local light
at 1500 µW/cm² while transmitting. Placement takes 91.3 µs and moves
27 pull cycles forward. The trade obtains all 1621 incoming bytes
on the first attempt. Even alternating the peer's flash strength
between full and 80% works in the filtered comparison.

Change the falling threshold. With a steady +2 mV, placement moves
51 cycles forward. Two extra probes precede a role reversal. With
alternating ±2 mV the two quiet pairs see the disagreement and choose
one uninterrupted pull. All 8575 accepted flashes are shallow. Every
byte still arrives on the first attempt. Using only one quiet pair or
requiring contrast three loses this trade.

The [edge budgets](inference.md#how-much-repeatability-does-the-reader-need)
explain part of the difference. These bounds summarize accepted trains,
so a missing class supplies no evidence.

| Case | Minimum movement needed | Single ceiling | Longer ceiling |
| --- | ---: | ---: | ---: |
| Ordinary unlike Sticks, linear | 3 | 62 | 82 |
| Weak walker, B | 0 | 62 | 124 |
| Static +2 mV | 0 | — | 62 |
| Alternating ±2 mV | 53 | 62 | 124 |

The alternating case needs 53 cycles. The curved bright probe at G=249
allows only 41 across all phases. A single global allowance cannot
serve both with this proof. Neither number measures actual pad jitter.
We can keep more information about the shape of each dip, or choose
an action whose response has more width to spend.

## When calibration changes the outcome

Put the weak walker in the filtered comparison with 1000 µW/cm²
background. That gives B 45 µA. Set its pull-up to 43 kΩ and the
threshold to −8 mV relative to B. Use the same valley reader on
either side of this comparison.

- With the switch two bus ticks early, the assisted crossing arrives
  too late and calibration returns to free discharge. The original
  pair trades. The Stick finds no train. This is one of the seven
  [all-phase erasures](measurement.md#bounding-the-loss-before-decoding).
- Give the [placement search](measurement.md#what-a-quiet-word-buys)
  the whole quiet word and a second choice of switch time. It spends
  116.2 µs, puts the pull-up at cycle 87 and begins reading at 188.
  It recovers all 1,621 bytes in 27 trains on the first attempt.

The `saturated` counter in the observer records gates that pass below
zero at any time. Free discharge takes about 33 pC / 45 µA = 733 ns
to exhaust the reverse bias, well before recharge at 912.5 ns. It
can still give a perfectly centered quiet word around cycle 89. Look
at the voltage **at the read** to understand how a bit disappeared.

## Match the disturbance to its clock

Four gates separate a count from its references. A disturbance repeating
every two gates is common to the three looks. One reversing every three
gates can create a local minimum on its own. The [valley rule](illumination.md#a-weaker-assumption-in-another-direction)
finishes the alternating weak trade and the steady 45 µA trade at −5 mV.
With ±2 mV reversing every three gates on that bright case it publishes
nothing. Contrast two also fails there. Retaining just read four in
the wide bank eventually completes with two extra probes. Read three
doesn't. I would keep both bits. Recovery after another attempt is a
useful observation and a missed first attempt.

Finally change the background by 5 µA during the first long send in
the linear experiment. One search while transmitting gives a first-try
trade. Keeping the old setting fails. Carry electrical state across a
turn, check the quiet placement and start a fresh inference about the
other sender. This uses what the conversation gives us for free.
