# The two optical paths

[Component sheets](../../SOURCES.md#board) · [Peer candidates](peers.md) ·
[Interface standards](../../SOURCES.md#interfaces)

Stickwalker receives on an **external BPV10NF at G5** and transmits with
the **onboard IR928-6C/F1 at G46**. The stock receiver on G42 is a separate
circuit. The K150 guide's stock reception instructions do not set the
operating distance or sampling method for G5.

## Peer to Stick

The [installation](../../README.md#install-a-release) places the cathode at
G5 and the anode at ground. K150 V0.6 sheet 4 routes CN2 pin 16 through
EXT_GPIO5. S3 TRM ch. 6 maps the pad to GPIO5, RTC_GPIO5, TOUCH5 and
ADC1_CH4. Those functions share a physical node.

Vishay 81503 rev 2.3 pp. 1–3 gives the following inputs.

| Specified conditions | What the sheet gives |
| --- | --- |
| 1 mW/cm², 870 nm, 5 V reverse bias | 55 µA typical reverse light current |
| 1 mW/cm², 940 nm, 5 V reverse bias | 30 µA minimum, 60 µA typical |
| Dark, 0 V, 1 MHz | 11 pF typical junction capacitance |
| 830 nm, 10 V, 50 Ω | 80 ns typical rise and 60 ns typical fall |
| Angular response | Half sensitivity at ±20° |

Use figures 4–7 to relate bias, capacitance, wavelength and angle. The
870 nm row has no stated minimum. The 940 nm minimum belongs to its own
test. Neither the 50 Ω transient measurement nor a fixed capacitance
captures the entire voltage trajectory of an unloaded S3 pad.

**A scale check.** PICO-1 table 3-4 lists 2 pF typical input capacitance,
VIL up to 0.25 VDD and VIH from 0.75 VDD. At 3.3 V the span between
those guaranteed logic regions is 1.65 V. For illustration only, a constant
13 pF (11 + 2) across that span stores 21.45 pC of charge difference.
Removing it over 1.628 µs takes 13.2 µA average net current. This deliberately
omits board and header capacitance, bias dependence, initial voltage,
leakage, ambient charge, pulls and active sampling. It predicts neither
the actual switching point nor a minimum usable signal.

Start the experiment with current into the circuit. During a floating
interval the change in stored charge follows the integral of net current.
Include the effects of driving the pad, releasing it, changing mux and
connecting the sampling circuit. Carry charge and time across observations.
Apply thresholds or conversion only after solving for the node. Two useful
checks are equal integrated charge on an ideal isolated capacitor and a pulse
that falls entirely during active drive.

- GPIO or RMT can timestamp digital transitions only after the input changes
  logic state. Account for sampling, routing, the optional RMT filter and
  buffer service (TRM chs. 6, 37).
- ADC and touch paths require their own acquisition and conversion models
  (ch. 39). Establish loading, acquisition window, rearm, visibility to
  software and data loss before selecting a peripheral.
- For CPU sampling, vary clock, contention and interrupt timing with the
  actual firmware. Keep the exact instruction latency assumptions visible.
  A synthetic movie of ideal samples cannot establish observability.

## Stick to peer

K150 sheets 1, 2 and 4 connect the switched 5 V path to U3, R2 (10 Ω)
and low-side Q1. G46 reaches the gate through R3 (22 Ω), with R1 (10 kΩ)
to ground. [Power control](sticks3.md#power-and-buttons) determines whether
gate activity can produce any light. The companion schematic calls the
rail 5V_VBUS. Distinguish that from detecting a USB host.

Everlight DIR-0001718 rev 4 pp. 2–4 identifies the **F1** variant, rank
6-1 on the schematic. At 20 mA the typical peak is 940 nm, forward drop
1.25 V and full half-intensity angle 20° (±10°). The rank table uses
detector current at 4 mA LED drive in a specified test fixture. Its
650–1274 µA range is neither drive current nor radiant intensity in mW/sr.
The sheet specifies 50 mA continuous maximum at 25 °C. It does not establish
the permissible pulse envelope, actual switched current, absolute radiant
intensity or optical turn-off time in this board. Do not extrapolate a
drive recommendation from the 20 mA voltage. Resolve these limits before
selecting a transmit policy.

**The biggest gap is spectral.** IrPHY v1.4 specifies an 850–900 nm peak.
The HSDL-3208 p. 4 note 11 and HSDL-3209 p. 3 note 3 condition their
receiver specifications on that range and compliant pulses. TFBS4650
p. 5 also specifies 850–900 nm for sensitivity. The Stick LED's typical
940 nm peak is outside it. HSDL-3208's 8.1 µW/cm² in-band figure cannot
become a guaranteed threshold at 940 nm. Response there remains unknown.
The same candidate transmits at a typical 875 nm, much closer to the
BPV10NF's 870 nm test point in the other direction.

## What a comparison must preserve

Use the same distance, aim, movement and background when substituting a
Stick for one endpoint. Account for each emitter spectrum and angular
intensity, window, receiver acceptance and recovery. For a point source
in the far field, irradiance on a normal surface scales as radiant
intensity divided by squared distance. Near contact, lens separation,
finite apertures and alignment can dominate. Keep emitter and detector
locations distinct and check both directions independently.

Use a Stick pair to examine the 940 nm to BPV10NF path. That result cannot
resolve the Nintendo receiver's spectral response. Vary uncertain quantities
consistently per device and report when they reverse a design choice.
The receiver gets only its own observations. Retain the stimulus separately
to locate the first lost or ambiguous pulse.
