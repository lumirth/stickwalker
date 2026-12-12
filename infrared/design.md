# What makes a good Stickwalker receiver?

**I'd build around one pull, repeated short exposures and a receiver
that can say how it knows a flash would have been visible.** Keep the
electrical timing adjustable. Preserve the individual readings until
we know what their relationships buy us. The hard part is earning the
right to treat a quiet interval as a blank bit.

This is our current engineering judgment. Change the recommendation
here when the evidence changes. Keep calculations with the experiments.

## What earns its place

**A setting should work on a neighborhood of devices.** A beautiful
trace on one threshold is easy to obtain. Move that threshold 1 mV
and a complete burst can disappear. I'd give up peak sensitivity to
buy room for both quiet and light. Compare that room across nearby
units, then ask how much of it the Stick could establish on its own.
An observer that knows the voltages can pick settings the Stick cannot.

**Use the node to calibrate itself.** Prefer [moving the read window
relative to a measured transition](headroom.md) over aiming for a
particular quiet count. A steady background can supply the reference.
In very low light I'd try a longer exposure before adding another
electrical action. With no reference, report that the margin is unknown.
Do the expensive probing before discovery. Reuse the settings across
a turn only while observed quiet and timing still support them.

**Prefer repeatable measurements.** At 240 MHz, 201 cycles is a good
first experiment. It visits a single bus phase under uniform execution
and often catches one flash more than once. Keep the pull and read
times independently movable. A longer cadence can increase the dose
per reading while reducing the opportunities to learn from a split.
I'd choose using both effects, including what happens on the first
character when we have learned nothing about the sender.

**Keep magnitude even if timing supplies the bits.** [The first
affected reading](joint.md#how-much-decoding-does-that-leave) dates a
flash remarkably well. Depth and spacing tell us how much change a
quiet decision could survive. My preferred division of labor is simple
slot extraction with a separate check of the evidence that made it
valid. A bounded implementation earns each simplification by agreeing
with the desktop search on the same observations at the same deadline,
including where it should withhold a byte.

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
| [Two pulls or feedback chosen from possible bytes](interrogation.md) | Fascinating sensitivity gains. Extra switches add opportunities for unknown timing and injected charge. | A larger usable margin after varying the timing of each action, or a way to observe their relative timing cheaply. |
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
