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

The [plan](qualify/plan.py) chooses the cases. The [runner](qualify/campaign.py)
starts each one on a fresh pair and saves its observations. The
[scoring rules](qualify/assess.py) work from those observations alone.
An assembly number picks a repeatable combination of parts and starting
conditions, so we can change a clock assumption without accidentally
changing the player’s aim.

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

In [`approach`](../sim/src/cases/walkers.rs) the second player starts
175 ms after the first. Follow the starts of the transmissions on
the two boards. These are times in milliseconds from the first press
in one simulated exchange.

| Time | First player | Second player |
| ---: | --- | --- |
| 87.8 | Searches | |
| 225.0 | | Starts turning toward the first player |
| 230.8 | Searches | |
| 262.8 | | Searches |
| 361.8 | Searches | Hears the probe |
| 377.8 | | Answers with FA |
| 395.8 | Acknowledges with F8 | |
| 397.8 | | Requests status |

Both finish by 933 ms and keep the visit on reboot. The second
player sent just **one** probe. Counting probes would tell us very
little about how long each had been searching. Check that both
emitted while the windows still faced away, then compare [the two
reports](../sim/src/optical/traffic.rs) from the probe that opened
the conversation through the last receipt.

Give both players the same start time, circuit and light in
[`simultaneous`](../sim/src/cases/walkers.rs). Their first probes
overlap at 87.8 ms. In this run the first clear probe at 221.8 ms
gets an answer at 237.5 ms. Both finish by 790 ms. The next pair
could draw the same wait twice. Count overlapping transmissions
directly on the [two RMT timelines](../sim/src/optical/peers.rs), then
require every byte and packet boundary from the first clear probe.

