# Finish the receiver

Goal: every gate in docs/infrared-requirements.md passes on the held-out draws (e2e/heldout.txt), and the journeys pass. What was done is in the commits.

## Poll quantization

- [ ] A fixed poll allowance is the wrong shape: a step holds, and readings of one path share their phase, so the allowance is a bias, not an uncertainty. Candidate: a background per sampler path, each with its own level and floor.
- [ ] Daylight 30 µA on a 9 pF pad: a one-trip lit slot against dark slots a poll step over the background. Slot sums cannot part them.
- [ ] Flicker floor near 4.0 µA on some streams: a cliff from the pulled quantization, worst where the 20 µA mean crosses the pull-down's switch. Measure the cliff directly.
- [ ] Wrong first bytes at high ambient: a run of a sampler path other than the background's reads as light. Path offsets help but do not close it.

## Sampler duty

- [ ] Daylight 45 µA at the 2.475 V trip: the pad senses about 19% of the time, so a pulse moves a reading by one poll, as a step does. The fix is the sampler's duty, not the decoder.
- [ ] A merged start reading is placed mid-span, so the onset can run up to half a span late. Place its light at its first release.

## Floors and sub-floor signal

- [ ] Dark approach from 0.8 µA: the bright side fills its cap on the peer's own sub-floor pulses and lifts the threshold as the first required byte arrives. Needs a bright-side measure that signal on the bit lattice cannot fill.
- [ ] Slow pad under deep flicker: the slot floor reaches the pulses, a start in doubt by the floor's margin ranks last, and a lattice 850 cycles late wins.

## Packet framing

- [ ] The lattice that follows on can pass with half of a split start's light. Its start window should hold three quarters of the packet's pulse.
- [ ] The held-out failure rate is not falling across candidates; several failures lose whole packets. Find the shared cause before fixing any one.

## Tails

- [ ] The tail rule is fitted to one exponential. Derive the family (absorption depth at 880 and 940 nm, diffusion from below the depletion layer, the emitter's fall time) and gate it.

## CPU

- [ ] The loose-header-contact journey overflows the ring.
- [ ] Daylight's priced ring peak reaches the 50% gate on its worst draws: the climb during the packet varies between draws for a reason not yet known.

## Model and requirements

Hardware notes: `~/Desktop/stickwalker-hardware-notes/NOTES.md`. Read them before the peer front end, the tail rules or the transmit rows.

- [ ] Peer front end: likely a Vishay TFBS4650, whose overload is an irradiance limit and whose RXD gives a fixed 1.7–2.9 µs output. Replace the pulse-width overload model.
- [ ] Transmit rows on the requirements page: the Stick's emitter, width as emitted, turnaround after receive.
- [ ] Geometry in the simulator: emitter strength, distance and angle set signal and ambient together; approach and wobble as paths.
- [ ] A shadow during an approach dims ~75% in 12.5 ms; the requirements allow 25%.
- [ ] Check the model is not harsher than hardware: a too-harsh model grows defences.
- [ ] Peer pulse edges (up to 72 cycles) are excluded from gating; bound the diode's sensitivity and the pad's capacitance from above.
- [ ] Gates not yet drawn: CPU at the trip and capacitance corners at 160 µA, a peer timing row, tails to 30 mA.
- [ ] Recover or justify against main: clock tolerance, flicker, holdouts, the out-of-contract fleet.
- [ ] A telemetry mode for out-of-contract journeys (slow pads, LED room, sub-floor approach).
- [ ] The original-walker peer: its paths, clock skew, slow EEPROM and states per block.

## Tools

- [ ] `pad_physics::solver_tests::deterministic_crossings_match_read_stepping` fails (daylight: the solver flags 0 merged trips where read-stepping flags 8); it failed before CI ran the e2e library tests.
- [ ] Re-run the journeys with CPU0 priced and merging on.
- [ ] Trace readings as differences, so the firmware trace holds a whole packet.
- [ ] `obs_replay.py` can match the wrong packet when two share a header; match by turn time.
