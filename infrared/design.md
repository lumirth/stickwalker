# What makes a good Stickwalker receiver?

**I'd spend complexity on calibration and keep the repeating measurement
simple.** My first question on a new Stick would be whether G5 crosses
on its own. If it does, start by timing that crossing. If it stays
high, try a single pull-down and a carefully timed read, repeated fast
enough to see several parts of a flash. I'd happily use more elaborate
switching to choose either measurement.

This is our current engineering judgment. Change the recommendation
here when the evidence changes. Keep calculations with the experiments.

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
I now favor trying a shorter reset. In the [charge calculation](edges.md#how-long-does-charge-persist)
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

**Keep a local quiet reference.** I'd use [readings half a bit apart](illumination.md#quiet-without-knowing-the-message)
before trusting a fixed threshold in a bright room. The gaps help us
separate slow drift from a pulse before decoding. I'd spend a few
spaced reads on the crossing if that's what lets us keep the reference.
A single bit can still win when the background holds steady. We need
to know how long the circuit remembers light before claiming a gap.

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

**Spend reads where they change the answer.** [The first affected
reading](joint.md#how-much-decoding-does-that-leave) dates a flash
remarkably well. A fast series of binary readings also gives us two
edges. I'd still keep depth in the desktop comparison and during
calibration. I'd pay for it in the receive loop if it helped establish
how far later flashes could fade or caught hidden changes in quiet
level. A bounded implementation should agree with desktop inference
given the same evidence and deadline, including refusals.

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
| [Two pulls or feedback chosen from possible bytes](interrogation.md) | A split pull rescues some weak signals and costs decisions elsewhere. Extra switches expose us to timing changes and injected charge. | A larger usable margin after varying the timing of each action, or a way to observe their relative timing cheaply. |
| [Self-timed reset](oscillator.md) | Preserves evidence across saturation. The remaining phase change can be smaller than the uncertainty in the loop. | A phase measurement that survives plausible changes in propagation and service time. |
| [A clock that repeats at selected bit phases](phase.md#the-attraction-of-625-cycles) | Useful when we know the relative clock closely. Exact coincidences are fragile. | The receiver can establish the required clock bound before it needs the answer. |
| [Direct voltage or threshold timestamps](g5.md#other-ways-to-observe-g5) | Attractive if they remove software timing dependence. Acquisition load and lost pulse order matter. | A realizable schedule preserving distinctions the GPIO loop loses, including under board activity. |

## What success means

Aiming should feel forgiving with [the original peers](standard.md)
and between unlike Sticks. Compare both directions. When the outgoing
light is limiting, improving G5 alone won't complete the exchange.
Inspect what was accepted even when both games report success. The
[original protocol](../docs/protocol.md) can accept incorrect data.

I would reopen the architecture if sustained acquisition consumes the
margin we found, if controlling it needs unavailable knowledge of the
unit, or if ordinary changes in the physical model reverse our choice.
A new experiment is most valuable when it can make that decision easier.
