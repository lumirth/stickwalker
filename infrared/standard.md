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

Run `python3 tests/peers.py --envelope` for the [optical limits](#two-ways-to-account-for-loss),
the [output needed at each placement](#what-must-the-stick-send)
and the [phase comparison](#when-a-completed-trade-hides-a-weakness).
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
  the reference model. The 10 cm point retains fourfold optical margin
  on axis under the low-power assumptions below.
- At 5 cm pass a quarter of the light in each direction. Try aligned,
  offset by one 5.1 mm lens pitch, or with the right unit turned 15°
  (the typical half-response angle). Quarter transmission costs the same
  power as doubling distance. Count this as a loss experiment.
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

## Two ways to account for loss

**Finished port.** [IrPHY 1.4](../SOURCES.md#interfaces) §1.4, §4.1,
tables 3–4 and Appendix A specify the low-power comparison at 115.2
kbit/s. The minimum intensity is 3.6 mW/sr throughout the required
15° half cone. A receiver must handle 9 µW/cm² in its cone under
the specified conditions. Windows are in place. With those limits a
20 cm ray delivers $1000 × 3.6 / 20^2 = 9$ even at both angular
limits. Applying two more half-power factors would turn 9 into 2.25.
Use this reference to ask what replacing a capable original would cost.
It does not require establishing which module Nintendo bought.

**Components.** For a deliberately weaker alternative put the 3.6
on axis before the window and the 9 at the bare receiver. Include
the two lobes and both windows explicitly. [HSDL-3208 p. 22 and
HSDL-3209 p. 15](../SOURCES.md#original-equipment-and-software) recommend
at most 10% window loss at 875 nm for best performance. At that loss
two windows pass 81%, giving 116.64 µW/cm² at 5 cm and reaching 9
at 18 cm on axis. The quarter-path trial corresponds to 50% per window
if they share the loss equally. Neither example identifies Nintendo's
plastic. An exposed G5 removes one window. Keep any spectral loss
through the peer window at 940 nm in the return budget separately.

Drive, window loss and receiver sensitivity have a simple tradeoff.
Let $q$ be the output multiplier times total path gain divided by
the threshold multiplier, all relative to 3.6 and 9. The direct
detector needs $q ≥ (d/20)^2$ for distance $d$ in cm. The breakpoints
at 2.5, 5, 10 and 20 cm are **1/64, 1/16, 1/4 and 1**. This also
describes a weak walker. At 5 cm on axis even a sixteenth of reference
drive reaches 9 with a clear path. Through a quarter path it takes a
quarter of reference drive. Apply the test in both directions.
Pulse timing, overload and delayed recovery can still cost a reply.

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
and maximum edge times (`width_limit` −1 and +1). Keep these as
endpoints. Assigning a frequency to either would require evidence
about the population.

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
finish. This locates a change in the example filter. A sudden step
and a steady facing source are different stimuli even at equal peak
power. Keep [the source geometry and spectrum](illumination.md)
with each comparison.

## What must the Stick send?

Solve for **effective axial intensity**, the product of the Stick's
axial intensity and the peer's response to its spectrum relative to
in-band light. Hold pulse shape fixed and assume linear spectral gain.
Each row keeps the original pair and replaces one endpoint. The right
endpoint turns. The Stick keeps its modeled 10° TX and 20° RX half
angles even when the original has the full finished-port guarantee.

| Geometry | Replaced | Signal at G5 after angular weighting, µW/cm² | Effective mW/sr to deliver 9 to peer |
| --- | --- | ---: | ---: |
| 5 cm aligned, finished ports | Either | 144 | 0.225 |
| 5 cm, 15°, finished ports | Left | 144 | 0.225 |
| Same | Right | 97.86 | 1.081 |
| 20 cm, 15°, finished ports | Left | 9 | 3.600 |
| Same | Right | 6.12 | 17.299 |
| 5 cm, 15°, component lobes and quarter path | Left | 18 | 1.800 |
| Same | Right | 24.46 | 4.325 |

The two right-hand columns move differently. In the quarter-path
case the turned Stick sees **more** light than the straight Stick
but needs **2.40 times** the effective output. In the finished-port
comparison turning the Stick costs **4.81 times** on TX. Keep a
separate column for each direction even when scoring a single trade.

Check the smooth lobes against [the component plots](../SOURCES.md#board).
At 15°, Vishay figure 7 reads roughly 0.76 of axial sensitivity versus
0.68 in the model. That would lift the 6.12 entry to 6.84. Everlight
figure 4 is unusually hard to read at 15°. The ray follows the thick
line for much of the 0.15–0.32 radial interval. Try both ends as a
sensitivity check, without interpreting line thickness as production
spread. A turned Stick needs 0.70–1.50 mW/sr effective at 5 cm against
a finished port, or 2.81–6.00 through the quarter path against the
aligned component. Both ends still put the 2.1 fixture below the
quarter-path requirement. The precise penalty depends on the beam,
but the conclusion about that comparison survives.

The [experiment](../tests/peers/standard.c) brackets each smooth-lobe requirement
by ±1%. On the direct model all 12 original pairs finish first try.
All 12 substitutions miss below and finish first try above, including
HGSS status and refusal for each left placement. A filtered detector
with a 4.5 decision and settled 490 background allows completions on
both sides of 9 in all three further comparisons. Nine specifies a
reference input. The bracket uses unit gain
and no self-light. With echo, the emitted intensity can independently
affect our own recovery. Keep it separate in that experiment.

## When a completed trade hides a weakness

Take the left Stick A, 20 cm, 15° right yaw, a 1 ms stagger and
3.636 effective mW/sr. Combine the 9 signal with the 490 µW/cm²
facing stimulus. In A's linear responsivity approximation the pulse
adds 0.495 µA on 26.95 µA. Both originals finish first try under
the settled filter. The table gives the substituted trade and an
independent phase sweep of the initial walker probe.

| Period, cycles | Extra probes in trade | Isolated probe accepted, linear | Voltage-dependent circuit | Largest movement budget covering every sampled start, both circuits |
| ---: | ---: | ---: | ---: | ---: |
| 243 | 0 | 165/243 | 181/243 | 0 cycles |
| 249 | 20 | 171/249 | 181/249 | 24 cycles |
| 255 | 0 | 102/255 | 118/255 | 0 cycles |

At 249 the conversation changes initiator and finishes about 1.274 s
later. Picking 255 from that result would favor the *least* phase
coverage here. The [isolated experiment](../tests/peers/instrument.c)
places the read bank in quiet, then sweeps one period at one-cycle
spacing, starting half a cycle in. It checks publication by 130 µs
after the sweep origin with the reader's 60-cycle [edge movement
allowance](conversation.md#when-even-the-length-is-ambiguous).
There is no local TX or protocol feedback in this control.

Every record contains the expected number of pulse runs. Replaying
the same counts with zero edge movement admitted gives the right
byte at every sampled phase. The table reports how far that allowance
can grow before the first lost proof. At 249 in darkness the linear
case allows **62** cycles. Under the facing stimulus a one-bit foil
(`57` instead of `56`) brings the 24 down to **zero**. The sampler
kept enough information for a more restrictive model. That alone
cannot justify telling a reader that edges never move. Evaluate the
margin across arrivals before choosing a cadence. These are controlled
phases. No distribution of arrival times or requirement for use in
direct sunlight follows from this control.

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
receivers full response to Stick light here. The 2.1 is a
[discrimination fixture](README.md#what-g46-must-deliver) chosen to
separate HSDL and KOI at 10% response. Use the bracket above for
the required output.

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
