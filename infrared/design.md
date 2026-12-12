# What I'd build

**A continuously running charge measurement with a small set of loads
and a reader that can wait until the end of a transmission.** The
best reason to choose it is how many problems it lets the hardware
solve for us. The diode integrates. The pad gives us an adjustable
discharge. The clock resolves differences the GPIO could never report
as voltages. The peer supplies a start flash every character and
repeated opportunities to see quiet.

## Spend effort once, repeat something simple

Fix the recharge and the bus phase. Center the reads on this Stick's
quiet crossing. Start with free discharge. In low light put most of
the pull-down early and finish on a short slope. In strong background
try a steady pull-up when the crossing still fits. Delay it when the
steady pull would cross too late. If it can **hold** the pin high
indefinitely, return to free discharge or end the pull before reading.
[The load comparison](measurement.md)
shows exactly where the extra switch buys information.

During calibration I would spend switches to save whole questions.
A [nine-bit answer](measurement.md#what-a-quiet-word-buys) often tells
us exactly how far to move. That can leave enough time to see a start
unambiguously even when two full binary searches would cost us the train.

In darkness a down–up–down question can separate units that agree on every
ordinary quiet query. But if a longer float makes both see the weak
signal, I'd take the longer float and leave their identities unresolved.
The same principle applies to the clock. We can know every byte
without knowing which compatible clock sent it.

## Protect the expensive information

Keep the packed word, timing exceptions and a local TX marker. A
one-count dip carries an entire bit in some of our best weak trades.
A deeper dip can price subsequent dimming. The first and last hits
of different runs can together rule out a missed start. Keep the
read preceding the last quiet high. Sometimes it has far more
[voltage reserve](measurement.md#choose-depth-before-width).

The desktop reader still discards most of that shape. Once it chooses
hits it fits their endpoints, treating a shallow and deep run with
the same endpoints alike. My preferred next inference experiment
would retain nested runs at several depths. Ask which changes in
threshold or light explain **all** their edges together. Keep the
[compact clock calculation](inference.md#how-much-history-does-the-proof-need)
as the simpler rival. It earns its place already. A single global
edge allowance and a fixed decision on the first character do poorly
on the [same observations](conversation.md).

I like the valley comparison for monotone drift. It has an inexpensive
proof and preserves small changes. The fastest way to fool it is to
make the board generate its own dips. I would first spend engineering
effort on deterministic switching and scheduling discretionary display
traffic away from acquisition. [Timestamp equality](g5.md#the-same-timestamps-can-tell-two-stories)
alone cannot buy that property.

## Learn on the time scale of the cause

Use part variation to choose one placement per instrument, local
neighbors to follow slow light changes and the known G46 pattern to
check for a change while sending. Keep sampling through the turn.
The other device can change our quiet current more by [casting a shadow](turnaround.md#the-peer-can-shade-the-instrument)
than by sending a flash. A reflection is a useful diagnostic when
present. The receiver should work without one.

Use a fresh clock fit for each uninterrupted train. Let evidence
accumulate while receiving. Publish only when the alternatives agree
in time for the foreground. Give the game its normal timeout and
retry behavior. Never request another attempt to finish a decoding
decision or fill a missing bit with a checksum guess.

## What would change my mind?

- A repeatable autonomous edge path preserving weak signals under
  ordinary board load would draw me back to [feedback](alternatives.md).
  It could eliminate much of the timing-sensitive CPU work.
- If one read matches the bank across neighboring thresholds, phases,
  short probes and long trains, take the cheaper read. One lucky
  threshold giving a correct trade is poor evidence for discarding
  the rest.
- If timing variation sits near the [ambiguity](inference.md#when-even-the-length-is-ambiguous),
  move the cadence or change the electrical action before spending
  cycles on a more permissive decoder. 249 cycles is a useful working
  point. I'd choose production timing by the width of the good region
  around it.
- Let the [original pairs](standard.md) set the target. Keep the weak
  walker prominent. Price **outgoing** light independently wherever
  the Stick is turned. A reader cannot fix insufficient emitted light
  and a more powerful emitter cannot recover a lost input distinction.

I would now build a live producer and consumer as an experiment. It
should tell us whether these simple actions can keep their timing
while software changes settings, serves the game and answers short
turns. The best production design is the smallest one that keeps
those properties across the comparison, including its edges.
