# Learning when a flash must be visible

I'd take a single pull and a short, repeatable exposure into the first
bounded G5 experiment. Give the receiver several chances to see one
flash. Once a flash changes two adjacent readings, the reader can learn
something about **all the quiet readings in the same byte**, including
ones it took earlier. A reset can help us interpret silence.

The [desktop reader](joint.c) receives a stream of local times, crossing
counts and explicit gaps. It knows when the Stick transmits. It gets no
sender clock, byte boundary, signal strength, packet length or expected
data. It assumes 8N1, identical flashes, a stable electrical response
and a calibrated quiet count. The first two examples below show what
happens when those assumptions fail.

## Two records the reader cannot distinguish

Run `python3 tests/receiver.py --joint`. The [experiment](../tests/receiver/joint.c)
compares every available count at a 201-cycle cadence on circuit A.

- Send FF with a 9 µW/cm² start. Send FE at the same time with the same
  start and a 2.25 µW/cm² first data flash. The extra flash leaves every
  count unchanged. This is a constructed change in light within one byte.
- Keep every flash at 9 µW/cm². Start FE one bit earlier, inside the
  local mute. Its first data flash now coincides with the start of FF.
  The records agree again, even with completely repeatable flashes.

Both pairs deliver FF. More search on those records alone cannot separate
the inputs. The first example asks how much a real pulse can vary. The
second asks when the Stick can actually start listening. A checksum or
a plausible command does not establish either condition.

## What the reader learns

