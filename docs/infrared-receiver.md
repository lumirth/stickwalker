# Infrared receiver

How core 0 turns the sampler's readings into bytes, and the physical reason for each part. The code is `main/infrared/infrared_decoder.c`. [Architecture](architecture.md#infrared) covers the hardware and the sampler; [requirements](infrared-requirements.md) gives the conditions it must meet and their sources.

## What a byte does to the readings

A peer sends a byte as IrDA SIR at 115.2 kbaud: ten slots of about 2,083 cycles (start, eight data bits, stop), within IrDA's ±0.87%. A zero bit (and the start) is a pulse of light 338–535 cycles long, about 390 from a Stick, with its edges up to 135 cycles off the bit clock. The Stick's diode stretches it with a tail of up to 0.17 of the peak that fades over about 300 cycles.

Each reading is an interval: the pad floated from its release to its crossing and collected one trip charge, part light and, once the pull-down switched on, part pull-down. Taking the pull-down's share out leaves the reading's light q over its duration d, and u, how uncertain the poll timing makes q. A reading's light is the background's rate times its length, plus whatever pulses overlap it. Readings never overlap, and a pulse may split across two.

How often readings come depends on the light, not the signal. In the dark readings come about every 650 cycles and one holds a whole pulse. In room light they come about every 470. In daylight (160 µA) the pad trips in about 50 cycles, but the sampler waits at least 224 cycles between releases, which caps core 0's readings at about 1,070 per millisecond, so it sees a pulse only through the one or two readings that land in it. A pulse strong enough to trip the pad twice or more saturates it: the readings during the pulse are a few cycles long and come every poll, and its tail keeps tripping the pad for a while after.

## Where the noise comes from

On a real StickS3 most of a reading's charge comes from the pull-down: about 590 charge units per cycle of pulled time against about 3,000 of light in a quiet room. Timing is therefore the noise, and its sources are physical:

- Core 0's activity delays core 1's polls. The 1 kHz FreeRTOS tick and the decoder's own bursts change readings by 10 to 20 cycles; this is a property of the board, present in every quiet capture.
- Supply transients after a transmission make single crossings late by up to ten cycles.
- Supply ripple on a slow pad moves the trip charge sinusoidally, at tens of kHz.
- A strongly pulled pad quantizes its readings in steps of about a sixth of a pulse.
- The background itself steps when a lamp switches and swings with PWM lighting.

None of these is Gaussian, several are one-sided, and they change with what the Stick is doing. The receiver measures the noise of its own statistic on the quiet line, continuously, rather than assuming a distribution.

## The scan

Between bytes the decoder follows the background, the light rate of unlit readings, with a time constant of eight readings. A level that holds longer than any pulse is background too: a lamp switching, a PWM dimmer's edge. Each quiet reading's excess over the background feeds quantile followers, which set two floors: how far a quiet reading's excess reaches, and how far a slot's.

A byte may start at a reading whose excess, alone or with the reading before it (a pulse split across two), clears one and a half reading floors where the reading before did not. The excess is the least the poll gap allows, so a stalled poll does not read as light. A quiet reading costs a few dozen instructions; anything else goes to the slower path that follows runs and level changes.

Once a start is seen, the decoder waits until a reading crosses ten of the slowest bits past it, so the whole byte has arrived before it is judged.

## The lattice

A lattice is an onset t0, a bit period T and a pulse window W. Slot k, from −1 (the dark slot before the start) through 9 (the stop), has its onset at t0 + kT. Its pulse window opens 48 cycles before the onset and runs W: 760 cycles, or 1,100 for a transmitter whose pulses arrive later or longer. The rest of the slot, up to the next window, is its flank.

One pass over the byte's readings, the sweep, sums each window's charge and duration. A reading that touches a pulse window gives that slot its charge. One that spans two pulse windows is split between them by time. A reading wholly in a flank measures the background there. The pulse windows also sum where in the window their charge fell, which gives each lit slot's light centroid. A sweep costs a few operations per reading, and everything is integer: the processor divides floats in software.

### The background over a byte

Light between pulses changes no faster than a filament or a moving shadow, under a percent over a byte at the levels the requirements set, so one rate stands for a byte's background. At first it is the rate the scan followed up to the start. Once the lit slots are known, it is the pooled rate of the flanks with a dark slot on both sides, which hold no pulse's edge jitter and no diode's tail. For a byte whose pulses saturate the pad it is the dimmest such flank, because a saturated pulse's tail can outlast a slot in a dark room and only adds light. The byte's background then carries on as the scan's.

