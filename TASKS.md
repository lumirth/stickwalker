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
- [ ] `e2e/infrared.py` baseline check (record the baseline if only intended changes)
- [ ] Journeys pass (full set)
- [x] Docs: requirements (remote row, sparse sampling, decoder costs), infrared-receiver.md rewritten, architecture core-0 text, e2e README IR tools, decoder header comment
- [ ] History: squash WIP commits, clear messages; nothing pushed

## Notes

- Report card: `python3 e2e/ir_tools/report_card.py --name NAME` (all 4 streams, ~3 min).
- Cost census: `e2e/ir_tools/cost.sh` (builds the cost firmware, runs dark/room/daylight, rebuilds the normal firmware).
- Budget per reading after the receive path: ~280 dark, ~215 room, ~85 daylight instructions.
- Replay a case: `IR_DUMP=DIR/ IR_ONLY="name" ir_verify > DIR/index.log; python3 e2e/ir_replay.py --trace DIR/000123.txt`.