Use 240 MHz cycles throughout. Let G be the interval between groups of
ten dedicated reads and q the quiet count. The [circuit](../tests/receiver/pad.c)
recharges fully, releases G5, floats, enables one pull-down and begins
reading at G−52. It moves the pull onset until quiet gives an uncensored
count, aiming for nine. At G = 201 it takes the maximum over seven
groups at each setting using the [quiet bound](phase.md#learning-quiet-while-receiving).
The separate compiled experiment below relaxes ideal recharge.

Assume each depth below q has one [interval of offsets](phase.md) within
±600 cycles of a flash center. Adjacent affected readings must share a
flash since even the shortest bit minus 1200 cycles exceeds G for
180 ≤ G ≤ 600. A run of m such readings spans (m−1)G. Every identical
flash must therefore affect at least m−1 consecutive readings at any
arrival phase. A shorter run of missing readings cannot hide it.

Allowing ±e counts of error on each observation, a measured drop of at
least 3e+1 forces a true drop of at least 2e+1. At a repeat it still
measures at least e+1. Use that stronger threshold for the run and the
weaker one to detect activity. This assumes q itself is known.

On cold entry wait for a quiet interval longer than the data window.
After local transmission assume the reply starts after listening and
calibration resume in full. A first drop opens a window with enough
preceding readings to place the start in the first bit period. Keep
reading for eight slow bits plus 1200 cycles, rounded up to a whole
group. At G = 201 that's 91 more groups or 76.21 µs. It covers the last
data pulse and ends before the earliest next start. It does not check
the full stop interval.

At the deadline the [search](phase.c) considers continuous bit periods
within ±1.8% of nominal, all compatible offsets and nested response
intervals for this character. Keep both values of each bit where possible.
With demonstrated coverage every flash must have a recorded drop.
Otherwise let the search test whether a flash fits inside missing data.
Decline a byte with inconsistent observations, unresolved bits or no
evidence of coverage. Only the longest qualifying run carries across
accepted bytes. Forget it on a refusal, transmission, loss of timing,
a gap while seeking a start or over eleven slow bits of quiet. Carrying
this evidence assumes stability across the train. The search does not
fit a common response curve across characters.

## How much decoding does that leave?

On intact noiseless records, each run below quiet represents one flash.
The first affected reading dates a common threshold crossing to within
one G. Subtract the index of the first run. The difference has less
than G cycles of rounding error, and the clock can add at most 300
cycles over eight bits. Even 600 + 300 is less than half a nominal bit
(1041.67 cycles). Round to the nearest slot and clear that bit.

The reader checks this reduction against every accepted intact,
zero-error frame. **Extracting the value is cheap. Deciding whether to
trust the record still matters.** Two three-reading runs can put their
deepest drops at opposite ends. The test supplies an example where the
run positions spell FE but no allowed clock fits the magnitudes. Keep
the counts and timestamps while engineering the port.

## How much margin is there?

The [electrical margin experiment](headroom.md) moves the read window
using the quiet transitions and bounds how much a repeat can change.
The comparisons below keep the read window fixed relative to the next
release.

The burst sends 136 bytes, byte i equal to 97i modulo 256, using
the A(E) emitter shape. Compare the two [circuits](discovery.md) under
fixed light. A uses 2 pF extra load, 45 kΩ, 1.65 V and 0.055 µA per
µW/cm². B uses 4 pF, 37 kΩ, 1.4 V, 0.045 and 0.3 µA background.
Count correct / wrong / unmatched deliveries within 20 µs of byte end.

| Reader at 9 µW/cm² | A | B |
| --- | --- | --- |
| Earlier online reader, 600 cycles | 31 / 26 / 38 | 1 / 55 / 35 |
| Desktop search, 600 cycles | 136 / 0 / 0 | 0 / 0 / 0 |
| Desktop search, 201 cycles | 136 / 0 / 0 | 136 / 0 / 0 |

At 4.5 µW/cm² and 201 cycles, both deliver all 136. Forgetting coverage
after every byte leaves only 34 on A. Just seven decisions needed the
earlier evidence, but losing framing costs much more. Allowing one count
of uncertainty on the unchanged records yields no deliveries at 9 or 18
and all 136 at 36, 72 and 144 on both circuits. At 36 with zero allowance
all 4,608 bytes match across the complete alphabet, A(E), A and BT pulse
shapes, both circuits and three bit periods (nominal and ±1.7%).

Now move the input threshold ±16 mV in 1 mV steps and recalibrate
each time. Slide a lone start through 32 evenly spaced phases. Entries
count threshold settings out of 33 with at least one / at least two
affected readings at **every tested phase**, at 201 cycles.

| µW/cm² | A | B |
| --- | --- | --- |
| 4.5 | 19 / 12 | 15 / 9 |
| 9 | 33 / 20 | 29 / 15 |
| 18 | 33 / 33 | 33 / 31 |
| 36 | 33 / 33 | 33 / 33 |

These are nearby circuit choices, with no population weights. A quiet
count hides the fraction of a cycle to the next transition. Shortening
G to 180 gives B more settings with a split at every phase at 9 (19),
but fewer with any response at every phase (27). Keep 201 as a working
point. It repeats at the same 80 MHz bus phase under uniform execution
and leaves room for packing. The choice remains sensitive to loading,
pull timing, background and the criterion used.

## Through the game and through the compiled loop

Run `python3 tests/peers.py --joint` on the [ordinary comparisons](standard.md#substituting-the-stick).
Use the same paths, 60 µs mute and 10 µs service assumption. For
Stick light scale B's sensitivity by the same 0.045/0.055 ratio from
A's 0.060. The observer checks both endpoints and matches deliveries
independently of the reader.

| Stick substitution | First attempt | G5 decisions | Extra probes |
| --- | ---: | ---: | ---: |
| Left A | 13/13 | 21,073 | 0 |
| Right A | 12/13 | 19,855 | 38 |
| Both A | 13/13 | 42,562 | 0 |
| Left B, right A | 13/13 | 42,562 | 0 |
| Left A, right B | 13/13 | 42,562 | 0 |
| A opposite HGSS | 12/12 | 288 | 0 |

Across these rows 168,902 G5 decisions produced no wrong or unmatched
bytes and no refusals. HGSS covers discovery and the registration refusal.
At 5 cm, quarter transmission and 15° right yaw the right Stick delivers
about 4.4 µW/cm² to the original walker. Doubling only the outgoing
light still fails. Tripling it completes the trade. Two Sticks already
complete at the original level. This isolates direction in this model.
Actual output and spectral response remain open.

Run the [standalone G5 example](../sim/README.md#standalone-g5-experiment).
The [packed LX7 loop](g5.md#keeping-the-bits) stores one word per group.
At nine cycles per MMIO access the 201-cycle loop can shift 0–114 NOPs
across the pull write. The host calibrates on separate quiet runs.
With finite drive and the independent voltage solver, all seven bursts
deliver 136 correct bytes each. They cover four A(E) powers from 4.5
to 144, BT at both period offsets at 36 and the alternative circuit
in scene 4 at 36. That last case needs 68 delay slots versus 36 for
the default circuit. A fixed 63-slot ceiling would discard it.

The LX7 runs acquisition only. The host search has no execution cost
in the peer model. The next useful comparison is what timing, magnitude
and evidence of missed observations survive a bounded producer and
consumer while the rest of the board is running.
