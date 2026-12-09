# Infrared receiver

How core 0 turns the sampler's readings into bytes, and the physical reason for each part. [Architecture](architecture.md#infrared) covers the hardware and the sampler.

## What a byte does to the readings

A peer sends a byte as IrDA SIR at 115.2 kbaud: ten slots of about 2,083 cycles (start, eight data bits, stop). A zero bit (and the start) is a pulse of light about 390 cycles long, 3/16 of a slot. The Stick's diode stretches it with a tail that fades with a time constant of about 300 cycles; a flash bright enough to saturate the pad recovers over a reading or two. Bytes in a packet follow one another on the sender's clock, which can sit up to 2.5% from nominal.

Each reading is an interval: the pad floated from its release to its crossing and collected a charge q of light (the trip charge, less what the pull-down removed once it switched on). A reading's light is the background's rate times its length, plus whatever pulses overlap it. Readings never overlap, and a pulse may split across two.

## Where the noise comes from

On a real StickS3 most of a reading's charge comes from the pull-down: about 590 charge units per cycle of pulled time against about 3,000 of light in a quiet room. Timing is therefore the noise, and its sources are physical:

- Core 0's activity delays core 1's polls. The 1 kHz FreeRTOS tick and the decoder's own bursts change readings by 10 to 20 cycles; this is a property of the board, present in every quiet capture.
- Supply transients after a transmission make single crossings late by up to ten cycles.
- Supply ripple on a slow pad moves the trip charge sinusoidally, at tens of kHz.
- The background itself steps when a lamp switches and swings with PWM lighting.

None of these is Gaussian, several are one-sided, and they change with what the Stick is doing. The receiver measures the noise of its own statistic on the quiet line, continuously, rather than assuming a distribution.

## The slot statistic

For a lattice (onset t0, slot period T), slot k has two windows:

- its pulse window, from the onset less the edge jitter to the onset plus the pulse width and most of its tail;
- its flank, the dark rest of the slot before the next onset.

The slot's evidence is the charge in its pulse window above a background interpolated between the flank before it and the flank after it. Integrating charge needs no assumption about the pulse's shape beyond where it can be; interpolating the background between neighbouring flanks follows ripple and steps that are slower than a slot, and a single late crossing moves a sum by its own size rather than dragging a minimum.

Light in a flank, beyond what the background between its neighbours allows, is light where a byte has none: a remote control's carrier, a PWM edge, a reading of another lattice. It counts against the lattice.

All of these are sums over windows of readings. Prefix sums of charge and duration, kept as readings arrive, give any window's sum in constant time, with the two readings at its edges split by overlap. A lattice therefore costs a few operations per slot however many readings it spans, which is what lets the receiver try many lattices when a packet starts and only one per byte once it follows the packet's clock.

## Deciding

- A start needs a pulse that clears the quiet line's own extremes: the follower tracks a high quantile of the slot statistic over the quiet line and the start must clear a margin above it. A lone pulse that the quiet line itself produces (the tick, a supply spike) cannot open a byte.
- Within a byte the start pulse sets the amplitude a. A slot is lit when its evidence is nearer a than zero; the byte stands only if every slot is clearly one or the other and its flanks are dark.
- Inside a packet the next byte's onset is predicted from the bytes so far (a regression of onsets on byte index). Its slots are judged at the predicted lattice, refined by the start pulse's centroid; if there is no start where the clock puts one, the packet has ended.

## What this replaced

The lattice receiver before this one fitted each slot with a rectangle-and-exponential pulse by weighted least squares against a background taken as the least light of the bit before and after, and thresholded with a Gaussian noise model. On real captures one late crossing dragged that minimum below zero and every reading looked lit; ripple crests read as wide pulses; and the fits, repeated for hundreds of lattices, cost seven times CPU0's budget.
