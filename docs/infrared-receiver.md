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

Between bytes the decoder follows the background, the light rate of unlit readings. It follows their median, not their mean: each reading moves it a 128th of itself toward that reading's rate. Light only adds charge, so the background is the level the readings fall back to. A peer coming closer sends pulses that stay under the start threshold for a while, and they light a fifth of the readings; a mean would rise by a fifth of their light, and the quiet readings between them would then read dark. A 128th a reading still follows the fastest change the requirements allow the room, 25% over 12.5 ms, within about thirty readings. It follows each reading one reading late, once the next shows that it did not begin a start: half of a pulse split across two readings stays under the start threshold, and taken at once it would move the background toward that light.

Each quiet reading's excess over the background feeds quantile followers, which set two floors: how far a quiet reading's excess reaches, and how far a slot's (three readings'). They too wait for the next reading. The approaching peer would teach these floors its pulses as well, a fifth of the quiet readings, until the floor rose over every pulse and the packet never started. But the noise moves both ways and light only one. Two more followers take the quiet readings' darkness, one reading's and three's, measured at the start of the poll gap, the most light the gap allows; and each floor stays under its dark twin. Measured at the gap's end instead, the darkness would hold half a poll gap of background, which in daylight is more than the noise. On a quiet line the darkness reaches further than the light, so the cap holds only when light that is not noise lifts the light side.

A level is background too: a lamp switching, a PWM dimmer's edge. A pulse lasts at most 535 cycles, and with a strong diode's tail its light stays over the start threshold for up to 900. So a lit run is a brighter level once a lit reading begins more than 900 cycles after the run's first reading ended. Counting from the first reading's end matters on a slow pad, whose readings last 950 cycles in the dark: counted from its start, one reading would be a level. No pulse darkens a reading, so a darker level only has to hold for a pulse's length; a late poll and a transmission's supply transient pass faster.

The driver stops the receiver while the Stick transmits. A capture that begins more than a byte after the scan's last reading takes its first reading's rate as the background, because a hand or a lamp moves the light by more than the noise over a transmission, and the follower would take dozens of readings to close the difference while the floors learned it as noise.

A byte may start at a reading whose excess, alone or with the reading before it (a pulse split across two), clears one and a half reading floors where the reading before did not. The excess is the least the poll gap allows, so a stalled poll does not read as light. For the same reason a reading is darker than the background only if the most light the gap allows is darker too: in daylight a reading lasts twenty to fifty cycles, half a poll gap of background is more than the start threshold, and tested at the gap's end every quiet reading would read dark, reset the background as a level, and leave the scan on its slow path. A quiet reading takes a short inline path; anything else goes to the slower one that follows runs and level changes.

Once a start is seen, the decoder waits until a reading crosses ten of the slowest bits past it, so the whole byte has arrived before it is judged. Outside a packet, the start is first checked for a level. After a pulse the light falls back toward the background, because a diode's tail begins under a fifth of the pulse and decays. So if the readings after the trigger stay lit, at light rates within a factor of two of each other, until one begins past a pulse's 900 cycles of light, the trigger was the edge of a level, the same one the scan's own rule finds. The scan then takes it from the reading after. Judged as a start, a dimmer's edge a few bits before a packet would lift every slot and frame the packet's first byte a slot early, and each edge of a 4 kHz dimmer would cost dozens of judgements.

## The lattice

A lattice is an onset t0, a bit period T and a pulse window W. Slot k, from −1 (the dark slot before the start) through 9 (the stop), has its onset at t0 + kT. Its pulse window opens 48 cycles before the onset and runs W: 760 cycles, or 1,100 for a transmitter whose pulses arrive later or longer. The rest of the slot, up to the next window, is its flank.

One pass over the byte's readings, the sweep, sums each window's charge and duration. A reading that touches a pulse window gives that slot its charge. One that spans two pulse windows is split between them by time. A reading wholly in a flank measures the background there. The pulse windows also sum where in the window their charge fell, which gives each lit slot's light centroid. A sweep costs a few operations per reading, and everything is integer: the processor divides floats in software.

### The background over a byte