### Lit and dark

A slot's evidence e is its pulse window's charge above the background. The start's evidence is the first guess at a pulse's charge a. A slot is lit above 27/64 of a, and a becomes the lit slots' mean. Lit slots fall below the mean rather than above it: a pulse split by the sampler's dead time loses part of its charge, and a saturating pulse that one reading swallows gives one trip charge where two readings give two.

Under sparse sampling a lit slot may hold two thirds of the mean, because one reading or two land in the pulse. For bytes that do not saturate the pad, a last pass draws the line at 27/64 of the dimmest lit slot, but never below a quarter of the mean, since a diode's tail lights a dark window with at most a sixth of a pulse.

### When a lattice holds a byte

A lattice holds a byte unless one of these is true:

- The start is unlit, or dimmer than the slot floor.
- Slot −1 or the stop slot is lit.
- A slot lies within half a slot floor of the line, so the noise could put it either side.
- A slot is darker than the background by more than a floor and half a pulse. Light is never negative, so this says the background is wrong. The half pulse allows for a strongly pulled pad's quantization.
- A flank holds more than the line, or the floor if that is higher: a pulse where the byte has none. The exception is the flank after a lit slot of a saturating byte, which holds that pulse's tail.

A byte that is only its start pulse, seen while another emitter's light is on the line, is not taken as a byte.

Among lattices that hold a byte, the better one puts more charge in lit windows and less in dark ones.

## Finding the lattice

**Seeking.** The seed puts the start pulse's light in the middle of the start's window. That light is the excess-weighted centroid of the readings that hold the pulse: from the trigger (or the reading before, if the pulse split across the two) while they stay clear of the noise, over at most the longest pulse. A saturated pulse trips the pad in its first cycles, so the middle of a long trigger reading would be the wrong place.

Each pass then fits the lit slots' light centroids as c + sk. The onset moves to put the light mid-window, and the period moves by s, but only if s is at least twice its standard error from the fit's own residuals. A centroid errs by a reading's length in weak light, and by a poll's spacing when the pad saturates. No move exceeds half a window over the slots. The lattice has settled when both its first and last slots move by less than an eighth of a window. Four passes at most.

**A packet's first byte.** The decoder seeks at the nominal period with the 1,100-cycle window. If that holds no byte but a start was seen, it tries an onset grid every 96 cycles across the start's readings and seeks from the best two. It then takes the shorter window if that holds the byte with at least nine tenths of the longer one's score, and refines.

**Bytes inside a packet.** The period is the packet's running mean over up to eight bytes, and the window is the first byte's. The decoder seeks from the start the scan saw, as long as the onset does not fall inside the last byte. If that fails, the scan may have missed the start: a pulse that crossed at the pull-down's switch during a stall is too uncertain to trigger, and the scan then triggers on a data pulse. The decoder therefore tries a lattice that begins where the last byte ended, since a packet's bytes usually follow on. Last, it tries the onset grid from the end of the last byte to the trigger.

The bit period stays within 2,060–2,107 cycles, which is IrDA's ±0.87% plus a quarter percent for the decoder's own estimate.

If no lattice holds a byte inside a packet, and a pulse there stood well clear of the noise, the framing is unknown. A later start could be a pulse inside a byte, so starts wait until the line has been dark for a whole frame.

## Remote controls

A remote's carrier pulses, 36–56 kHz, fall on or near the IrDA bit grid. At 56 kHz a pulse falls every two bit slots, and in weak light a reading lasts as long as either kind of pulse, so it shows only extra charge. Like a peer's own IrDA receiver and UART, the decoder frames such bursts as bytes, and the packet checksum discards them. What it must do is decode the packet that follows.

## What this replaced

The first lattice receiver fitted each slot with a rectangle-and-exponential pulse by weighted least squares, against a background taken as the least light of the bit before and after, and thresholded with a Gaussian noise model. On real captures one late crossing dragged that minimum below zero and every reading looked lit. Ripple crests read as wide pulses. The fits, repeated for hundreds of lattices, cost seven times CPU0's budget.

The second interpolated each slot's background between the flanks either side, using prefix sums and floating point, and searched onsets on a grid. In short flanks its background fit read pulses as background, and in daylight it cost more than the readings left. The current receiver keeps its windows and its flank test. It measures the background once per byte from the dark flanks, lets the light's centroids place the lattice, and does it all in integers.
