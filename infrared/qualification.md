# Can a player swap in a Stick?

A useful comparison starts with a pair of originals that work. Keep the
room, grip, separation, partner and start order. Give one player a Stick
and recompute both beams. Move the exchange all the way through the
game. **What did the players see? What did each device keep? How long
did they have to hold still?**

A particularly good control is a short refusal. A paired walker offers
the DS its identity. The DS should receive the complete status and
decline another registration. Both devices agree and both keep their
data. This finds a receiver that hears just the first byte and an
observer that calls any disconnect a failure. Give the same pair fresh
data and we can ask about a 368-page transfer, a meeting and a return.

## How to judge a substitution

[The original pair](standard.md) defines the ordinary placements and
the margin around them. Do the substitution in both walker roles, then
with two independently assembled Sticks. For the DS, first test the
short refusal and then complete every action. Include both the ideal
common sight line and the [actual spacing between the lenses](../docs/hardware/infrared.md).
Give the Stick a trimmed diode. Aim the **gap** between the dome and
the emitter at the other window.

Use the first clean attempt. A walker meeting needs one opening probe
from each player, a DS transfer one from the walker. Keep the order of
the speakers. Check the bytes even before the checksum, every turn
and both retained outcomes. Record useful retries separately. This
keeps a protocol recovery from hiding a weak receiver. Where neither
pair works we still check integrity.

[The observer](qualify/assess.py) verifies the coordinates before
scoring. A missing row, repeated assembly or wrong timing study should
stop the comparison. For each sweep it prints successes for both (`=`),
just the original (`-`), just the Stick (`+`) or neither (`.`). It
highlights losses bracketed by successes even beyond the last working
original. A thin hole can indicate an unfortunate phase or load
transition. A broad decline with distance suggests checking signal
power first.

## A room and two instruments

Start at Nintendo's 5 cm. Test half to twice that far, one lens pitch
of lateral error and the [typical half-response angle](standard.md#ordinary-reference-points)
of 15° separately. Match their combinations where the originals
succeed at the reference points. For joint variation keep the distance
range, add up to 5.1 mm lateral and 3.4 mm vertical offset, and turn by
up to 10°. Repeat with the turn in any direction and varied roll.
Vary window transmission from 80 to 100% and the tip projection from
8.6 to 11.9 mm. A separate comparison sights on the dome. This matters
especially at short range where the angle between the two rays grows
even as the light gets stronger.

| What varies together | How to read the comparison |
| --- | --- |
| Light and current | [Illumination](illumination.md) gives the spectrum and angle calculation. Use 0, 20, 60, 100, 230 and 490 µW/cm² with steady light or 5% modulation at 100 or 120 Hz. The same diode converts the lamp and the flash. At 30–60 nA per µW/cm², 490 supplies 14.7–29.4 µA before ripple. |
| Hand and background | [Move a shadow](qualify/field.c) through a 1,000 lux cone in 0.2–1 s. At 60 nA per µW/cm² the daylight example spans 1.95–4.53 µA, the warm source 9.96–23.15 µA. Hold aim still to isolate the electrical effect. |
| Sender and receiver | Use [A or A(E) walker and BT cartridge](../docs/hardware/peers.md#which-kodenshi-sheet-applies), short to long flashes, opposing clocks up to ±0.87%, direct or filtered reception. Vary original intensity from 3.6 to 28.8 or 32.4 mW/sr by side. For G46 try 16–144 mW/sr and 0.35–0.90 relative response at 940 nm. See [spectral leverage](standard.md#spectral-leverage). |
| Assembly | [Space out the circuit coordinates](qualify/assembly.c) across 2–6 pF in addition to the junction, independent 32–58 kΩ pulls and 1.15–1.89 V falling threshold at 3.3 V. Choose the second board and the player's role independently. |
| Circuit history | In the [game comparisons](qualify/field.c), scale the threshold with a 3.1–3.5 V rail, vary hysteresis by unit from 80–340 mV, vary junction capacitance by ±15% and follow [charge through each switch](node.md). Try a finite carrier tail, curved pulls and an alternative capacitance law. Keep the chosen driver strength, return path and release charge (up to ±30 fC) on that assembly. Vary the crossing by up to ±2 mV **per recharge**. |
| Game history | Give the two participants their own images. Hold their clocks and board parameters through a transfer. Carry each updated game into the next action, with a new lamp phase. Vary an original page program from 1 to 5 ms and a Stick program from 0.8 to 5 ms on the longer trips. |

These are physical and engineering ranges. The proportion of visits
in a sweep tells us about coverage of those coordinates. To estimate
how often a player would see a particular effect we would also need
the population weights. A more useful question here is which change
to one working pair would cost it the connection.

### A weak original walker

The [low-power reference](standard.md#two-ways-to-account-for-loss)
delivers 144 µW/cm² at 5 cm before window and angle losses. Quarter
power here is equivalent to 10 cm with the same sender on axis. Give
the player this extra factor of four even when holding the devices
at 5 cm. Scale **only the other walker's emitter**. Preserve the
calibration, background, unit and aiming error. Use 1.8 and 0.9 mW/sr
for comparison and follow the same pair down to 0.45 and 0.225.

A second experiment moves the power reference to the diode itself.
[Take one complete 136-byte train](qualify/sensitivity.c) and require
every byte at both 144 and 36 µW/cm². Replay the physical starting
state at 24, 18, 12, 9, 6 and 4.5. Here we can separate an optical
loss from a loss of sensitivity, down to the same launch phase, noise
sequence and junction charge.

### Price the answer

The [native game](qualify/play.c) buys every probe, settle, read, RMT
send and decode. At 240 MHz allow 180 clocks per retained bank for
decoding and 800 µs for dispatch, varying dispatch from 0.4 to 1.8 ms
on the trips. Keep the release aligned to a three-cycle bus. Start
with one clock for straight-line work and nine per register operation
(`grid`). Repeat with two clocks per instruction and twice the reader
charge (`heavy`). Also run with synchronous twelve-cycle accesses and
double issue cost (`busy`), posted writes, and constant capacitance.
These alternatives ask different questions. In particular, doubling
issue cost changes how **finely** we can observe a flash even when
we have plenty of time left to answer.

The pair comparison aligns first probes on air. To include preparation,
scheduling and competing work, [boot the packaged image](../sim/README.md)
on the K150. Check the assembly's actual cadence, CPU time per retained
bank, last stop to first release, RMT light, visible game, reports and
durable saves. A long decode after an early page and a late reply to
the last one cost the same CPU time but have different deadlines.

## Reproduce the comparisons

```sh
infrared/run check
infrared/run qualify
infrared/run qualify --full --first 3912873 --jobs 4
infrared/run qualify --full --first 51794253 --jobs 4
infrared/run qualify --full --first 70219487 --jobs 4
infrared/run glare --first 221451 --count 64 --timing grid --noise-mv 2
infrared/run glare --first 221451 --count 64 --timing heavy --noise-mv 2
sim/check-faults
sim/run --firmware dist/firmware/*.swfw
```

Find the CSVs and summary under `build/qualification`. Use `--output`
to keep another run. The three sets share the reference positions.
Use a new `--first` to change assemblies, placements, clocks, data and
other perturbations without teaching the decoder about the study.