Light between pulses changes no faster than a filament or a moving shadow, under a percent over a byte at the levels the requirements set, so one rate stands for a byte's background. At first it is the rate the scan followed up to the start. Once the lit slots are known, it is the pooled rate of the flanks with a dark slot on both sides, which hold no pulse's edge jitter and no diode's tail. For a byte whose pulses saturate the pad it is the dimmest such flank, because a saturated pulse's tail can outlast a slot in a dark room and only adds light. The pooled rate then carries on as the scan's background. The dimmest flank carries on only when it is above the scan's own: there it is a tail the scan must not take for a start. Below it, it is the least of a few flanks that each hold a reading or two of a quantized pad, and taken as the scan's background it would make the quiet readings after the byte look lit.

### Lit and dark

A slot's evidence e is its pulse window's charge above the background. The start's evidence is the first guess at a pulse's charge a. A slot is lit above 27/64 of a, and a becomes the lit slots' mean. Lit slots fall below the mean rather than above it: a pulse split by the sampler's dead time loses part of its charge, and a saturating pulse that one reading swallows gives one trip charge where two readings give two.

Under sparse sampling, when quiet readings last less than half the sampler's 224-cycle minimum period, a lit slot may hold two thirds of the mean, because one reading or two land in the pulse. There, for bytes that do not saturate the pad, a last pass draws the line at 27/64 of the dimmest lit slot, but never below a quarter of the mean, since a diode's tail lights a dark window with at most a sixth of a pulse. Where readings tile the line they see every pulse but for the dead time, and a lower line would only bring tails nearer it.

Saturation caps a pulse's charge at about a trip per poll, while a tail's light counts in full. A long tail, such as a 940 nm emitter's (its light reaches deep into the diode, and the carriers take thousands of cycles to diffuse out), can then put four tenths of a saturated pulse's charge into the slot after it. Brightness tells them apart. A slot later, the tail carries at most a twentieth of its pulse's light, so its shortest reading lasts about twenty times as long as the pulse's. A pulse the sampler catches late shows a shortest reading a few times its neighbour's. So for a saturating byte, a slot right after a lit one is that pulse's tail when its shortest reading lasts more than eight times the lit slot's. The same test keeps a tail out of the stop slot after a lit last bit, and out of slot −1 after the last byte. A flank is the dark between pulse windows, and the tail can light the flank after a tail slot too. Light there counts as a misplaced pulse only if the flank's shortest reading is within eight times the brightest lit slot's.

Under sparse sampling the tail meets the lowered line instead. Few readings land in a pulse, while a tail's faint light lies in every reading of the slot after, and the poll rounds it up to a whole step of the background. Each of the three or four readings in a slot then carries an eighth of a pulse reading's charge, which adds up to a third of a pulse slot's. Here the line from the dimmest lit slot does not help, but brightness does. The shortest pulse outlasts the sampler's period plus a reading, so each pulse holds at least one reading wholly inside it, and a slot's shortest reading shows that pulse's light in full. A slot right after a lit one is its tail when that light, over the background, is under a quarter of the lit slot's. The tail is a twentieth of the pulse, one poll step adds a few hundredths of the background, and at the 30 µA daylight floor a pulse adds a fifth of it. The same test applies to a lit flank. The decoder weighs a pair only when both slots stand over the line, once per judgement, and multiplies the comparison out rather than dividing. In daylight it runs for every lattice the search tries, and weighing every pair in every pass raised CPU0's peak backlog by twenty points.

### When a lattice holds a byte

A lattice holds a byte unless one of these is true:

- The start is unlit, or dimmer than the slot floor.
- Slot −1 or the stop slot is lit.
- A slot lies within half a slot floor of the line, so the noise could put it either side. Inside a packet such a byte is kept if its pulses carry at least half the last byte's charge: the packet's checksum decides, where dropping the byte loses the packet for certain.
- A slot is darker than the background by more than a floor and half a pulse. Light is never negative, so this says the background is wrong. The half pulse allows for a strongly pulled pad's quantization.
- A flank holds more than the line, or the floor if that is higher: a pulse where the byte has none. The exception is the flank after a lit slot of a saturating byte, which holds that pulse's tail.

