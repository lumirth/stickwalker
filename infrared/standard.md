# The reach of a pair

Face the devices, hold them still and connect on the first attempt.
[Nintendo suggests about 5 cm](../docs/hardware/infrared.md#operating-conditions).
How much room can a player have to move closer, farther away, or a little
off axis? We can make a comparison before designing the Stick.

Run `infrared/run standard > /tmp/peers.csv` for the [original pairs](bench/standard.c).
Run `infrared/run envelope` to price each direction of a substitution.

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
orientations. In particular, the [940 nm return path](#spectral-leverage)
needs its own gain. A successful Stick pair cannot answer that question
for a cartridge. Compare like hypotheses on the same row. An adverse
recovery assumption cannot erase a working comparison under another one.

## Ordinary reference points

Use the [A(E) walker and BT cartridge](../docs/hardware/peers.md#which-kodenshi-sheet-applies)
at typical pulse widths and 60 µs hard recovery. Begin with settled
receivers, 115200 baud and unobstructed, parallel axes. The left walker
starts first. The second walker starts 1 ms later. The DS worker polls
every 4 ms, closes a range after 1 ms of silence and leaves 100 µs
between writes. Charge the walker for every SSU byte. Start with immediate
page programming, SPI service and packet preparation.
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

| Pair | First request | Disconnect | Local result |
| --- | ---: | ---: | ---: |
| Two walkers, 13 cases | 3.848–3.914 ms | 356.361–356.880 ms | 462.601–463.893 ms |
| Walker and HGSS, 12 cases | 8.000 ms | 24.811–24.841 ms | 24.811–24.841 ms |

Every pair finishes first try without serial errors. The walkers agree on
the session and store the other player's records and icon. Both earn a
gift. The console receives all 104 status bytes, finds an existing
registration and refuses the exchange. The walker reports rejection.

Measure from the instant both are present. `request_us` times the first
10 or 20 command (hex), `disconnected_us` the end of the link and
`elapsed_us` the last local result, capped at 3 s. Compare both `ok` and
`done` flags. `reprobes` counts sends beyond one probe per walker.
Each TX column reports the peak reaching the other side.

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
curves. Even with complete 200 µs muting,
charging 61.04 µs of preparation per walker packet still fails while
91.55 µs works for both. This tests omitted execution cost. It supplies
no basis for adding a fixed delay to firmware.

**Discovery.** At a 100 µs stagger, walker IDs 1 and 2 take 26 extra
probes and 2.111 s. Changing the second ID to 22 gives one extra probe
and 560 ms. At 0, 50, 145 and 100000 µs both choices fail. At 150,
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

The [experiment](bench/conversation.c) brackets each smooth-lobe requirement
by ±1%. On the direct model all 12 original pairs finish first try.
All 12 substitutions miss below and finish first try above, including
HGSS status and refusal for each left placement. A filtered detector
with a 4.5 decision and settled 490 background allows completions on
both sides of 9 in all three further comparisons. Nine specifies a
reference input. The bracket uses unit gain
and no self-light. With echo, the emitted intensity can independently
affect our own recovery. Keep it separate in that experiment.

## Spectral leverage

The [F1 LED](../docs/hardware/infrared.md#stick-to-peer) peaks at 940 nm.
For a receiver with response $g$ to its spectrum relative to the in-band
reference, reaching $H$ at distance $d$ through transmission $T$ takes
$I=H d^2/(1000 T g)$. The nominal 5 cm requirement at $H=9$ becomes
2.25 mW/sr even at one tenth response. This is why I'd design for
generous aiming at the short end and prioritize G5 sensitivity at range.

How much could the short-wavelength tail matter? Integrate the plotted
F1 spectrum (Everlight rev 4 figure 2, 20 mA, 25 °C) by trapezoids at
10 nm intervals. Try an imaginary receiver with unit sensitivity through
a cutoff and zero above it, normalized to a unit-response reference.
Use 8.1 µW/cm² for the HSDL comparison and 9 for the KOI reference.
The [experiment](checks/receiver.c) prints the required on-axis intensities.

| Assumed cutoff | Fraction of plotted area | HSDL scenario at 5 cm | KOI scenario at 5 cm |
| --- | ---: | ---: | ---: |
| 900 nm | 2.9% | 7.09 mW/sr | 7.88 mW/sr |
| 920 nm | 15.2% | 1.33 mW/sr | 1.48 mW/sr |
| 940 nm | 43.9% | 0.46 mW/sr | 0.51 mW/sr |

These ideal filters put numbers on spectral overlap. A real response
falls gradually. Each proposed response now has a return budget.
For a Stick pair use
the BPV10NF’s own 940 nm sensitivity.
