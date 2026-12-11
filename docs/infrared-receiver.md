# Infrared receiver

This is the model behind `main/infrared/infrared_decoder.c`. The code names each rule's cause; this page gives the picture those causes come from. [Architecture](architecture.md#infrared) covers the hardware and the sampler, and [requirements](infrared-requirements.md) gives the conditions the receiver must meet.

## What the receiver sees

A peer sends each byte as IrDA SIR at 115.2 kbaud. That is ten slots of about 2,083 CPU cycles: a start, eight data bits and a stop. A slot holding a zero, and the start, begins with a pulse of light 338–535 cycles long. A slot holding a one is dark, and so are the stop and the slot before the start. The photodiode stretches each pulse with a tail that fades over a few hundred cycles. A transmitter may idle as long as it likes between bytes, so every byte has to be found from its own start, the way a UART finds it.

The receiver never sees the light directly. Core 1 floats a capacitor pad, which the photocurrent charges until it crosses the trip voltage. After a fixed time a pull-down helps it along. Each crossing is one *reading*: the pad collected one trip charge between its release and its crossing, part light and part pull-down. Take the pull-down's share out and what is left is the light the reading collected over its duration. Readings never overlap, and the sampler is blind while it recharges the pad, so a pulse can split across two readings.

How often readings come depends on the light, not the signal. In the dark one reading lasts longer than a pulse. In daylight the pad trips every few dozen cycles, but the sampler has a minimum period, so it sees a pulse only through the one or two readings that land in it. Call that *sparse sampling*. A pulse bright enough to trip the pad twice or more *saturates* it: its readings come every poll, and its tail keeps tripping the pad afterward.

## Where the noise comes from

Most of a pulled reading's charge comes from the pull-down, so the noise is timing:

- Core 0's work delays core 1's polls.
- Supply transients after a transmission, and ripple on the rail, move the trip charge.
- A crossing is only known to within a poll. In steady light every reading of one length trips at the same poll, so the error does not average out. Readings sit in classes a poll apart, and as the light drifts they climb a *staircase* between classes together.
- Each path through the sampler (pulled, or one, two or three merged trips) polls at its own phase, so each path has its own class.
- The background itself steps when a lamp switches and swings with mains or PWM lighting.

None of this is Gaussian, some of it is one-sided, and it changes with what the Stick is doing. So the receiver assumes no distribution. It measures the noise of its own statistics on the quiet line, continuously.

## The scan

Between bytes the receiver follows the *background*, the light rate of unlit readings, and its trend. Light only ever adds charge, so the background is the level that readings fall back to: a pulse must not pull it up, and a reading may move it no further than the quiet line's own spread. Each quiet reading's excess over the background feeds quantile followers, which give the *floors*: how far quiet excess reaches, for one reading and for a slot's worth. Only readings that cannot hold a pulse's edge feed them, because sub-threshold signal fed to a floor ratchets it up until it swallows the signal.

A byte may start at a reading that clears the floor where the reading before did not, alone or with that reading, since a pulse may split. Light that holds its level longer than any pulse is a lamp switching or a dimmer's edge, not a start, and the scan takes it as the new background.

## The lattice

Once a start's readings through the stop have arrived, the receiver lays a *lattice* over them: an onset, a bit period and a pulse window. Each slot opens its *pulse window* at its onset. The rest of the slot, up to the next window, is its *flank*. One pass over the readings gives each window the charge of the readings that touch it, split by time when a reading spans two. A reading wholly inside a flank measures the background there.

A slot's evidence is its window's charge above the background. The byte's dark flanks measure that background: they hold no pulse, no edge jitter and no tail. Light changes under a byte, so the background is a line, and it takes a slope only where the early and late flanks differ by more than their error. Light in a flank above the background is light where the byte has none, and it says the lattice is wrong.

The lattice is placed by the light itself. Long readings hold a whole pulse for any lattice that puts it anywhere in its window, so many onsets and periods tie on charge. The lit slots' light centroids break the tie: a period that is off by some amount moves each slot's light along its window in proportion to the slot's index. Fitting the centroids against slot index moves the period and centres the light, which leaves the most room for edge jitter either side. A few such passes settle where a search over onsets would take dozens of judgements.

## Judging a byte

A slot is lit when its window holds a good share of a pulse's charge. The share is measured against the lit slots' own mean, the start's at first. Lit slots fall short of the mean, never above it, because the dead time takes part of a split pulse.

Two things blur the line between lit and dark, and each has a physical tell:

- **Tails.** A saturated pulse's charge is capped at about a trip per poll, while its tail's light counts in full, so a tail can put a large share of the pulse's charge into the slot after it. A tail is fainter, though. Its brightest reading is far longer than the pulse's, and it only ever falls.
- **Steps.** A window sums several readings, and their poll errors move together on the staircase, while a pulse puts its light into one reading. So a slot near the line is settled by its best reading: a pulse puts a third of itself or more there, a dark slot only a step.

Under sparse sampling a window's sum is mostly blind time, but every pulse holds at least one reading wholly inside it. There each slot is judged by its best reading's excess instead of its window's charge.

## Packets

A packet's bytes come from one sender at one distance, so they share a clock and a brightness. The packet's first byte has nothing to measure against. It must stand above the noise on its own, and it chooses the window that fits the transmitter. Every byte after it uses the packet's period and window, and is measured by the packet's light rather than by the noise floor. That makes a byte inside a packet both easier to find and harder to fake. A slot in doubt goes the likelier way, because the checksum catches a wrong byte, and dropping the byte loses the packet for certain. A UART frames each byte after the one before, so a byte inside a packet cannot start inside the last one, and a packet skips no byte. A missed start leaves a gap that is searched for it.

Remote controls' carriers (36–56 kHz) fall on or near the bit grid. Like a peer's own UART, the receiver may frame them as bytes, and the checksum discards them. What it must do is decode the packet that follows.

## Why not the alternatives

- **Fitting a pulse shape to each slot.** Least squares against a modelled pulse needs a noise model the readings do not have. On real captures one late crossing dragged the background below zero and every reading looked lit. Repeated over hundreds of lattices, the fits also cost several times what CPU0 has.
- **A background interpolated per slot.** In short flanks it read pulses as background, and it cost more than the readings left in daylight.
- **Dithering the poll phase.** Quantization would average out, but in daylight the background absorbs the fixed offset, and that is what lets a one-trip pulse stand above it. Dithered, every merged reading carries the whole poll as noise.
- **Floating point.** The processor divides floats in software, and a byte has to cost a few thousand instructions, so everything here is integer.
