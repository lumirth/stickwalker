# Finish the receiver

Goal: every gate in docs/infrared-requirements.md passing on noise streams 0–3, the journeys passing, docs matching the code, history tidy. Branch: ir-lattice.

## Checklist

- [x] Source the 4 µA floor (IrDA low-power 3.6 mW/sr at 5 cm, min-sensitivity BPV10NF)
- [x] Daylight 30 µA reasoning: a 4 µA pulse shortens a 51-cycle reading by ~1.2 cycles, one poll step; the floor measures 11–19 µA on streams 0–3. Added the sparse sampling (224-cycle minimum period) to the doc.
- [x] Transmitter-before-trace fix on local main (0cd7bd3; send journey passes)
- [x] Source the remote-control gate: emitter intensity, distance, carrier set
- [x] Remote gate, second look: "no false byte" was mine and duration can't tell a 56 kHz pulse from an IrDA one at weak light (one reading holds either). A peer's UART frames a 56 kHz carrier as bytes too and the packet checksum discards them. Gate: a packet after each remote's burst decodes (16 cases); burst bytes are telemetry.
- [x] Integer judging core: no float, one judgement per byte when the light sits inside its windows, byte horizon precomputed, quiet-line scan fast path
- [x] Background from dark-dark flanks pooled (the line fit read pulses in short flanks as background)
- [x] Start seeded from the start pulse's light centroid (a saturated pulse trips at its first cycle)
- [x] Bit periods: IrDA ±0.87% plus 0.25% for the estimate (was ±2.5%)
- [x] in_requirements matches the page: ambient ≤ 160 µA, one tail only; sun-contact 180 µA CPU case is telemetry
- [x] Sampler, second look. The 224-cycle minimum period sets daylight's ~1,000 readings/ms and leaves the pad driven, and blind, for ~170 of every 224 cycles at 160 µA, so a pulse shows in one or two readings and lit slots differ ~2:1. Fixed in the decoder (the lit line from the dimmest lit slot, unsaturated bytes). The decoder costs ~120 insns/reading in daylight against the ~85 left; the ring peaks at 17–18% through a packet, under the 50% gate, so no sampler change. If daylight ever needs more: count several trips per reading inside the minimum period (same reading rate, ~70% of the light seen).
- [x] Decoder fits the CPU gate (ring < 50%): dark 1.7–4.7%, room 2.2%, daylight 17–18%; sun-contact 180 µA is telemetry (99%)
- [x] Fleet gated on stream 0: W1 (start crossed at the pull-down switch during a stall: continuation lattice from the last byte's end), shift C=19 R=25 (pad quantization: darker-than-background margin is half a pulse), strong 10 mA (period moves only when twice its SE; flank after a lit slot of a saturating byte holds the tail; dimmest dark flank as the background under saturation), strong 30 mA (dropped the 1450 window)
- [x] Stream 2 daylight 30 µA bit=2102: sparse sampling, see Sampler
- [x] Captures, bootstrap, structural, mechanism, floors, enclosure, diode, lockstep: 0 on streams 0–3
- [x] Fleet gated: 0 on streams 0–3
- [x] FAR gated rooms: 0 false bytes on streams 0–3
- [x] Report card clean on streams 0–3 (`e2e/local/ir/report/lattice-final.json`)
- [x] `e2e/infrared.py` baseline check (record the baseline if only intended changes)
- [x] Journeys pass (full set). Main passes 78 of 82; this branch was at 53. Fixed so far, each from a replayed session:
  - [x] Peer clocks in the journeys held to IrDA's ±0.87% (were ±1.2–2%, past the requirement; a retail Pokéwalker divides 3.6864 MHz exactly)
  - [x] An in-packet byte with a slot near the line goes on to the checksum (verdict 6 inside a packet, pulses at least half the last byte's)
  - [x] Scan background after a saturating byte stays the scan's own (the dimmest flank ran 20% low and ratcheted the noise floor ~250 a turn)
  - [x] Background follows a quiet reading one reading late (half a split start lifted it and hid the start)
  - [x] A capture that begins more than a byte after the last reading re-seeds the background (light moved during the transmission)
  - [x] Level change measured from the first lit reading's end (a slow pad's 950-cycle reading alone exceeded the 900-cycle span, so every pulse reset the background); a darker level after a pulse's length
  - [x] Start light: 900 cycles from the trigger plus always the reading after the first lit one (the rest of a split pulse)
  - [x] Saturated byte's dimmest flank hands over to the scan only upward
  - [x] PWM room overflow: light held at one level after a start is a level, not a start (was 8 slot visits per reading); over the scan's 900-cycle span, out of packets; in packets only once the search fails, instead of resync
  - [x] peers-* bright path: a 940 nm tail put 0.4 of a saturated pulse into the next slot; a slot after a lit one is its tail when its shortest reading lasts > 8x the lit slot's
  - [x] In-packet ambiguous lattice ranks above other rejects (a stop-lit lattice outscored it, so the checksum never got the byte)
  - [x] Missed in-packet start (half of a split start under the threshold): try the byte that follows on when the seek's onset is half a slot past it. Tried first always, it carried the period error forward and broke strong 10 mA.
  - [x] CPU: daylight ring peak had risen to 52% (gate 50%): the deferred follow looked the last reading up again. Carried its rate forward: 22–35% (layout moves it ±5)
  - [x] Sampler fence: light can raise the pin before the recharge write lands, so the release write could queue behind it (unfenced-recharge failures on main too); memw after the charge wait
  - [x] Saturated tail at slot -1 and the stop; flank light fainter than a pulse is a tail (peers-battery-bright)
  - [x] Sparse sampling: a slot after a lit one is its tail if its brightest light over the background is under a quarter of the lit slot's (peers-bright-daylight); same test for flanks
  - [x] Journeys aligned with the requirements: slow/wide pads at the 30 pF ceiling, the PWM room replaced by a 120 Hz filament room at the ambient-change limit (`lamp-room`), approach from the 4 µA floor
  - [x] CPU: the sparse tail weighing first pushed the daylight peak to 57–63%; weighed only for adjacent slots both over the line, once per judgement, without division, and the flank's shortest reading found only when a flank holds light: 39–43%
  - [x] Full journeys: 82 passed, 0 failed (r7). `e2e/infrared.py`: PASS on four streams, 0 known. Report card: every gated row passes
  - [x] Docs: tail tests in infrared-receiver.md, cost figures and peaks in infrared-requirements.md, obs_replay in e2e/README.md
  - [x] History: WIP folded into commits by topic; old tip kept as backup/ir-lattice-before-tidy
  - [x] Re-run report card and `e2e/infrared.py` after the decoder changes
- [x] Docs: requirements (remote row, sparse sampling, decoder costs), infrared-receiver.md rewritten, architecture core-0 text, e2e README IR tools, decoder header comment
- [x] History: squash WIP commits, clear messages; nothing pushed

## Structural (2026-12-09; before the review list)

- [x] Sampler trip merging, host model first (`IR_MERGE_WINDOW`), then `infrared_measure.S` (`INFRARED_MERGE_WINDOW_CYCLES`, default 0). Stream 0, stable decoder: readings 991/ms (W=0) → 878 (224) → 499 (448); daylight CPU peak 59–64% → 7.2–9.9% (W=448); daylight floor worse: 16-seed failure rate at 160 µA ambient, 12/16/20 µA: 3,4,1 of 16 unmerged vs 10,10,4 merged. Amplitude 4.3x, quiet sd 3.7x: the decoder does not yet use a merged reading's extra charge.
- [ ] Decide the daylight CPU fix from that: merge, an exact repeat count at the sampler, or the parked decoder lane (79.5 insns/obs, peak 32.1%, exact)
- [x] `STICK_PRICE_CPU0=1` prices CPU0 in the journeys (rig.rs)
- [ ] Report priced journey failures, branch and main, before fixing any
- [ ] Upstream walker peer: `pokewalker/upstream/src/support/ir.c` and the M95512 driver unmodified, host-built with the H8 data model (`e2e/c_shim/upstream_walker`); journey `upstream-peer`
- [ ] Reuse path parked (`e2e/local/parked/`) until the merge result is weighed

## Review (2026-12-08), still open

- [ ] Gates: 4 µA under a fully flickering 20 µA lamp (7.74 now), trip/capacitance corners at 160 µA CPU, slow ambient change (fleet cases in), weak approach (dark and room fail: the light-side floor ratchets on sub-floor pulses)
- [ ] Recover or justify: clock tolerance, flicker, holdouts, out-of-contract fleet vs main
- [ ] Finished-means list: fresh streams, joint falsifier, margins, tails to 30 mA, CPU above 160 µA, 2.5 µA floor, peer timing row, trip corners at 30 µA, speaker silent during receive, transmit requirements, diode and capacitance upper bounds

## Notes

- Report card: `python3 e2e/ir_tools/report_card.py --name NAME` (all 4 streams, ~3 min).
- Cost census: `e2e/ir_tools/cost.sh` (builds the cost firmware, runs dark/room/daylight, rebuilds the normal firmware).
- Budget per reading after the receive path: ~280 dark, ~215 room, ~85 daylight instructions.
- Replay a journey: `SIM_STOP_US=100 STICK_OBS_LOG=X.obs python3 e2e/journeys.py ... --filter NAME --output OUT`, then `python3 e2e/ir_tools/obs_replay.py --continuous X.obs OUT/NAME/reply.txt --dump DIR` (names the first reply the current decoder misses; trace the dump with `e2e/ir_replay.py --trace`).
- Replay a case: `IR_DUMP=DIR/ IR_ONLY="name" ir_verify > DIR/index.log; python3 e2e/ir_replay.py --trace DIR/000123.txt`.
