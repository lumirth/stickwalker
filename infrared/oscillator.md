# Can G5 keep time with light?

Run `python3 tests/receiver.py --oscillator` for the [desktop experiment](../tests/receiver/oscillator.c).

A short flash can change the timing of a circuit long after its charge
has been replaced. **Let each crossing start the next cycle.** A later
crossing delays the reset, and the next ramp inherits that delay. In
a circuit reset on a fixed schedule, the same delay can disappear.

## A possible circuit inside the S3

The [ESP32-S3 manual](https://documentation.espressif.com/esp32-s3_technical_reference_manual_en.pdf#page=477)
§6.5 and table 6.11-1 describe direct matrix paths 208–212, output
inversion and open drain. Consider G5 as both the source and destination
of path 208. Enable input, pull-up and inverted open-drain output.
Bypass the input filter and both synchronizers. Keep a separate input
route to the CPU. The BPV10NF stays wired as [installed](../README.md).

1. While the pad reads low, the output releases it. The pull-up
   charges the diode. Photocurrent opposes that current.
2. After the pad reads high, the output sinks current. The voltage
   falls until the input reads low again.
3. After the return delay the sink releases. No processor writes
   are needed to schedule either transition.

The manual illustrates routing between pins. It doesn't guarantee
oscillation back into the same pin, the loop delay, its stability,
or visibility of a very short high. This experiment grants a digital
feedback path with equal delay on each transition. It does not run
that route in the K150 simulator.

Use [unit A's diode](discovery.md#a-reset-can-reveal-timing) at 3.3 V,
a 45 kΩ pull-up and trips at 1.75 V rising and 1.55 V falling. Leave
the pull-up connected during reset. Approximate the sink by 18 Ω
from 0.495 V / 28 mA at one drive setting in [PICO-1 table 3-4](../SOURCES.md#processor-and-tools).
That single point doesn't specify a resistance curve. Also try 100 Ω.
Retain charge through every switch. Check both half-cycles against
the exact RC solution with constant capacitance.

## A phase shift outlasts a flash

Use a 5 ns delay each way and 18 Ω. Quiet cycles take about 316 ns.
Start one [A(E) flash](peer.c) at 24 evenly spaced offsets between
the eighth and ninth of 24 rising edges. Try 64 observation phases
within one 240 MHz cycle per offset, giving 1,536 cases per row.
Power is in µW/cm² at the diode.

| Power | Largest period increase | Delay of final edge | All rises | Omit middle eight rises | Allow period variation |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 2.25 | 0.75 ns | 3.98–4.08 ns | 787 | 426 | 0 |
| 4.5 | 1.51 ns | 7.95–8.16 ns | 1,259 | 1,259 | 715 |
| 9 | 3.03 ns | 15.92–16.33 ns | 1,536 | 1,536 | 1,536 |

Counts are observations inconsistent with a quiet oscillator. Grant
a timestamp rounded up to the next CPU tick for every rising edge.
Fit an unknown quiet period and phase. If two timestamps differ by
$d$ ticks over $n$ periods, the period lies strictly between
$(d-1)/n$ and $(d+1)/n$. Intersect all such intervals. The last
column widens each end by 1/32 tick (0.13 ns) to allow variation
in each quiet period. It uses all rises.

Omitting rises 9–16 removes every rise during illumination. The
observer still knows how many cycles elapsed. At power 9, **the edges
before and after the flash suffice in every tested alignment**.

As a control, round each transition up to an 80 MHz boundary before
starting the feedback delay. Keep the hypothetical observer on the
raw pad. At 2.25 the final shift disappears. At 9 it grows to
62.5–75 ns. A small change can leave the action on the same clock
edge or move it by an entire tick. This control isolates quantization
and makes no claim that G5 offers both paths simultaneously.

## Can a missed high be a measurement?

Replace the edge timer with ten level reads per cycle, one CPU tick
apart. Grant coarse acquisition. Center the groups near the first
quiet rise and advance by the quiet period rounded to half a tick,
alternating integer spacings as needed. Keep the schedule fixed
through the flash. The calculation checks that no group samples
a neighboring pulse. Generating these reads in firmware remains open.

For a proposed period $P$, subtract $iP$ from every sample time in
group $i$. All highs should fit in one interval without enclosing
any low. Neither the width nor the position of the interval is known.
Test all periods within one tick of the group spacing rounded to the
nearest tick, rounding halves up. The order can change only when
two samples coincide, at rational periods with denominator at most
23. Test between those points. A tie between opposite levels cannot
rescue a fit.

For example, suppose groups one and three both read high at offset
four. The sample at offset four in group two lies exactly between
them after shifting. **If group two reads entirely low, it disproves
every fixed period.** Dropping that group loses the evidence.

| Delay each way | Power | Ignore all-low groups | Keep every read | Allow read-time error |
| ---: | ---: | ---: | ---: | ---: |
| 2 ns | 2.25 | 0 | 1,040 | 915 |
| 5 ns | 2.25 | 1,100 | 1,100 | 0 |
| 10 ns | 2.25 | 1,536 | 1,536 | 1,229 |
| 5 ns | 4.5 | 1,536 | 1,536 | 1,031 |
| 5 ns | 9 | 1,536 | 1,536 | 1,536 |

The last column lets each quiet sample move independently by ±1/8
tick (0.52 ns). A low must now lie at least 1/4 tick inside both
extreme highs to contradict them. Search in quarter ticks to keep
the same rational denominator bound. This tests alternative quiet
explanations for the same readings. It doesn't inject random noise.

At 2 ns the highs last about half a CPU tick. At 5 ns the quiet
period is close to 76 ticks and the observer repeatedly sees similar
parts of the waveform. An easier pulse to sample can give a weaker
timing distinction. These are controlled grids on one circuit, with
no acquisition cost, background changes or unrelated switching.
A departure from periodicity alone identifies neither light nor data.

The attractive property is **carrying time through a reset**. A
practical design would need that benefit over a range of delays,
thresholds and initial alignments. Keep the [single pull](interrogation.md)
as the simpler engineering candidate while the feedback path depends
on uncharacterized timing.
