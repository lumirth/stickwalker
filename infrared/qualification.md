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
Give the Stick a trimmed diode. In `field`, align the gap between
the diode and emitter with the other window. In `dome`, point the
diode itself at that window as players do. Both must work wherever
the original pair succeeds in the ordinary comparisons.

When the pair is already aligned, require the first clean attempt.
A walker meeting needs one opening probe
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

## Finding each other

When two people are still aiming, count **one selection of Connect**.
The air can carry several probes before the first full exchange. A
second button press starts another attempt. Count stray reads and
rejected bursts separately. Check both participants, the last handshake
and all subsequent game traffic. [The observer](bench/port.c) locates
that handshake in the sender's bytes, independently of the reader.

Start the partners together, 450 ms early, 710 ms late or 1.5 s late.
For the two middle cases, begin turning 500 or 820 ms after the earlier
start. The [right device](bench/path.c) swings from 65° off its final
aim past the target by 3.25° over 300 ms, then settles over 150 ms.
The fastest part covers about 357°/s. Over a 2 µs flash that's 0.0007°.
Over a 136-byte train it's more than 4°. Recompute the outward and
return paths at each flash, keeping the charge and both games running.

In the [two-board example](../sim/src/cases.rs), the second player
starts 175 ms later. The first Stick's probe at 335.7 ms reaches its
partner. The reply at 338.7 ms misses. The second player's probe at
470.7 ms gets an answer at 486.7 ms, an acknowledgment at 502.7 ms
and a status request at 504.8 ms. Both games keep the visit on reboot.
The first glimpse of a peer tells us surprisingly little about whether
it can hear us. Give [both directions time to open](../docs/protocol.md#the-first-sighting).

For the original control, exact simultaneity brings two watch clocks,
identical game timing and repeated random draws into alignment. A whole
run of collisions under that condition tells us why independent backoff
matters. Human button presses have much more timing variation.

## A room and two instruments

Start at Nintendo's 5 cm. Test half to twice that far, one lens pitch
of lateral error and the [typical half-response angle](standard.md#ordinary-reference-points)
of 15° separately. Match their combinations where the originals
succeed at the reference points. For joint variation keep the distance
range, add up to 5.1 mm lateral and 3.4 mm vertical offset, and turn by
up to 10°. Repeat with the turn in any direction and varied roll.
Vary window transmission from 80 to 100% and the tip projection from
8.6 to 11.9 mm. The difference between the two aim points matters
especially at short range where the angle between the two rays grows
even as the light gets stronger.

| What varies together | How to read the comparison |
| --- | --- |
| Light and current | [Illumination](illumination.md) gives the spectrum and angle calculation. Use 0, 20, 60, 100, 230 and 490 µW/cm² with steady light or 5% modulation at 100 or 120 Hz. The same diode converts the lamp and the flash. At 30–60 nA per µW/cm², 490 supplies 14.7–29.4 µA before ripple. |
| Hand and background | [Move a shadow](qualify/field.c) through a 1,000 lux cone in 0.2–1 s. At 60 nA per µW/cm² the daylight example spans 1.95–4.53 µA, the warm source 9.96–23.15 µA. Hold aim still to isolate the electrical effect. |
| Sender and receiver | Use [A or A(E) walker and BT cartridge](../docs/hardware/peers.md#which-kodenshi-sheet-applies), short to long flashes, opposing clocks up to ±0.87%, direct or filtered reception. Vary original intensity from 3.6 to 28.8 or 32.4 mW/sr by side. For G46 try 16–144 mW/sr and 0.35–0.90 relative response at 940 nm. See [spectral leverage](standard.md#spectral-leverage). |
| Assembly | [Space out the circuit coordinates](qualify/assembly.c) across 2–6 pF in addition to the junction, independent 32–58 kΩ pulls and 1.15–1.89 V falling threshold at 3.3 V. Choose the second board and the player's role independently. |
| Circuit history | In the [game comparisons](qualify/field.c), scale the threshold with a 3.1–3.5 V rail, vary hysteresis by unit from 80–340 mV, vary junction capacitance by ±15% and follow [charge through each switch](node.md). Try a finite carrier tail, curved pulls and an alternative capacitance law. Keep the chosen driver strength, return path and release charge (up to ±30 fC) on that assembly. Vary the crossing by up to ±2 mV **per recharge**. |
| Switching elsewhere on the board | [Give a load its own clock](node.md#a-neighbour-with-its-own-clock). Try periods from 125 µs to 4 ms and durations from 0.25 µs to half the period. Move 50 fC at each edge and shift the reference by 4 mV during the load. Draw the two polarities independently. On 10 pF the first term is 5 mV and lasts until recharge. The reference shift can span many recharges. |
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

### When a dim walker meets a bright lamp

A player can gain more by turning away from a lamp than by moving
closer. Take 64 pairs at 5 cm, each with a quarter-power walker,
starting at 221451 in [`glare`](qualify/field.c). Give the lamp a
mean of 490 µW/cm² and 5% ripple. The amplitude alone is 24.5 µW/cm².
That is comparable to the peak of the received signal. At 120 Hz it
moves at most 1.60 µW/cm² over one character, yet it can pass through
the whole 49 µW/cm² range within a 136-byte packet. The reader can
track a change in background and still lose contrast on a short pulse.

Count a first-attempt meeting where both players get the right result
with clean bytes. Each row changes one thing in `GLARE`. In the last
two columns each ordinary instruction takes two cycles.

| Change | Original pair | Stick, `heavy` | Stick, `busy` |
| --- | ---: | ---: | ---: |
| Start at 5 cm | 60 | 57 | 53 |
| Set `cm` to 4 | 61 | 63 | 62 |
| Center both windows and square the faces | 64 | 64 | 62 |
| Keep the same mean, set `lamp.peak` to zero | 60 | 64 | 64 |
| Keep the ripple, double the walker's intensity to 1.8 mW/sr | 64 | 64 | 64 |

At the starting point `grid` and `posted` both gave 64. Of the 60
original successes, `heavy` lost six and `busy` lost eight. All
unfinished Stick visits kept the local save and the original partner
received no reward. This is a real weakness in the combined dim,
moving-background and slow-instruction case. The cleaner comparison
is the steady lamp. Removing ripple preserves the peak current from
the walker, the mean current from the room and the grip. It buys
back all the misses. Moving closer can also help, though it increases
the angle between the two sight lines.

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

Use the [cycle observer](../sim/README.md#two-views-of-a-conversation)
on `ir_decode`. Divide the time inside the compiled reader by the
number of banks it retained. The second number in each pair is the
largest mean for **one reply**. The last columns measure a longer
interval, from the start of one Stick transmission to the end of
the next, including the peer's turn.

| Compiled game | Ticks/bank, nominal | Ticks/bank, slow | Longest round, nominal | Longest round, slow |
| --- | ---: | ---: | ---: | ---: |
| Weak walker | 207 / 329 | 167 / 234 | 44.82 ms | 48.96 ms |
| Dim against ripple | 100 / 374 | 369 / 594 | 42.76 ms | 59.45 ms |
| Moving shadow | 95 / 170 | 166 / 254 | 42.79 ms | 51.97 ms |

Nominal uses bus phase 1 and nine ticks per access. Slow doubles
issue cost, uses phase 2 and twelve ticks, and stretches flash
service. Changing the machine changes the measurements. It can
even *reduce* decoding work, as it does in the first row. The last
stop bit to first G5 release took at most 48 µs nominal and 60 µs
slow in these three cases. The [trade with an original
EEPROM](turnaround.md) gave as little as 122.45 µs before a reply.
A second independent probe can arrive much sooner. Start both
Sticks together in `simultaneous` to see them collide, back off
and meet.

So use 180 and 360 for economical comparisons, and vary the price.
Set `decode_cycles` in [`prices`](qualify/play.c) to 96 on `grid`
and 600 on `heavy`. From 3912873 take 48 fields, 12 weak strips,
12 visits and two five-action trips each, with 2 mV variation.
Both retained all 93 required first attempts. The longest Stick
turn in the slower set took 54.07 ms from end of listen to start of
send. The largest increase in total time was 11.11 s over a whole
stroll. Charging every reply like the most expensive one is useful
for deadlines. It makes a poor prediction of the time on a player's
screen.

## What changes when a player swaps devices?

Each entry counts a game action in a specified physical and timing
model. One assembly can appear at several powers, in more than one
model and on both sides of the same conversation. Across fourteen
sets on the 0.2.0 receiver, we count the two shared controls
(`match` and `route`) once.

| Clean first attempts | Both | Original only | Stick only | Neither |
| --- | ---: | ---: | ---: | ---: |
| Ordinary comparisons | 26,747 | 0 | 15 | 3 |
| Surrounding comparisons | 3,722 | 456 | 1,645 | 2,913 |

The ordinary comparisons include 9,408 varied placements, 2,688 rotations,
1,344 moving shadows, 3,500 meetings between two Sticks and **337 whole
trips** of five actions each. Repeating 2,688 of the varied placements
with the player aiming at the diode gave 2,688 clean first attempts
on both sides. All three joint misses came from a
0.9 mW/sr walker under `heavy`. They delivered 9.63–11.34 µW/cm²
at G5 and 3.95–8.27 at the original. All 992 clean original visits at
that intensity in the power sweep also worked first try on the Stick.

We used thirteen sets during development. For a fresh test after
packaging, take the first 32 bits of the application SHA-256, reduce
modulo 99,000,000 and add one. Here `0x5b43ef16` starts the fourteenth
set at assembly 46,178,775. All **1,906 new ordinary comparisons**
worked first try on both sides. Outside that range the same set gave
283 both, 35 original only, 101 Stick only and 205 neither.

The surrounding comparisons include lower drive, lower spectral
gain and the outer parts of the distance, angle and power sweeps.
Eighteen Stick substitutions
finished after extra probes or imperfect reads. Another 3,351 did
not finish. We checked retained outcomes throughout. There were no
one-sided saves in these sweeps. To see one, try
[blocking a last reply](../sim/README.md#what-each-case-observes).
A partner can act before its receipt gets lost.

### Where the difference starts

* **Distance.** All 168 pairs agreed and worked at every step from
  2.5 to 12.5 cm. At 13.75 cm three original successes were lost. At
  20 cm the totals were 53 both, 15 original only, 82 Stick only and
  18 neither. Five sweeps contained a hole between successes. Try
  `infrared/run distance --first 70219492 --count 1 --noise-mv 2`. At 13.75–16.25 cm
  only the original works. At 17.5 cm only the Stick works.
* **Bearing.** Both worked throughout −20° to +17.5° in 2.5° steps.
  At +20° the original worked alone in three cases. The asymmetry
  makes sense for [two separated lenses](../docs/hardware/infrared.md).
  Each ray turns a different amount. There were no interior holes on
  this grid.
* **Dimmer walkers.** At 0.45 mW/sr both worked in 704 comparisons,
  the original alone in 122 and the Stick alone in 124. At 0.225
  those numbers were 86, 64 and 342. A more sensitive receiver at
  one placement can still lose to the original at another. Watch
  both directions and [how the pulse lands](design.md#what-a-string-of-ones-can-hide).

Separate the reader from the other player's ability to hear G46.
For each power, `diversity` tests 8,960 assemblies on both `grid`
and `heavy`, with 3,584 of them also on each of three other models.
Of these 28,672 trains at each level, **all** came through at 144
and 36 µW/cm². At 24, 18, 12, 9, 6 and 4.5 the exact counts were
28,637, 28,387, 26,380, 23,309, 17,036 and 11,226. The 35 misses at
24 all came from the two-cycle schedules (20 `heavy` and 15 `busy`).
Saving a cycle in the measurement loop can be worth much more than
saving it after the train.

### How long to hold still

Medians in ms among the 26,747 matched first attempts. Measure from
both players being on air to the last local outcome. The last column
is the median of the **paired differences**. The [sender of FA](../docs/protocol.md)
drives the walker transfer.

| Action | Number | Originals | With Stick | Added time |
| --- | ---: | ---: | ---: | ---: |
| Stick sends FA | 7,980 | 652 | 850 | +180 |
| Stick receives FA | 7,304 | 638 | 838 | +184 |
| Two Sticks | 3,500 | 661 | 837 | +191 |
| Game Card declines registration | 6,278 | 41 | 35 | −6 |
| Pair and start a walk | 337 | 6,899 | 8,187 | +1,146 |
| Meet during a walk | 337 | 772 | 936 | +173 |
| Collect gifts | 337 | 1,495 | 1,682 | +179 |
| Return | 337 | 2,403 | 2,011 | −392 |
| Start another walk | 337 | 3,594 | 2,906 | −644 |

The first request moved by at most 10.39 ms. Most of the difference
comes later. The first walk has 368 page writes. Each additional
millisecond per page adds 0.368 s. The slowest first walk took
16.46 s and still met each individual deadline. On return the
[original EEPROM work](../docs/protocol.md) is a larger part of
the elapsed time. A Stick can finish sooner even while taking
longer to decode.

### How the packaged game spends that time

Follow the same player through [`journey`](../sim/README.md#what-each-case-observes)
on a simulated StickS3. Time each action from the Front press until
the firmware disconnects the G5 input. This includes radio setup and
leaves the completion animation to play afterwards. The Stick runs on
battery through all five actions.

| Action | 0.2.0 package | Slow CPU, bus and flash | Flash operations |
| --- | ---: | ---: | ---: |
| First walk | 9,091 ms | 13,375 ms | 783 |
| Meet | 601 ms | 824 ms | 39 |
| Collect gifts | 1,741 ms | 1,799 ms | 4 |
| Return | 2,040 ms | 2,116 ms | 7 |
| Next walk | 3,102 ms | 3,751 ms | 102 |

The first walk accounts for 783 of the 935 flash operations. A slow
machine adds over four seconds there and less than a tenth of a second
on collection or return. Yet the longest first-walk round takes only
57.70 ms on the slow machine, within the Game Card's 100 ms wait.

Which of those writes can a player afford to interrupt? Reading the
image after every operation gives the previous game until the last
write of each action, then the complete new game. Only then does the
Stick transmit the receipt. A player who loses power during page 367
still has the previous save. Power loss during the receipt leaves
the **new** save intact. The [other device’s outcome](../docs/protocol.md#what-a-timeout-can-tell-us)
depends on how much of that receipt got through.

## Reproduce the comparisons

Start with `infrared/run check` and `infrared/run qualify`. To
repeat the table from the repository root, use a fresh output
directory for each set and score them together.

```sh
set -e
runs=build/qualification/0.2.0
for first in 3912873 51794253 70219487 13508198 82493406 60903732 9274081 \
             82692134 85880171 86008968 46348174 46613372 90611577 46178775
do
    infrared/run qualify --full --first "$first" --output "$runs/$first"
done
infrared/run review "$runs"/*
```

`review` requires matching binary digests across the sets, verifies
each command and CSV, scores the outcomes again and prints the
timings, one-sided saves and interior gaps. The last three columns
count Stick attempts that finished with extra probes or imperfect
reads, attempts that never finished, and any save on just one side.
That last count can overlap the others. Vary `--first` for another
set. To finish an interrupted set, add `--resume` to `qualify`. Physical
observations are reused only where the inputs and results still match.

For the bright lamp, the compiled costs and the deliberate errors,
use the [firmware build environment](../docs/building.md) and run

```sh
for cost in grid heavy busy posted
do
    infrared/run glare --first 221451 --count 64 --timing "$cost" --noise-mv 2
done
sim/run --time ir_decode --apb-phase 1 --output build/nominal weak contrast shade
sim/run --time ir_decode --mmio 12 --apb-phase 2 --double-cost --slow-flash \
    --output build/slow weak contrast shade bright lead journey twins simultaneous
sim/check-faults
sim/run --firmware dist/firmware/*.swfw
```