A byte that is only its start pulse, seen while another emitter's light is on the line, is not taken as a byte.

Among lattices that hold a byte, the better one puts more charge in lit windows and less in dark ones. Among those that hold none, one whose only fault is a slot near the line ranks above the rest, because inside a packet it may still be the byte.

## Finding the lattice

**Seeking.** The seed puts the start pulse's light in the middle of the start's window. That light is the excess-weighted centroid of the readings that hold the pulse: from the trigger (or the reading before, if the pulse split across the two) while they stay clear of the noise, over at most 900 cycles from the trigger, and always the reading after the first lit one, which holds the rest of a split pulse. A saturated pulse trips the pad in its first cycles, so the middle of a long trigger reading would be the wrong place.

Each pass then fits the lit slots' light centroids as c + sk. The onset moves to put the light mid-window, and the period moves by s, but only if s is at least twice its standard error from the fit's own residuals. A centroid errs by a reading's length in weak light, and by a poll's spacing when the pad saturates. No move exceeds half a window over the slots. The lattice has settled when both its first and last slots move by less than an eighth of a window. Four passes at most.

**A packet's first byte.** The decoder seeks at the nominal period with the 1,100-cycle window. If that holds no byte but a start was seen, it tries an onset grid every 96 cycles across the start's readings and seeks from the best two. It then takes the shorter window if that holds the byte with at least nine tenths of the longer one's score, and refines.

**Bytes inside a packet.** The period is the packet's running mean over up to eight bytes, and the window is the first byte's. The decoder seeks from the start the scan saw, as long as the onset does not fall inside the last byte. If that lattice begins half a slot or more after the byte that would follow on, the scan may have missed that byte's start. A start pulse split across the sampler's dead time can leave neither half over the threshold, and a lattice from one of the byte's data pulses can hold a byte too. So the decoder tries the lattice that follows on, and takes it if it holds a byte; after a gap its start window is dark. The order matters. Tried first every time, the lattice that follows on carries the packet's period error into each next onset, and a saturated packet's wide window lets it pass while the error grows. If the seek fails, the scan may have missed the start: a pulse that crossed at the pull-down's switch during a stall is too uncertain to trigger, and the scan then triggers on a data pulse. The decoder therefore tries a lattice that begins where the last byte ended, since a packet's bytes usually follow on. Last, it tries the onset grid from the end of the last byte to the trigger.

The bit period stays within 2,060–2,107 cycles, which is IrDA's ±0.87% plus a quarter percent for the decoder's own estimate.

If no lattice holds a byte inside a packet, and a pulse there stood well clear of the noise, the framing is unknown. A later start could be a pulse inside a byte, so starts wait until the line has been dark for a whole frame. That does not apply if the light held its level as above: that is the background stepping, and the scan takes it from the reading after. The level test runs only once the search has failed. On a slow pad a reading spans most of the dark between two pulses, so a byte of consecutive pulses can look held over a pulse's light.

## Remote controls

A remote's carrier pulses, 36–56 kHz, fall on or near the IrDA bit grid. At 56 kHz a pulse falls every two bit slots, and in weak light a reading lasts as long as either kind of pulse, so it shows only extra charge. Like a peer's own IrDA receiver and UART, the decoder frames such bursts as bytes, and the packet checksum discards them. What it must do is decode the packet that follows.

## What this replaced

The first lattice receiver fitted each slot with a rectangle-and-exponential pulse by weighted least squares, against a background taken as the least light of the bit before and after, and thresholded with a Gaussian noise model. On real captures one late crossing dragged that minimum below zero and every reading looked lit. Ripple crests read as wide pulses. The fits, repeated for hundreds of lattices, cost seven times CPU0's budget.

The second interpolated each slot's background between the flanks either side, using prefix sums and floating point, and searched onsets on a grid. In short flanks its background fit read pulses as background, and in daylight it cost more than the readings left. The current receiver keeps its windows and its flank test. It measures the background once per byte from the dark flanks, lets the light's centroids place the lattice, and does it all in integers.
