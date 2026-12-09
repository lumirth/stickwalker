# Infrared receiver requirements

What the receiver must do, with a source for each number. A requirement here is a gate: a release does not ship while it fails. Everything else `ir_verify` measures is telemetry. It is printed, and blocks nothing.

`e2e/ir_tools/report_card.py` prints these numbers for any firmware tree.

## Sources

- **[IrDA]** IrDA Serial Infrared Physical Layer Specification, version 1.4, 6 February 2001: Table 2 (p. 8), Table 3 (p. 9), Table 4 (p. 9), Appendix A.1 (p. 28).
- **[BPV10NF]** Vishay BPV10NF datasheet, document 81503, rev. 2.3, 2 September 2025: Basic Characteristics table and package drawing.
- **[S3]** Espressif ESP32-S3 Series Datasheet v2.2, Table 5-4, DC Characteristics (3.3 V, 25 °C).
- **[DOE]** US DOE, *Characterizing photometric flicker*. Incandescent lamps modulate at twice the mains frequency by 6–10% (60 Hz) or about 15% (50 Hz), smoothed by the filament's thermal inertia.
- **[LED]** Most phosphor-converted white LEDs emit no deep red or near-infrared ([PMC4763133, Fig. 1](https://pmc.ncbi.nlm.nih.gov/articles/PMC4763133/figure/fig1)). The BPV10NF responds from 780 to 1050 nm (half sensitivity).
- **[Stick]** Measurements of the StickS3 board in this repository: the bare-pin capacitance from the original Stick's touch reference (`diode.c` before 633663c: 7–14 pF), and the hardware statistical enclosure in `ir_verify` section 4, which the simulator must match or exceed in quiet spread, gap, recovery depth and rail ripple.
- **[Pokéwalker]** The Pokéwalker clocks its UART from 3.6864 MHz, which divides exactly to 115,200 baud.
- **Ambient currents** come from `tools/ir/ambient_current.py`. It integrates a blackbody spectrum, scaled to the stated illuminance, against the BPV10NF's relative sensitivity. The sensitivity curve is anchored at 60 µA per mW/cm² at 940 nm and 55 µA at 870 nm [BPV10NF].

## The peer's signal

| Requirement | Value | Source | Margin and why |
|---|---|---|---|
| Bit rate | 115.2 kbit/s ±0.87%: bit 2065.3–2101.5 cycles | [IrDA] Table 2, [Pokéwalker] | None. The spec's tolerance already covers any peer built to it. |
| Pulse width, transmitted | 1.41–2.23 µs: 338–535 cycles | [IrDA] Table 2 | None. Received pulses stretch by the diode's tail, which is modelled separately (below). |
| Edge jitter | ±6.5% of the bit: ±135 cycles | [IrDA] Table 3, §1.4.2 | The spec gives this as a percentage of the bit (§1.4.2) and of the pulse (Table 3). The bit reading is the larger, so it is the gate. |
| Strongest signal | 500 mW/cm²: 30 mA | [IrDA] Table 4 × 60 µA per mW/cm² | None. |
| Strong-signal tail | up to 0.17 of peak, τ = 300 cycles | [Stick] enclosure at 500 µA | The only measurement. Longer tails are telemetry until a capture at stronger signal says otherwise. |
| Weakest signal | **Chosen, not sourced:** 4.0 µA dark and room, 4.5 µA at 0.825 V trip, 6.0 µA at 2.475 V trip, 30 µA in daylight | — | See *Open: range* below. |

## The Stick

| Requirement | Value | Source | Margin and why |
|---|---|---|---|
| Diode | BPV10NF, plugged straight into the header | README | Substitute diodes (BPW34FA, VBP104FAS) are telemetry. |
| Pad capacitance (pin + diode at 3.3 V) | 9–30 pF | Bare pin 5–22 pF, the range `diode.c` accepts as a bare pin. Diode 5.4 pF at 3.3 V, from 11 pF typical at 0 V [BPV10NF] and the junction model in `pad_physics.rs`. Leads: two 0.5 mm legs at 2.54 mm pitch [BPV10NF], about 0.12 pF/cm, under 0.4 pF. | ±20% on the diode, because the datasheet gives only a typical value. The bare-pin range is the firmware's own acceptance, wider than the 7–14 pF measured [Stick]. 9 = 5 + 4.3; 30 ≈ 22 + 6.5 + 0.4, rounded up. Pads at 45–80 pF are telemetry. |
| Trip voltage | 0.825–2.475 V | [S3] V_IL ≤ 0.25·VDD, V_IH ≥ 0.75·VDD | None: datasheet limits. |
| Pull-down | 25–90 kΩ | [S3] gives 45 kΩ typical only | The firmware measures r_pd on every open, so spread costs little to cover. The range is the existing corner set, kept. |
| Rail ripple | 95 mV on a 24 µA room, and the PFM spikes | [Stick] enclosure | None: measured board noise. |

## The room

| Requirement | Value | Source | Margin and why |
|---|---|---|---|
| Sunlight | 10 klux: 102 µA typical by blackbody; 135 µA scaled to IrDA's 490 µW/cm² band level | [IrDA] A.1 item 2, `ambient_current.py` | Gate at 160 µA. 135 µA, plus 20% for a diode above typical, since the datasheet gives a minimum of half typical and no maximum. |
| Incandescent | 1000 lux: 52 µA typical, 120 Hz modulation of 6–15% | [IrDA] A.1 item 3, [DOE], `ambient_current.py` | Gate at 60 µA with 15% modulation. A dimmed lamp modulates more deeply at a lower mean, still at filament speed: up to 100% at 20 µA. |
| Fluorescent | 0.3 µW/cm² peak square wave at 20–200 kHz: 0.017 µA | [IrDA] A.1 item 4 × 55 µA per mW/cm² | Gate at 0.2 µA, about 10×, because passing it costs nothing. The 4–8 µA CFL cases are telemetry. |
| White LED lamps, OLED and LCD screens | No near-infrared | [LED] | All LED and screen PWM cases are telemetry. |
| Ambient changes | No faster than a filament or a moving shadow: ±15% over 0.5 ms, ±25% over 12.5 ms | [DOE]: a full-depth 120 Hz modulation moves 38% of its amplitude in 0.5 ms | Instant steps (`mid-step`, `teleport`, the triac holdouts and the triac FAR file) are telemetry. No lamp makes them. |
| Remotes and phone face sensors | No false byte, at any strength | 940 nm emitters at the diode's peak [BPV10NF] | Receiving a byte while one is firing is telemetry: no source asks for it. |
| A quiet line | No false byte in 10 s, in every gated room | Design rule: a false byte is worse than a lost one | — |

## The processor

| Requirement | Value | Source | Margin and why |
|---|---|---|---|
| CPU0 keeps up | Capture-ring peak under 50% through a 136-byte packet, under the emulator's priced CPU0, in dark (1.5 µA), room (20 µA) and daylight (160 µA), at 80 µA and at a close-range signal (2,000 µA in room light; 10,000 µA in the dark) | The one field failure (Ascrex, 2026-11-30) was CPU0 falling behind on a clean, strong, close-range packet. | 50% leaves room for the rest of the firmware's preemption. The priced model is harsher than silicon (e2e README), which adds margin. |

### What that leaves a decoder

The sampler hands CPU0 a reading each time the pad charges. Brighter light charges it sooner, so the reading rate follows the light, not the signal. The emulator's census of the receive path with decoding removed (`IR_INGEST_ONLY=1 tools/build.sh`, then `HEADROOM_BLOCKS=1 ir_verify --sweeps-only`), in CPU0 instructions per reading, 2026-12-09:

| Light | Readings per ms | Receive path | Left for decoding |
|---|---|---|---|
| Dark, 1.5 µA | ~370 | ~98 | ~280 |
| Room, 20 µA | ~510 | ~83 | ~215 |
| Daylight, 160 µA | ~1,000 | ~79 | ~85 |

While a byte is in flight the receive path costs about 13 fewer. A 136-byte packet lasts 11.8 ms, so the 50% ring gate lets a decoder run over these figures for the length of a packet. It can spend up to about 1.35× in daylight, 1.7× in room light and 1.9× in the dark, but only if CPU0 enters the packet caught up. Local main's decoder costs ~110–160 per reading in daylight, ~330 in room light and ~500 in the dark. Its quiet line alone costs more than a dark reading's period, so it enters dark packets thousands of readings behind.

## Open: range

IrDA asks a receiver to work down to 4 µW/cm², or 9 µW/cm² for low-power devices [IrDA] Table 4. On this diode that is 0.24–0.54 µA. No decoder here comes near it: local main reaches 2.1 µA in the dark, the slot receiver 2.4 µA. The Stick has no amplifier, and the pad's reading noise sets the floor.

So the weakest signal the Stick promises is a range decision, not a fact. The gates above keep the existing floors (4 µA dark, 30 µA in daylight), which main clears with about 2× margin. What distance those floors mean depends on how bright the DS and Pokéwalker emitters are. That has not been measured.

## Telemetry

Still run and printed, blocking nothing:

- the 45–80 pF pads, the substitute diodes and the slow-pad split-start phases;
- LED, OLED and screen PWM, and 4–8 µA fluorescent;
- instant ambient steps;
- clocks beyond ±0.87%, and pulses wider than 535 cycles;
- tails beyond the measured enclosure;
- reception during a remote or face sensor;
- the Profile B holdouts and the dual falsifiers.
