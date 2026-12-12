# What should Connect feel like?

Face the devices, hold them still and connect on the first attempt.
A player should have room to move closer or farther and aim imperfectly.
Use [Nintendo's guidance](../docs/hardware/infrared.md#operating-conditions)
as the starting point. The original pairs below set our comparison before
we choose a Stick receiver.

Run `python3 tests/peers.py` for the ordinary cases and recovery checks.
Run `python3 tests/peers.py --standard > /tmp/peers.csv` for the full
[experiment](../tests/peers/standard.c). Each row runs two independent
endpoints through light. No Stick code or receiver score selects a row.
These are deterministic comparisons. Counting rows gives no estimate
of how frequently players encounter a condition.

Use `python3 tests/peers.py --turns` to examine [when each endpoint
can hear back](turnaround.md#how-long-do-we-have) during selected
successful exchanges.

## What to require

| Conditions | How to judge the Stick |
| --- | --- |
| Ordinary use | Match both outcomes on every reference placement with no extra probes, player actions or tighter aiming. Meet the other endpoint's deadlines. Report changes in time to first request and completion separately. |
| Marginal operation | Sweep past the ordinary points. Locate the first added retry, missed reply or lost outcome in each direction. Keep every interval where the originals succeed and the substitution fails visible. Where plausible models disagree, report the dependence and investigate losses before claiming parity. |
| Exploratory extremes | Use extreme power, long distances, strong background and forced timing limits to find causes. A failure here alone sets no release requirement. |

**Integrity applies in all three.** Check what each side accepted and
stored, including after a lost reply or retry. Never count incorrect
acceptance, a duplicate gift or a one-sided commit as a successful
exchange. Record which failures [the original protocol permits](../docs/protocol.md)
and whether the port introduces any new ones. A clean refusal or timeout
is preferable to accepting the wrong data.

Replace either walker in turn, then both with independently varied Sticks.
In the HGSS comparison replace only the walker. Keep the player positions,
start times, environment and unchanged peer fixed. Recompute both paths
from the actual emitter and receiver positions, windows, spectra and
orientations. In particular, the [940 nm return path](README.md#what-g46-must-deliver)
needs its own gain. A successful Stick pair cannot answer that question
for a cartridge. Compare like hypotheses on the same row. An adverse
recovery assumption cannot erase a working comparison under another one.

## Ordinary reference points

Use the [A(E) walker and BT cartridge](../docs/hardware/peers.md#which-kodenshi-sheet-applies)
at typical pulse widths and 60 µs hard recovery. Begin with settled
receivers, 115200 baud and unobstructed, parallel axes. The left walker
starts first. The second walker starts 1 ms later. The DS worker polls
every 4 ms, closes a range after 1 ms of silence and leaves 100 µs
between writes. SPI, processing and EEPROM operations cost zero here.
See [peer timing](peers.md) for alternative costs and controller behavior.

Each bullet changes the 5 cm reference separately. The CSV marks these
rows `ordinary`.

- Test 2.5, 5, 7.5 and 10 cm on axis. Half to twice the suggested spacing
  samples a sixteenfold range of incident power while keeping margin in
  the reference model. The range is a design choice. The actual limits are unknown.
- At 5 cm pass a quarter of the light in each direction. Try aligned,
  offset by one 5.1 mm lens pitch, or with the right unit turned 15°
  (the typical half-response angle). Quarter transmission costs the same
  power as doubling distance. Actual window loss is unknown.
- Switch from direct detection to the [example filter](peers.md#how-does-background-light-enter).
  Try darkness and a 0–0.3 µW/cm² square wave at either 20 or 200 kHz
  at each port. These are reproducible modulation probes. Translating a
  room's light to either port requires spectrum and direction.
- Offset the serial clocks by opposing ±0.87% in both orders. Keep watch
  rates fixed. Also try a 50 ms start difference for the walkers.

| Pair | First status request | Last walker finishes | Expected result |
| --- | ---: | ---: | --- |
| Two walkers, 13 cases | 1.869–1.910 ms | 291.206–291.583 ms | Matching session, both peer records, icons, history and gifts checked |
| Walker and HGSS, 12 cases | 8.000 ms | 20.813–20.844 ms | All 104 status bytes correct, already registered, walker reports rejection, no gift |

All 25 finish with zero extra probes and zero serial errors. These times
describe the model. The DS experiment ends at a registration refusal.
It leaves successful console transfers and durable DS saves open.

Times start when both endpoints are present. `request_us` marks the
first `0x10` or `0x20` command, or −1 if absent. `elapsed_us` ends at
the last walker result or the 3 s observation limit. `reprobes` counts
all probes beyond one per walker. Inspect both `ok` and `done` columns.
The cartridge may still be listening after the walker quits. Each TX
column gives the peak at the opposite receiver. Positive drift speeds
the right serial clock and slows the left one.

## What changes the answer?

**Turnaround.** With the same 5 cm placement, hard muting either walker
for 150 or 200 µs breaks the trade. Only the cartridge's mute breaks
the HGSS exchange. A long walker mute alone leaves that exchange intact.
The worker gives the walker time that the walker doesn't give the cartridge.

Try a direct detector whose threshold falls linearly from $M H$ to its
settled value $H$ over 200 µs after the stop bit. At $M=16$ both pairs
finish at full transmission and fail at quarter transmission. At $M=4$
both finish even at quarter transmission. These are competing recovery
curves. The sheets give no such curve. Even with complete 200 µs muting,
charging 61.04 µs of preparation per walker packet still fails while
91.55 µs works for both. This tests omitted execution cost. It supplies
no basis for adding a fixed delay to firmware.

**Discovery.** At a 100 µs stagger, walker IDs 1 and 2 take 26 extra
probes and 1.939 s. Changing the second ID to 22 gives one extra probe
and 389 ms. At 0, 50, 145 and 100000 µs both choices fail. At 150,
160 and 200 µs both finish on the first attempt. Explore start phase
and retry jitter together before attributing missed probes to optics.

**Placement.** Start with the [conditional low-power values](peers.md#which-input-levels-constrain-the-answer)
of 3.6 mW/sr on axis and 9 µW/cm² direct threshold. This gives 144 µW/cm²
at 5 cm. Multiply inverse-square power by transmission and two angular
responses $\cos^n θ$, choosing $n$ to give half response at 15°.
The receive lobe already includes projection. Extending these curves
beyond the quoted angles or to very close range is speculative.

- Both pairs reach 20 cm and miss at 21 cm. Quarter
  transmission gives 10 and 12.5 cm respectively. Nine times the output
  gives 60 and 61 cm. The square-root scaling follows from assumed
  intensity and threshold. Vendor distance figures do not validate it.
- At 5 cm and quarter transmission, turning one unit 20° leaves
  10.38 µW/cm² and works. At 25° it leaves 5.04 and fails. At 1 cm
  with a 5.1 mm offset, quarter transmission gives 7.02 and fails.
  Widening only the TX half-angle to 30° gives 40.57 and works.

**Unit variation.** At 5 cm reducing either output to 1/20 of reference leaves
7.2 µW/cm² and breaks the exchange. Lowering just the opposite decision
to 6.75 restores it. Both pairs tolerate the short and long pulse
experiments at full transmission. These combine the sheet width limits
and maximum edge times (`width_limit` −1 and +1). Their joint occurrence
and the actual spread of drive and sensitivity are unknown.

**Battery.** The early 6002A sheet p. 1 suggests 20 Ω at 2.7 V and
30 Ω at 3.3 V. Assuming equal current implies 60 mA and a fixed 1.5 V
drop. As a counterfactual, hold resistance fixed and scale only the
left walker's output with current. At 3.0, 2.7 and 2.4 V the factors
are 1, 0.8 and 0.6. With quarter transmission all work at 5 cm, only
the first two at 8.5 cm. Constant output would leave all three working.
The A(E) has a separate LED supply. Neither its actual drive nor its
voltage under load follows from the older circuit or an ADC warning.

**Background.** A settled 490 µW/cm² cancels in the filter by construction.
Both pairs finish at 5, 10 and 20 cm under this hypothesis (CSV
`steady`). This is a useful [comparison for G5](illumination.md).
A sudden increase can still produce a false start in the filter.
At 25 cm a fixed upward threshold shift of three [example RMS noise levels](peers.md#how-does-background-light-enter)
from 4.50 to 4.685 µW/cm² breaks both exchanges. At 24 cm both still
finish. This tests sensitivity to a perturbation. Actual noise, saturation,
gain control and performance under sunlight remain unresolved.

## Substituting the Stick

The [desktop receiver comparison](joint.md#through-the-game-and-through-the-compiled-loop)
uses the same placements and service allowance as the online reader below.
It also varies which Stick has the larger diode load.

Run `python3 tests/peers.py --substitute`. The [experiment](../tests/peers/standard.c)
retains the native walker task, moves the selected endpoints to the
[online G5 experiment](discovery.md) and recomputes both paths. It grants
the Stick 2.1 mW/sr at 940 nm, a 10° half-intensity angle, a 3/16-bit
pulse with the reference ramps and a 20° receiving half-angle. Use the
same 60 µs mute after local transmission. Use 0.055 µA per µW/cm²
for the original emitters and 0.060 for another Stick. Give the original
receivers full response to Stick light here. These are scenarios.
[Actual output and spectral overlap](README.md#what-g46-must-deliver)
remain uncertain.

The circuit runs online with ideal recharge. The first four gates at
each pull setting estimate the quiet crossing from the largest high
count. In the short-pulse model even consecutive flashes leave gaps.
The reader sees counts and local times only. The observer matches each
decision to a transmitted character ending within 20 µs, less than half
a character. An unmatched decision counts separately. A quiet reader
can miss a transmission without refusing anything.

| Replaced walker | First try | G5 decisions | Extra probes | Largest added time on completion |
| --- | ---: | ---: | ---: | ---: |
| Left | 13/13 | 21073 | 0 | 336 µs |
| Right | 12/13 | 19855 | 38 | 367 µs |
| Both | 12/13 | 39307 | 38 | 367 µs |
| Opposite HGSS | 12/12 | 288 | 0 | 31 µs |

No wrong bytes, unmatched decisions or refusals were observed on this
grid. Both incomplete rows have quarter transmission and 15° right yaw.
The right Stick's outgoing estimate is about 4.4 µW/cm² at the opposite
port. These comparisons include neither all legal traffic nor independent
manufacturing variation. [Dim traffic](discovery.md#which-bits-does-a-later-character-clarify)
can yield silently wrong bytes.

Allow 10 µs from observation to delivery to the original task. Varying
that allowance to 0, 40 and 80 µs still permits both centered 5 cm left
substitutions. Lowering the original receiver's response to 10% instead
prevents both. The model charges a delay per decision. It does not run
the decoder on the LX7, service an interrupt handler or establish a CPU
budget. The cartridge success condition remains the registration refusal.