Across [both comparison sets](#reproduce-the-comparisons), each row
combines 48 meetings between two Sticks and 48 substitutions with
an original partner. The last column times the first command from the
later start, including the wait for the devices to face each other.

| Start and movement | Original pair | With Stick | First command with Stick |
| --- | ---: | ---: | ---: |
| Together and aligned | 14/96 | 96/96 | 13–280 ms |
| Partner 450 ms early, turn at 500 ms | 92/96 | 96/96 | 175–433 ms |
| Partner 710 ms late, turn at 820 ms | 23/96 | 96/96 | 245–522 ms |
| Partner 1.5 s late, aligned | 96/96 | 96/96 | 19–157 ms |

Exact simultaneity can lock two original walkers into a sequence of
collisions. With a late turn, the first unit to see light can already
have spent several quiet intervals waiting. These timings deliberately
expose those effects. The Stick keeps listening during the random pause
and gives a partial handshake time to develop. In the two moving rows
we saw 23 extra or differing reads and three rejected triggers during
discovery. All 192 went on to complete the exchange in that search.

The opposite case is a player searching alone. In [`silent`](../sim/README.md#what-each-case-observes)
a load switches every millisecond. The packaged game completes all 20
waits in 2.503 s and reports no response. The same Stick opens Connect
again under brighter light with a cartridge in range. The cartridge
receives the status on the first exchange and declines registration.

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

Consider two pairs at 5 cm in [`weak`](qualify/field.c). Both original
pairs complete a visit. Both players would describe roughly the same
grip, yet the Stick has a very different job in each.

| Assembly | Walker | Angle | Window | Flash at G5 | Background at G5 |
| --- | ---: | ---: | ---: | ---: | ---: |
| 2100450 | 1.8 mW/sr | 8.65° | 84% | 19.53 µW/cm² | 20 ± 1 µW/cm² |
| 2100426 | 0.9 mW/sr | 9.52° | 80% | 13.92 µW/cm² | 490 ± 24.5 µW/cm² |

The first diode supplies just 30.3 nA per µW/cm². Its flash adds
0.59 µA. With the background supplying 0.61 µA we have almost twice
the current in the light. Every nanosecond spent discharging through
the final pull reduces that advantage. [Move some of that discharge
earlier](design.md#finding-a-fraction-of-a-read) and let the diode work while the pin floats.

The second diode supplies 56.8 nA per µW/cm². Its **stronger** signal
of 0.79 µA adds just 2.8% to the background current. Here the ambient
light does the discharging. The 100 Hz lamp moves by at most
1.34 µW/cm² in one character, yet it can traverse the full 49 µW/cm²
swing inside a 136-byte train. The reader has to keep the crossing
in view and still distinguish a short flash split across recharge.

Repeat each visit 20 times, changing the start offset, lamp phase
and noise sequence. Count completed visits in one selection.
The columns change the [cost of running the sampler](#how-much-time-does-decoding-take).
`grid` and `posted` issue one instruction per cycle. `posted` lets
the CPU continue before a register write finishes. `heavy` and
`busy` double the instruction cost. `busy` also slows register access.

| Change | `grid` | `posted` | `heavy` | `busy` |
| --- | ---: | ---: | ---: | ---: |
| 2100450 at 1.8 mW/sr | 20 | 20 | 20 | 20 |
| 2100426 at 1.8 mW/sr | 20 | 20 | 20 | 20 |
| 2100426 at 0.9 mW/sr | 20 | 20 | 0 | 0 |
| Same 0.9 mW/sr walker at 4 cm | 20 | 20 | 0 | 0 |
| Same 0.9 mW/sr walker at 5 cm with steady light at the same mean | 20 | 20 | 20 | 20 |

Look at the second pair. At half power an early flash can drive
two counts to zero and a later one can [bottom out at one](inference.md#a-bright-flash-can-look-shallow).
Using the dip on the adjacent measurement keeps all 80 visits.

At quarter power a fresh button press changes the timing but leaves
the same poor contrast. On the two slower schedules moving closer
alone still loses. Removing the ripple buys back every visit without
adding one photon to the signal. **Turn away from the lamp** is useful
advice even when the diode can handle all the background current.

Try this on a pair of your own. The [repeat experiment](qualify/field.c)
makes twenty groups of four visits. Within a group it keeps the same
start time, lamp phase and noise sequence. The first two rows differ
only in the other walker's output. The next two each change one thing
about the quarter-power visit. Look at `accepted` for the Stick and
`original` for the same visit with two originals.

```sh
infrared/run revisit --first 2100426 --timing heavy
```

A different assembly can tell a different story. At 2100450 the
originals themselves miss every quarter-power visit. For this pair
the half-power comparison tells us much more about the Stick.

### Where does sampling speed matter?

Take 32 placements starting at 2100421, including both examples
above. Repeat each at half and quarter reference power. The originals
connect cleanly at 62 of those 64 points. For a second comparison
(`glare`), put 64 quarter-power walkers under a 490 µW/cm² lamp
with 5% ripple. The originals connect cleanly in 60 cases. Count
only the comparisons where the originals succeed on the first attempt.

| Walker at 5 cm | `grid` | `posted` | `heavy` | `busy` |
| --- | ---: | ---: | ---: | ---: |
| Half power, varied lighting | 32/32 | 32/32 | 32/32 | 32/32 |
| Quarter power, varied lighting | 30/30 | 30/30 | 28/30 | 28/30 |
| Quarter power, bright flickering light | 60/60 | 60/60 | 54/60 | 53/60 |

In the middle row one `busy` visit still finished on a later probe.
The other misses lost the visit. Neither player committed alone.
The effect also appears outside these sets. In `weak` 38817392 under
`heavy`, a 25.94 µW/cm² flash against the rippling 490 µW/cm² lamp
loses a turn. The same visit at 51.87 µW/cm² works. A good reason
to spend cycles taking closely spaced readings is that the decoder
can only work with the contrast that survives sampling.

### How much time does decoding take?

The [native game](qualify/play.c) pays for every probe, settle, read,
RMT send and decode. At 240 MHz allow 180 clocks per retained bank
for decoding and 800 µs for dispatch, varying dispatch from 0.4 to
1.8 ms on the trips. Align the release to the three-cycle bus. Start
with one clock for straight-line work and nine per register operation
(`grid`). Repeat with two clocks per instruction and twice the reader
cost (`heavy`). Also try synchronous twelve-cycle accesses at double
instruction cost (`busy`) and posted writes at single cost (`posted`).
[Changing the schedule](qualify/sampler.c) changes how **finely** we
can observe a flash even when we have plenty of time left to answer.

The pair comparison aligns first probes on air. To include preparation,
scheduling and competing work, [boot the package](../sim/README.md)
on the K150. Observe the assembly's cadence, CPU time per retained
bank, last stop to first release, RMT light, visible game, reports and
durable saves. A long decode after an early page and a late reply to
the last one cost the same CPU time but have different deadlines.

Use the [cycle observer](../sim/README.md#reading-the-clocks)
on `ir_decode`. Divide the time inside the compiled reader by the
number of banks it retained. The second number in each pair is the
largest mean for **one reply**. A round spans one Stick transmission
through the end of the next, including the peer's turn.

| Compiled game | Ticks/bank, nominal | Ticks/bank, slow | Longest round, nominal | Longest round, slow |
| --- | ---: | ---: | ---: | ---: |
| Weak walker | 297 / 792 | 167 / 270 | 47.82 ms | 50.13 ms |
| Dim against ripple | 143 / 359 | 352 / 557 | 41.49 ms | 60.46 ms |
| Moving shadow | 98 / 115 | 163 / 181 | 42.80 ms | 50.92 ms |

Nominal uses nine ticks per register access. Slow doubles instruction
cost, uses bus phase 2 and twelve ticks, and stretches flash service.
Both runs use the same development build of 0.3.0. Last stop to first
G5 release took at most 50 µs nominal and 57 µs slow here. The [trade with an original
EEPROM](peers.md#how-long-do-we-have) gave as little as 122.45 µs before a reply.

The weak walker costs **fewer** ticks per bank on the slower machine.
The two schedules place different reads on the same pulse. If the
result is easier to interpret, the reader can finish in fewer
instructions. Use 180 and 360 cycles per bank to estimate decoding
time across thousands of visits. Check deadlines on the compiled
game, where a single difficult reply can cost much more.

## What changes when a player swaps devices?

Use the two [full comparison sets](#reproduce-the-comparisons) on
the 0.3.0 receiver. Count one game action at one power and timing.
One assembly can appear several times. Count the shared `match` and
`route` controls once. Keep the [moving starts](#finding-each-other)
and the [targeted dim pairs](#when-a-dim-walker-meets-a-bright-lamp)
separate so a probe during aiming has its proper meaning and the
difficult cases remain visible.

| Clean first attempts | Both | Original only | Stick only | Neither |
| --- | ---: | ---: | ---: | ---: |
| Ordinary comparisons | 4,403 | 0 | 2 | 0 |
| Surrounding comparisons | 494 | 69 | 227 | 458 |

The ordinary comparisons include 1,728 field placements, 384 turns
in arbitrary directions, 192 moving shadows, 628 visits between two
Sticks and **49 trips** of five actions each. Aiming at the diode in
`dome` gave 384 clean visits or refusals. Both Stick-only outcomes
came from a 0.9 mW/sr walker. All 286 first-attempt original visits at
half and quarter power in these sets also worked first try with a Stick.

The surrounding comparisons include lower drive, lower spectral
gain and the outer parts of the distance, angle and power sweeps.
Of 1,248 substitutions, 721 completed cleanly and 527 stopped. No
visit in either set left a one-sided save. To see one, [block the last
reply](../sim/README.md#what-each-case-observes). A partner can act
before its receipt gets lost.

### Where the difference starts

* **Distance.** Both worked on all 24 pairs at each step from 2.5
  through 16.25 cm. At 17.5 cm one pair lost both links. At 20 cm
  the totals were eight both, two original only, twelve Stick only
  and two neither. A separate example, `distance` 38817358, puts a
  29.45 µW/cm² signal on G5 at 10 cm. The [unequal split](inference.md#a-bright-flash-can-look-shallow)
  matters here. The Stick works through 16.25 cm and the original
  through 17.5 cm.
* **Bearing.** Both worked from −20° to +20° in 2.5° steps at 5 cm.
  At +25°, four pairs work only with originals and nine only with a
  Stick. Neither these bearing sweeps nor the distance sweeps had
  a hole between Stick successes.
* **Seating.** At close range a long lead can leave the receiver in
  full light while the diode shades the transmitter. In an extra 192
  placements starting at 64488930, one `dome` and one `tilt` visit
  missed. [Seating the diode](../docs/hardware/infrared.md#aiming-by-hand)
  restored the return path in both. The seated runs gave 384/384.
* **Dimmer walkers.** At 0.45 mW/sr, both worked in 103 comparisons,
  the original alone in 17 and the Stick alone in 17. At 0.225 those
  counts were seven, thirteen and forty. Counting only total successes
  would hide the places where the original has the advantage.

Separate the reader from the other player's ability to hear G46.
At each power `diversity` tests 1,280 assemblies on both `grid`
and `heavy`, with 512 also on each of three other models. Of 4,096
trains at each level, **all** came through at 144 and 36 µW/cm².
At 24, 18, 12, 9, 6 and 4.5 the exact counts were 4,090, 4,042,
3,704, 3,093, 1,815 and 886. The six misses at 24 split evenly between
`heavy` and `busy`.

### How long to hold still

Medians in ms among the 4,403 matched first attempts. Measure from
both players being on air to the last local outcome. The last column
is the median of the **paired differences**. The [sender of FA](../docs/protocol.md)
drives the walker transfer.

| Action | Number | Originals | With Stick | Added time |
| --- | ---: | ---: | ---: | ---: |
| Stick sends FA | 1,135 | 636 | 840 | +181 |
| Stick receives FA | 1,284 | 643 | 853 | +184 |
| Two Sticks | 628 | 648 | 846 | +198 |
| Game Card declines registration | 1,111 | 41 | 35 | −6 |
| Pair and start a walk | 49 | 6,899 | 8,774 | +1,492 |
| Meet during a walk | 49 | 772 | 931 | +171 |
| Collect gifts | 49 | 1,495 | 1,674 | +178 |
| Return | 49 | 2,403 | 2,002 | −380 |
| Start another walk | 49 | 3,594 | 3,025 | −566 |

The first request moved by at most 10.01 ms. Most of the difference
comes later. The first walk has 368 page writes. Each additional
millisecond per page adds 0.368 s. The slowest first walk took
15.85 s and still met each individual deadline. On return the
[original EEPROM work](../docs/protocol.md) is a larger part of
the elapsed time. A Stick can finish sooner even while taking
longer to decode.

### How the packaged game spends that time

Follow the same player through [`journey`](../sim/README.md#what-each-case-observes)
on a simulated StickS3. Time each action from the Front press until
the firmware disconnects the G5 input. This includes radio setup and
leaves the completion animation to play afterwards. The Stick runs on
battery through all five actions.

| Action | 0.3.0 development build | Longest round | Flash operations |
| --- | ---: | ---: | ---: |
| First walk | 9,387 ms | 33.70 ms | 783 |
| Meet | 622 ms | 37.67 ms | 39 |
| Collect gifts | 1,751 ms | 40.81 ms | 4 |
| Return | 2,046 ms | 41.51 ms | 7 |
| Next walk | 3,180 ms | 40.64 ms | 102 |

The first walk accounts for 783 of the 935 flash operations. The Stick
receives 49,994 bytes on that walk. The compiled reader takes 1.50 s
over 373 calls. Even the longest round, including both transmissions
and the peer's answer, fits comfortably inside the card's 100 ms wait.

Which of those writes can a player afford to interrupt? Reading the
image after every operation gives the previous game until the last
write of each action, then the complete new game. Only then does the
Stick transmit the receipt. A player who loses power during page 367
still has the previous save. Power loss during the receipt leaves
the **new** save intact. The [other device’s outcome](../docs/protocol.md#what-a-timeout-can-tell-us)
depends on how much of that receipt got through.

## Reproduce the comparisons

Start with `infrared/run check` and `infrared/run qualify`. To repeat
the tables from the repository root, run these two sets together.
Both include cases used to improve the design. Keep the coordinates
fixed to see the effect of a change. Vary `--first` to sample new pairs.

```sh
set -e
runs=build/qualification/0.3.0
for first in 3912873 82375246
do
    infrared/run qualify --full --first "$first" --output "$runs/$first"
done
infrared/run review "$runs/3912873" "$runs/82375246"
```

`review` requires matching binary digests across the sets, verifies
each command and CSV, scores the outcomes again and prints timings,
one-sided saves and interior gaps. The last three columns count Stick
attempts that finished with extra probes or imperfect reads, attempts
that never finished, and any save on just one side. That last count
can overlap the others. To finish an interrupted set, add `--resume`
to `qualify`. Observations are reused only where the inputs and results
still match.

Run the targeted comparisons separately. Each command writes a CSV,
including points beyond the comparison range. In `weak`, select
`original == 1`, `original_extra == 0` and `source_mw_sr >= 0.9`
before [judging the first attempt](qualify/assess.py).

```sh
for cost in grid posted heavy busy
do
    infrared/run weak --first 2100421 --count 32 --timing "$cost" --noise-mv 2
    infrared/run glare --first 221451 --count 64 --timing "$cost" --noise-mv 2
done
for aim in dome tilt
do
    infrared/run "$aim" --first 64488930 --count 192 --timing grid --noise-mv 2
    infrared/run "$aim" --first 64488930 --count 192 --timing grid --noise-mv 2 --tip-mm 8.6
done
infrared/run distance --first 38817358 --count 1 --timing grid --noise-mv 2
infrared/run weak --first 38817392 --count 1 --timing heavy --noise-mv 2
```

For timings, keep the ELF from the [firmware build](../docs/building.md)
beside its build outputs or give `sim/run` its path with `--elf`.
Set `package` to the resulting file. `--time` checks that the application in
the package names that exact ELF. The last command builds separate,
deliberately broken images. The observer must catch single-dip
triggering, backlight switching, missing brightness compensation,
a short optical pulse and incorrect GPIO routing.

```sh
package=dist/firmware/stickwalker-0.3.0.swfw
sim/run --firmware "$package" --time ir_decode --output build/nominal
sim/run --firmware "$package" --time ir_decode --mmio 12 --apb-phase 2 \
    --double-cost --slow-flash --output build/slow weak contrast shade
python3 tools/replay.py build/nominal/*/*.swir build/slow/*/*.swir
sim/check-faults isolated switching glare pulse matrix
```
