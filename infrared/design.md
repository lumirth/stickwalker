# What makes a good Stickwalker receiver?

**I'd build a continuous crossing-time instrument with a small number
of electrical settings and one reader that waits for the end of a
contiguous transmission.** Keep the same clock through quiet, local
transmission and reception. Change the electrical question when the
node tells us to. Be much more reluctant to change the clock.

This is the direction I'd take into engineering. The [conversation
study](conversation.md) explains the choice, including cases where
a simpler measurement wins. The timing constants are experimental.
The decision to commit to a production port is still open.

## What I'd build first

1. A short, fixed recharge followed by nine G5 reads and one local
   G46 marker. Use the compiled 249 cycles at 240 MHz as a starting
   point and try 243 alongside it. Keep the timestamps. Give
   the sampler predictable access to instruction and data memory.
   Pause discretionary display traffic during Connect if that buys
   more electrical certainty than making inference compensate.
2. Ask whether the node falls on its own. If it stays high, favor
   discharging early and finishing with a short pull. Keep a single
   late pull available. If light drives the crossing, favor floating.
   When it happens too early, slow it with a timed pull-up. These
   [choices](conversation.md#choosing-an-instrument) can all keep
   the same record format and cadence.
3. Start with a local contrast comparison and keep both ends of
   each run. Carry the [clock bounds](conversation.md#how-much-history-does-the-proof-need)
   online. Allow the early interpretation to be provisional. Publish
   at the train boundary, leaving the original foreground responsible
   for protocol decisions. Never invent a byte to complete a checksum.

The strongest evidence for this direction is a combination. There
are messages that become distinguishable only by changing the load.
There are others where even a single count holds the distinction.
And there are correct replies that become knowable only *after* the
first character. The producer should preserve all three opportunities.

**I'd commit to the shape of the measurement before its cadence.**
An [extra cycle of uncertainty](conversation.md#when-even-the-length-is-ambiguous)
can change how many characters fit the very same observations.
Short probes are particularly revealing. At a slightly larger
allowance [moving the cadence by six cycles](conversation.md#a-good-cadence-can-sit-near-a-bad-ambiguity)
turned two first attempts out of thirteen into twelve. I'd favor a
setting that keeps working across nearby clocks and thresholds. Once
chosen, hold it fixed through a train. Let discovery retry when needed.
Never use a successful retry as evidence for the first interpretation.

## What earns its place

**A setting should work on a neighborhood of devices.** A beautiful
trace on one threshold is easy to obtain. Move that threshold 1 mV
and a complete burst can disappear. I'd give up peak sensitivity to
buy room for both quiet and light. Compare that room across nearby
units, then ask how much of it the Stick could establish on its own.
An observer that knows the voltages can pick settings the Stick cannot.

**Change one electrical quantity at a time.** I'd hold recharge time
constant, align every pad write to the same bus phase, and slide the
reads without moving those writes. Spend spare cycles on a repeatable
reset even if we have to vary cadence. [Variable recharge](placement.md)
can produce a convincing background measurement in total darkness.
I favor a short reset where the drive allows it. In the [charge calculation](edges.md#how-long-does-charge-persist)
several short resets erase almost all memory of the previous flash.
The extra looks within a bit were valuable in the [edge comparison](edges.md#let-the-inference-choose-the-measurement).
Charge left by the previous *gate* still matters, particularly when
starting or changing cadence.

**Ask the node where the boundary is.** Use [two quiet transitions](headroom.md)
when the control step resolves them. Keep some room above the quiet count so the Stick
can see the crossing move on restart. When deciding whether to reuse
a setting, I'd [probe on either side of the old boundary](placement.md#ask-a-second-question-before-reusing-a-setting).
An unchanged operating count can hide lost sensitivity. A changed
boundary calls for another look. It doesn't say the link has failed.

**Use the conversation to check quiet.** [Readings half a bit apart](illumination.md#quiet-without-knowing-the-message)
can separate slow drift from a pulse before decoding. Use two phases
of the quiet probe. It's surprisingly easy to sample a repeating
disturbance at exactly the same point every time. I'd use quiet
agreement to make a provisional choice and later evidence to check
it. A stable count alone doesn't establish sensitivity.

**Keep listening while we speak.** I'd spend a sample on a
[G46 marker](turnaround.md#keeping-a-clock-for-our-own-actions) if
we can keep the cadence. The gaps give us repeated chances to check
an old setting. [A reversal between two gaps](turnaround.md#two-gaps-that-give-the-game-away)
can reveal a change even when every reading fits the old range.
A visible return can sometimes tell us more. I'd
never require one. At a useful distance the other device may change
our baseline more by [casting a shadow](turnaround.md#the-peer-can-shade-the-instrument)
than by reflecting our flashes.

**Carry forward the right evidence.** I'd reuse a unit's calibration
as a starting point. Recheck the crossing after aiming or a change
of load. The quiet count can recover before sensitivity does, and
[useful contrast can survive both histories](turnaround.md#can-we-learn-recovery-before-the-reply).
I'd favor continuous acquisition over a timer that discards the
start of an independently arriving discovery probe.

**Prefer a constant load.** In bright conditions a pull-up can slow
the discharge. Leave it on if the crossing still fits. A timed pull-up
rescues a region where neither steady load worked, but a single late
write can impersonate light. I'd use it if the simpler settings really
lose useful exchanges and the timing risk is small enough to justify it.

**Use extra switches during calibration.** In darkness I'd
deliberately [pull down, up, then down again](edges.md#another-question-in-the-dark).
It lets the Stick distinguish thresholds that all ordinary quiet
probes lump together. That's worth extra switching during setup.
I want evidence that the information transfers to a simple receive
setting before committing to this. No quiet probe can measure how
much light the peer will deliver.

**Value evidence per flash.** Two successive hits can leave zero room
for variation. [Three can buy a full cadence](edges.md#does-a-flash-fit-in-the-gap)
of combined edge movement. Even single hits can sometimes settle a
particular blank. Most of that advantage disappears once an earlier
invisible start is possible. I'd aim for three hits on the weaker
flashes we care about. A bright start alone can [hide a wrong byte](edges.md#two-messages-with-identical-evidence).

**Keep depth even if we decide with one bit.** Under strong background,
an [earlier read](conversation.md#a-foil-that-wins-then-loses) can be well
inside the separation between quiet and light. In a weak exchange it
can erase the entire message. Only discard the other reads if the
instrument can establish that choice from the evidence available at
the time. Keep the first hit for timing and the last for visibility.
A triple is especially valuable. I'd still pay for the clock bounds
because a whole trade can succeed without a single triple.

**Spend effort on disturbances the receiver cannot see.** An observed
delay can become a gap. A late pull with an unchanged timestamp can
[erase the only distinction between two messages](interrogation.md#an-entire-byte-can-look-identical).
Vary what is shared between calibration and reception, what drifts,
and what can change between neighboring measurements. Keep an
independent ±1 count allowance as a question about the evidence.
Its pessimism says little about how often a physical error occurs.

## What would change my mind?

| Approach | Current judgment | Evidence that would move it up |
| --- | --- | --- |
| [Choosing actions from possible bytes](interrogation.md) | Prefer a repeating loop. A fixed split already helps weak light without a decision inside every gate. | Evidence that the next action can be chosen in time and separates possibilities the fixed settings lose. |
| [Self-timed reset](oscillator.md) | Preserves evidence across saturation. The remaining phase change can be smaller than the uncertainty in the loop. | A phase measurement that survives plausible changes in propagation and service time. |
| [A clock that repeats at selected bit phases](phase.md#the-attraction-of-625-cycles) | Useful when we know the relative clock closely. Exact coincidences are fragile. | The receiver can establish the required clock bound before it needs the answer. |
| [Direct voltage or threshold timestamps](g5.md#other-ways-to-observe-g5) | Attractive if they remove software timing dependence. Acquisition load and lost pulse order matter. | A realizable schedule preserving distinctions the GPIO loop loses, including under board activity. |

## What success means

Aiming should feel forgiving with [the original peers](standard.md)
and between unlike Sticks. Compare both directions. When the outgoing
light is limiting, improving G5 alone won't complete the exchange.
Inspect what was accepted even when both games report success. The
[original protocol](../docs/protocol.md) can accept incorrect data.

## What still has to earn our confidence

I trust the clock calculation within its assumptions. I trust the
demonstration that a single controllable node can cover very different
backgrounds. I would not infer a guaranteed range or error rate from
these examples. The same light can give very different margins on two
units and quiet can't tell us how bright the next pulse will be.

The next decisive experiment is a live, bounded producer and consumer
while the board is doing work. Price searching, changing the program,
receiving and sending together. Try to **remove** fast disturbances by
scheduling the board first. Model remaining variation by cause and
duration. An observable gap should invalidate the affected train. Silent
movement of a pull relative to the reads is a reason to reconsider
the instrument itself.

I'd change direction if measured work in the simulator makes the
cadence untenable, if small credible disturbances defeat every setting
we can select, or if the strong alternative works only with information
the Stick cannot possess. Evaluate [outgoing coverage](standard.md#what-must-the-stick-send)
alongside G5. At 15° the modeled Stick needs 4.81 times as much axial
output as on axis, while its diode retains 68% of its response. A
better reader alone cannot recover that transmit margin.
