# Listening with one pin

The BPV10NF is a useful integrator. The ESP32-S3 can reset it, apply a
load, take the load away and tell us which side of a threshold the
voltage is on. We can do all of that in the time a single flash lasts.

Consider a walker delivering 18 µW/cm² to a diode with a sensitivity
of 0.04 µA per µW/cm². A 1.6 µs pulse supplies 1.15 pC. Capturing just
half on 10 pF buys about **58 mV**. A millivolt matters near a particular
read, yet there is plenty of signal to measure. We want the Stick to
find this useful region by itself. The principal design choice is what
to make repeatable.

## A bank of eight reads

Take a look at [the whole loop](../main/infrared/measure.S).
The general bank consists of a recharge, three choices of load and
eight reads. Each choice takes one register write. Leave G5 open,
enable the internal pull-down or enable the pull-up. We often write
the same setting twice. Calibration and reception run the same code.

| Start | Middle | Finish | Why |
| --- | --- | --- | --- |
| Open | Open | Open | Ambient alone takes us through the threshold at a useful time. |
| Down | Open | Open | Remove most of the charge before integrating. Let ambient set the final slope. |
| Down | Open | Down | In darkness the last pull supplies a clock even on a perfect float. |
| Down | Open | Up | Cross through low and read on the way back. The gentler edge can give more counts per flash. |
| Up | Up or open | Open | Delay discharge under strong background. Release the pull-up to get a definite crossing. |

There is a shorter bank hiding in the first row. When ambient light
can do all the work, clear both pulls **once** before listening.
Each pass needs just the driver, a read to order the store, and release.
With expensive instructions we can now sample a crossing that would
have passed while writing the same load three times.

For a falling edge, more light means an earlier crossing. For a rising
edge it means a later one. **Both give fewer high reads.** This makes
the same evidence useful to the reader on every instrument. The one
place we need to know the direction is when moving the reads in time.

Record the count in four bits and the low twelve bits of the CPU
cycle counter in the rest of a halfword. A 32 KiB ring holds 16,384
banks. Computing the count, timestamp and next alignment occupies
time we wanted to spend recharging anyway. We finish the previous
record and choose the next read delay while the diode integrates.
There is no queue of unfinished work to drain at the end of a flash.

## How much to learn about this Stick

[Calibration](../main/infrared/aim.c) asks the very same loop for ten
banks. Discard the first two, compare the rest in pairs four banks apart
and take the higher count of each pair. At ordinary cadence a lone
flash can reduce only one member of a pair. Four surviving readings
give us the center and spread. The first two questions differ only
by 72 loop iterations, so we can separate the price of waiting one
step from the fixed cost of the bank.

The next question is how far apart to put the reads. Too close and
normal switching motion spans several counts. Too far apart and a
real flash can slip between them. We can estimate this **without
knowing the current, the pad threshold or the capacitance**.

Let $T$ be the time to cross on a free discharge in steady light.
Write $Q$ for the charge between release and crossing and $C_f$ for
the incremental capacitance at the crossing. In the constant-current
approximation, $I = Q/T$. Moving a read by $s$ seconds therefore moves
the voltage by about

$$
|\Delta V| = \frac{Q}{C_f} \frac{s}{T}.
$$

For constant capacitance, the first factor is just the voltage
excursion. Even with the curved junction it varies remarkably little.
The [circuit calculation](checks/circuit.c) gives 1.216–2.089 V over
the assembly sweep. At 171 read spacings per free discharge that is
**7.11–12.22 mV per count**. A timed free discharge measures the ratio
we need. The firmware tests spacings of one, two, three and five
instruction steps and takes the shortest that gives enough slope.
Use roughly 192 spacings at the fine end to preserve gain in
sunlight. On the two-cycle clock allow 256 spacings (4.75–8.16 mV)
on the widest open setting. The alternative at that point can cost
30 mV per count on the pull. These budgets keep a [small electrical
step](node.md#a-neighbour-with-its-own-clock) to a few reads while
making the best use of a short flash.

This changes the value of a quiet result. Seeing five highs in every
bank looks wonderful at any spacing. Five steps between reads can
make quiet perfectly stable by throwing away the entire signal.
[Try a dim walker in a bright room](qualify/sensitivity.c). One
assembly discharges in 340 cycles at 490 µW/cm² background. One
step is about 5 mV. Now add an 18 µW/cm² flash split across adjacent
banks. In 0.6 µs a 0.032 µA per µW/cm² diode collects 0.35 pC, worth
29 mV on 12 pF. At triple spacing that is just under two counts.
Double spacing gives us almost three. That one count is the
difference between preserving a whole packet and losing a start.

Keep the total bank time roughly fixed and trade one load against
another. When the crossing enters the aperture, one reading tells us how
many read spacings to move to center it on five highs. Favor a stable
middle count, time to integrate and room to adjust earlier after a
change in background. In darkness a large pull or expensive read
can swallow a flash in one step. Try a longer integration and the
return edge. Each candidate is cheap to ask about in advance.

The final delay is part of the measurement's **range**. Imagine that a
lamp adds 0.8 µA over a 1 µs integration since our last turn. On a fall
driven by a 4 µA background the extra 0.8 pC costs about 200 ns. We can
absorb it by asking the same question 200 ns earlier. We favor that
much room on an open slope, 48 one-cycle delays or 24 two-cycle delays.
Count the steps up to the fourth read. If we have five highs with
five instructions between reads, the fifth buys five steps of travel.

When the light dims we want the same reserve in the other direction.
A crossing that slips past the last read can still come back into
view on a flash. A crossing before the first read is blind. So charge
for each missing step on the early side and each missing **count** on
the late side. That distinction lets us keep a gentle slope with
widely spaced reads. At 9.2 µA with 5% modulation at 120 Hz the
[full-packet exercise](qualify/sensitivity.c) runs eight lamp phases
against all three bus phases. A setting that uses up its delay at
calibration can lose data halfway through the packet.

### Leave room in the right direction

A handheld instrument has two different jobs. During a reply we
can check the setting on every turn. During discovery a partner
might stay quiet for tens of milliseconds while the player adjusts
their grip. A hand can uncover a window in that time.

The inverse relation $T=Q/I$ makes the adjustment asymmetric.
Moving from the crest of a 5% ripple to its trough takes
$1.05/0.95 - 1 = 2/19$ more time. The short floating bank needs
that much room on **both** sides before it wins. A bank near 460
cycles with a perfect count of five has only eight cycles left to
move later. A less tidy landing near 330 can follow the lamp.

In discovery, a third more background current can bring a crossing
forward by a quarter of its integration time. After a partial
discharge the useful exposure occupies roughly two thirds of the
bank. Budget a sixth of the bank. We also get a second look just
before sending. If the whole range has fallen below the first
center or its low end has moved down by more than the initial
spread, price a half more current. That brings the reserve to
$(1-1/1.5) × 2/3 = 2/9$. This can favor reading on the return.

Look at the [daylight example](qualify/sensitivity.c). The light
varies between 32.5 and 75.5 µW/cm². With this diode those are
1.40 and 3.25 µA. After 7 ms the count has slipped from five to
four, still within the tracking band. Give the other player 65 ms
to speak. At 2 Hz the original setting still sees the probe. At
2.25 and 2.5 Hz it runs out of advance at every bus phase. Let
the second look influence the choice and the Stick hears all nine
probes. Reserving the extra travel everywhere gives up useful
sensitivity to a short, weak flash under steady light.

When driving the last fall with a 35 µA pull it takes only 23 ns to make
up the same charge. There we favor a short final pull and spend more of
the pulse integrating. [Change the lamp](qualify/sensitivity.c) across
a simulated transmission, then repeat at each bus phase.

A rising edge also offers an escape when the weakest downward
pulse we can issue has already taken the count below four. Fall
through the lower trip, coast with both pulls off and read the return
under the pull-up. On the slower schedule aim for 384 cycles
including about 100 ns for the return. The extra integration helps
a dim source and we usually get some phase diversity. At exactly
five banks per bit (416⅔ cycles) the recharge catches the same
part of every flash. At 384 cycles successive flashes land about
0.43 of a bank apart in phase.

### Choose which five

Two Sticks can both report five quiet highs and have quite different
gain. To see why, count from zero and put the falling crossing at 4.1
or 4.9 spacings. In either case reads 0 through 4 see high. Advance
the crossing by a quarter of a spacing with light. The first Stick
now sees four highs. The second still sees five.

We can move that boundary even when the last delay has only whole
steps. Consider darkness with a pull-down at both ends of the bank.
Between pulls the charge hardly changes. To first order the voltage
depends only on the **sum of the two pull durations**, even with
voltage-dependent capacitance and a curved pull characteristic.

That symmetry applies to quiet. A flash landing on the float sees
only the **second** pull. With a linear resistor and capacitor its
voltage advantage decays by $e^{-t_{last}/RC}$ before we read it.
Move 25 ns of pull ahead of the flash and, at 45 kΩ and 10 pF,
keep $e^{25/450} ≈ 1.057$ times the signal. The difference can be a
whole count. The exact calculation follows the [curved slope](node.md).

On the slower instruction schedule the delay unit is two cycles,
the bus clock three. Move one delay from the open interval to the
first pull. The release can stay on the same bus edge or slide by
three cycles, worth *one and a half* reads. Try the two examples.

| Original crossing | Highs | After a bus clock of extra pull | Highs |
| ---: | ---: | ---: | ---: |
| 4.1 | 5 | 2.6 | 3 |
| 4.9 | 5 | 3.4 | 4 |

A loss of two identifies the sensitive half. Move the final read
time in whole steps to center that setting on five. Prefer the
closest such change that holds five across 48 fresh, individual
readings. If only the other half holds steady, take it. The paired
maximum used for the search can conceal the very dips we need to
detect. At a boundary where a dip occurs independently one time in
ten, eight readings miss it 43% of the time, 48 miss it 0.64% of
the time. The trial itself needs no estimate of that probability.
[Try the dark assembly](qualify/sensitivity.c) at 22 µW/cm² with
twelve launch times across three clock rates. All twelve 136-byte
trains arrive intact.

A steady five can still sit very near a boundary. Lengthen and
shorten the float by about a tenth of the period in whole bus
clocks. This preserves both pulls and asks the background to do
a little more or less work. If only one direction crosses a
boundary, try moving halfway into the quiet side and check for
stability again.

On a slow clock with too little ambient current for a free finish,
ask one more question. Does the last delay account for at least a
third of the programmed pull time? If so, try moving groups of three
steps from the end to the beginning, retaining at least two steps at
the end so we can still advance. Extend the float by one group and
check the crossing again. This costs up to seven queries during
calibration. The listening loop stays the same.

For example, in `infrared/run weak --first 2100450 --count 1 --timing busy
--noise-mv 2`, the 1.8 mW/sr walker delivers 19.53 µW/cm² against
20 µW/cm² of background. Delays of 5, 41 and 6 steps become 8, 44
and 3. Both sequences give five highs in quiet. Only the second
keeps enough light for the whole exchange. Where the early pull
already dominates, the travel we would spend can be worth more
than the gain.

This works on the rising return too. The background removes charge
while the pin floats. That makes a fall arrive earlier and a rise
arrive later. **Both cost us highs.** On the slow clock we can try
shortening the initial pull by one of the three extra delay steps
spent getting below the falling threshold. The two slopes then
involve different pulls, so we measure the change directly. On a tie
keep the deeper discharge.

There is a revealing exception. Suppose the search ends with just one
delay step left for floating. We may have used up the available time
before we ever saw a low. Adding three more steps and finding a steady
five proves we can place the **rise**. How much of that extra discharge
did we need just to fall at all?

At the limit, check for a low explicitly. Allow one extension of
about 25 ns to find it. Only then add the 25 ns of clearance, keeping
all of it. If the fall is still out of reach, use the other slope.
On a 1.19 V falling threshold with 330 mV of hysteresis, a 5% change
about 3.1 µA can leave the latch high through the entire pull. The
count then flips between eight and a low value as the lamp moves.
[The latch experiment](qualify/sensitivity.c) puts the reply near the
trough of a 100 Hz cycle. The [moving shadow](qualify/field.c) in
placement 82375259 changes the background slowly enough that the
failure can appear half a second into an otherwise clean visit.

Consider a [short walker pulse](qualify/field.c) delivering
22.2 µW/cm² against 20 µW/cm² of background. At 33.7 nA per µW/cm²
the background removes 0.051 pC in 75 ns. That is about a sixth of
a read on a 36 µA return slope with two cycles per read. It takes
just that much adjustment to move a jittering four or five to a
steady five. With two cycles per instruction this pair uses 363
cycles per bank and both players complete the meeting on the
first probe.

In daylight the open slope itself gives us gain. Quiet moving
between four and six is often worth accepting to keep that slope.

### Use the pull-up as a fine adjustment

In bright light the diode can discharge the node even with the pull-up
on. As the voltage falls the pull supplies more current, so the **net**
discharge gets slower. Leave the pull on a little longer, then give the
diode exactly the same time alone. The quiet crossing comes a fraction
of a read earlier **relative to release of the pull**. That fraction is
charge a weak flash can save.

At 490 µW/cm² with 0.060 µA per µW/cm² the background draws 29.4 µA.
A two-cycle read spacing on the open slope costs 0.245 pC. If the
pull supplies 24 µA just before release, another 25 ns under it costs
only about 0.135 pC. We can move a little over half a read while
preserving bus phase. Keep the extra two bus clocks if the same five
highs survive the stability check. If the old setting was unsteady,
try a shorter extension and slide the reads back to five. The Stick
never needs to know either current.

Try [`check_assist`](qualify/sensitivity.c) with a short 14 µW/cm²
walker pulse. Sweep the falling threshold from 1.50 to 1.60 V by
10 mV and vary the arrival through the whole bank. On the slow
clock the weak pulse can take five highs to four in one placement
and to three in another. Only the second drop counts toward the
trigger. All 132 short messages come through. Sweeping farther
shows why we keep the distinction between **measuring** a one-count
change and **triggering** on it. The same change can be ordinary
quiet motion.

## Hold the bus phase still

With a 240 MHz CPU and an 80 MHz peripheral bus there are three
possible CPU phases at a bus edge. A change of just one bus tick
can move enough charge to impersonate a flash. Equal times between
banks alone [do not fix this](g5.md#the-same-timestamps-can-tell-two-stories).

Spend one to three extra instructions while still driving high.
Let $d$ be elapsed CPU cycles since a common origin and $c$ the cost
of a delay instruction in cycles. We want the same phase on every
pass. With $c=1$, the extra delays beyond one should be 0, 2, 1
as $d$ runs through the residues modulo three. With $c=2$, we want
0, 1, 2. Either way, $d + c × \text{extra}$ is divisible by three.

[One multiplication](../main/infrared/bus_phase.h) does it. Rotate by
two thirds of a turn per cycle in the first case and one third in the
second. Take the **top two bits of the low word**. The three positions
0, 1/3 and 2/3 give 0, 1 and 2. Round the rotation constant up. Over
$2^{29}$ cycles the error is less than 1/12 turn, too small to push
2/3 into the last quadrant. Rebase by whole bus clocks between calls.
Unsigned subtraction carries the alignment across a counter wrap.

The time budget depends on *where* each instruction runs. The [S3 timing
model](https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/docs/s3-service.md#integer-load-dependencies)
allows an extra cycle between an internal SRAM load and its immediate
consumer at single-cycle issue. Fill that slot with independent work. In the compiled loop
every loaded value has time to arrive. For a register access of $M$
cycles, a delay instruction of $c$ cycles and a spacing of $s$
instructions, the service model gives a steady bank period of

$$
6 M + 4 × 5 + 3 + c (83 + 7 s + b + d + a + p).
$$

Here $b,d,a$ are the three delay counts and $p$ is the unique choice
among 1, 2 and 3 that makes the period a multiple of three for $c=1$
or $2$. The four hardware loops include alignment. The final three
cycles outside the parentheses pay for the jump. Clearing both pulls
once and using the short floating bank leaves

$$
3 M + 2 × 5 + 3 + c (73 + 7 + a + p).
$$

At $M=9$, $c=2$, $a=40$, the aligned interval is 282 cycles.
The [independent LX7 comparison](lx7/schedule.rs) checks the writes,
reads, timestamps, branch out of the loop and time of return. It
also checks the first bank, which has no preceding count to store.

The [matrix](../main/infrared/receive.c) gives us a small arithmetic
shortcut. Reserve the bottom four dedicated inputs on CPU 0, select
G5 for bit zero and tie the next three to logic zero. Each low nibble
now reads zero or one. Add eight whole words, then take the low nibble.
The sum is at most eight. Activity in higher channels cannot carry
down. Replacing eight masks with one frees seven instructions during
recharge for the timing test below. See Espressif's [bundle
driver](https://github.com/espressif/esp-idf/blob/v5.5.1/components/esp_driver_gpio/src/dedic_gpio.c)
and [signal assignments](https://github.com/espressif/esp-idf/blob/v5.5.1/components/soc/esp32s3/include/soc/gpio_sig_map.h).

[Check the steady count
against the 240 MHz timestamps](../sim/src/optical.rs) returned over
USB with `sim/run --service contrast`. Measuring only whether a
packet passed would miss a change in timing that calibration absorbed.

## Follow quiet through a reply

A hand can change the light between turns. Check the landing point
while we still have the turn and recalibrate if needed. Once listening,
move only the last delay. Four consecutive counts below four call for
one step toward more highs. A seven or eight calls for a step toward
fewer. The asymmetry comes from the sensor. A flash can take highs
away, so a low count deserves patience. It cannot add one.

**How far can we move?** A 396-cycle bank on one assembly under
a moving shadow had to advance about 76 cycles by the time the
partner appeared 51 ms later. A fixed 56-step allowance left the
input low despite ample signal at 155 µW/cm². At 240 MHz we can
advance 76 ticks and still take a bank every 1.33 µs.

Use the slope of the measured delay cost to convert the available
time on either side into steps. Limit the last delay to at least
one instruction and the change to the signed byte recorded with
each listen. Use the same 204–468 cycle range for the
initial measurement and for tracking. Even allowing a bus clock of rounding we
have $(16384-512) × 201 / 240 = 13292.8$ µs after detection.
A continuous 144-byte reply at the slow end of the clock range
takes 12,750 µs and needs 400 µs of silence. In
[the shadow experiment](qualify/sensitivity.c), change 8–18 µA of
background by ±3 µA after calibration. All 22 complete replies fit,
including a 114-cycle move in the other direction.

A valley two counts deep relative to readings three banks either side
is a candidate flash. A single switching edge can make one too.
Keep collecting at the same cadence. A second valley **4.27–95.29 µs**
later starts or extends a 400 µs timer. This separates multiple views
of one flash from consecutive flashes. Even a run of `ff` gives a
start every 86.81 µs on a continuous 115,200 baud transmitter. All
three discovery headers start with several flashes.

At 240 MHz the test is an unsigned comparison
$3\Delta t - 3072 < 2^{16}$ with $\Delta t$ in cycles. At 125 µs
between electrical dips the sampler simply keeps searching. Without
the upper bound they could hold the sampler in a fictitious message
right through a real probe.

Protect 512 earlier banks at confirmation. A train can start with
several weaker characters. The [reader](../main/infrared/read.c)
recovers the preceding valley directly from those counts.
A drift that took several steps to leave a rail on entry also has a
recognizable history. Begin the quiet estimate after those corrections,
but protect a drop from four or more to two or less first. That can be
the real start of the train even if the light changes again before the
trigger.

The 400 µs timer decides how long to keep **listening**. There is
a tighter bound on which weak dips belong to a transmission.
At 115,200 baud a character takes 86.8 µs. Even a modeled 100 µs
gap between Game Card writes leaves room for clock error and
bank rounding within 200 µs. Discard a weak prefix across a longer
gap. At the **end** of a train we know still more. Every character,
including FF, needs a start. Once 95.3 µs has gone by without another
mark, a shallow dip needs independent trigger evidence in that next
burst. This keeps an isolated electrical step from appending a spurious
FF to an otherwise intact eight-byte acknowledgment. Two distinct
writes can still arrive together, including a probe and its reply.

For a short flash, at least one of two samples separated by three banks
usually represents quiet. Take the larger of each pair. The smallest
of these maxima is evidence for how low quiet itself could have gone.
Also consider `4 5 4`. Two flashes would need a whole bit of
separation. One smooth flash strong enough to lower both sides
would lower the middle too. Allow four as a quiet observation.
A single step below that level can carry a bit. Also look for a dip
of two counts relative to shoulders within eight banks on either side.
This local comparison still works on a brighter stretch of the train.

One more comparison falls out of the feedback rule. Consider
`4 4 3 3 3 3 3 3 6`. The last three steps came with corrections. On
the same monotone voltage curve, advancing the reads one step can add
**at most one high**. At the final rise, two counts remain even after
paying for the tracker's motion. That tells us about a flash at the
tail of the threes. A rise only to five could come from the adjustment
and rounding. With unit spacing we get a second clue. If the
interval visibly shortens on a falling edge, a three **despite**
one step of advance would have been a two at the old delay. The
timestamps distinguish that case from a move hidden by a bus edge.

Sometimes the train shows us enough light to insist on local contrast
throughout. A drop of five counts is strong evidence. So is a split
across adjacent banks with depths of at least three and four. On a
repeatable crossing the latter gives over five steps of total motion
after allowing one step of quantization on each side. It also samples
both sides of a recharge. A broad flash justifies keeping only
the bottom of each dip and the counts within one of it. At 468 cycles,
two banks either way are still under half a bit. This separates adjacent
zeros whose shoulders would otherwise touch.

At the strong end even the first read can arrive late. Two adjacent
zero counts mean the interval of phases yielding zero spans a full
bank for a repeatable flash. Two such flashes in the message make
an isolated shallower dip suspect. Estimate the surplus width in
banks by the fraction of zero runs spanning two or more readings.
When that reaches one third we use just zeros. Otherwise allow one
high as well. This estimate works best when phases spread across the
bank. A lamp can change the depth of later flashes within a single
reply. Look for a split bottom with **two nonzero counts adding up to
four or less**. Even at four highs in quiet the flash has removed at
least four between the two banks. Use ordinary contrast for the train.
In particular, `6 3 1 4 6` presents as much evidence as `6 2 2 6`.
The split depends on where the flash landed against recharge.

Try `infrared/run distance --first 38817358 --count 1 --noise-mv 2`.
At 10 cm, 29.45 µW/cm² of signal rides on a 490 µW/cm² lamp with 5%
ripple. Some flashes give two zeros, then a split reads `2 1` in an
eight-byte reply and `3 1` in the next 136 bytes. Insisting on a zero
would change a data bit in each. It would also leave a hole between
clean exchanges at 8.75 and 11.25 cm.

A single drop of four gives less information. In the
[counterexample](../tests/receive.c) the next data bit depends on
one count. Once we see repeated drops of four, or a two-plus-three
split, we treat a one-count dip at the lower edge of the tracking
band as possible quiet. We can still use timing to distinguish a pair
of shallow counts from drift. A deep isolated flash can split into
`6 5 5 6` at another phase. These are engineering choices about
repeatability. The
[visibility calculation](inference.md) explains what can actually
be proved from widths and depths under a specified response law.

### Is a dip one count deep enough?

Imagine reading `4 4 3 3 4 4`. A change in background elsewhere
in the reply has already shown that three can mean quiet. Locally
we appear to be one count short of the evidence we need. Look at
both the readings **and their timestamps**.

* A five nearby, even on just one side, gives a second count of
  contrast. This also works for a lone three. Look out to 32
  banks at the same cadence. Remember which adjustments we
  requested, too. A register write can absorb a step at the bus
  boundary. Looking back, stop borrowing contrast at a seven or
  eight that would drive subsequent readings down. Looking ahead,
  stop after four lows that would drive readings up. These are
  exactly the moves that can create the apparent contrast.
* For a pair on a flat stretch we can turn this around. Suppose a bank takes
  297 cycles. Seven banks come to 2079 cycles, very nearly one bit.
  Other flashes a bit away on either side put the center of our
  pair right where light belongs. And we have many readings where
  **light cannot belong**. Do they all stay above three? The
  [reader](../main/infrared/read.c) looks out to 10½ slots on either
  side, far enough for the neighboring starts in a run of `FF`.
  Require quiet to at least the midpoint toward the next slot
  on each side. All the supporting flashes can come later. Allow two
  thirds of a bank plus 2% of the separation from the pair, measured
  against the closest slot. An outer edge up to half a bank farther
  away can still fit if its neighbor toward the slot is deeper.
  At 309 cycles a bit lasts 6.74 banks. Consider a shallow pair
  centered on bank 80½. Two bits later we expect light at 93.98.
  Readings of three at 93 and two at 94 fit beautifully together.
  Judging the three alone would throw the first pair away.
  Insist on at least two other slots with
  dips two counts deep or two banks wide. An unexplained dip halfway
  between slots defeats this interpretation. Before the first
  trigger an isolated dip of the same depth in the preceding
  quiet can also explain the pair as jitter. Once the train is
  underway, such a dip can itself be data.

A longer answer gives us another observation before we owe a reply.
Suppose quiet is five, the reader has independent evidence that four
can also be quiet, and the only argument for a `5 4 4 5` is the clock.
What happens during the **400 µs closing gap**? If it contains two
or more isolated fours among fives, jitter is an economical explanation
for the pair. A dip with even a 1% independent probability per bank
would produce about 0.8 adjacent pairs in 8,000 banks. Some will
land right on a slot.

We transfer that evidence only across a steady cadence, with no higher
reading and a return to the same high level at least once per bit.
[Change just the baseline](../tests/receive.c) and the very same pair
can be a flash. In particular, two quiet levels can alternate for
hundreds of banks under a lamp with **no change in delay**. Treating
the end as representative of the whole reply then costs real bits.

This lets the circuit and the transmitter qualify each other's
evidence. A strong, broad flash switches the whole comparison off.
Even a five can occur close to a quiet pair of threes on a moving
background. The [same pair](../tests/receive.c) can be persuasive in
one place and quite ordinary elsewhere. Isolated one-count dips
often occur when a quiet crossing lands close to a read. Requiring
the second count there protects strong replies against coincidental
alignment between a jittering boundary and the data clock.

### What a string of ones can hide

There are two ways a one-count dip can matter. It can change a bit in
a packet we already have. It can also be the only reason to keep
listening. A wire byte of `ff` has a single flash, at its start. Send
a row of these and the relative phase of successive flashes advances
by one character modulo the bank period.

On one slow assembly a bank takes 384 cycles. At 115,200 baud the
next start lands 97⅓ cycles further on. At 113,636.36 baud there
are almost exactly **55 banks per character**. A flash split over a
recharge can produce `5 4 4 5` every time. The reader could use that
evidence. The sampler needs a valley two deep to open or extend a
recording.

A small clock change can cost *more* than exact alignment. At
113,612.84 baud the start moves by 4.37 cycles per character. More
starting positions now lead into that split. Crossing even a 24-cycle
interval can take five characters, long enough to run out the 400 µs
timer. This is why sweeping power alone can be misleading.

| 136 wire bytes, 96 launch phases | 115,200 | 115,740.74 | 113,636.36 | 113,612.84 |
| --- | ---: | ---: | ---: | ---: |
| All `ff`, 36 µW/cm² | 96 | 92 | 90 | 36 |
| All `ff`, 39 µW/cm² | 96 | 96 | 96 | 96 |
| Mixed, 24 µW/cm² | 96 | 96 | 96 | 96 |

To repeat this contrast use [the single-train rig](qualify/sensitivity.c)
with `assembly(90611820)`, 3 nA background, the diversity study’s ±2 mV
sequence, `BUSY` phase 2 and a short A(E) flash. Run `ir_aim` for a
reply on a fresh instrument each time. Start at 24,000 cycles plus
0 through 380 in steps of four. For mixed bytes use `payload` with
that assembly number and set the first eight wire bytes to `aa`.
The counts above require every byte.

I would keep the two-count trigger. Reducing it to one on steady
rising crossings rescued those sparse messages but cost eight
first attempts across two 192-placement fields. Even requiring a
steady five with an extra microsecond of floating let a silent
assembly (49911889) trigger after about 10 ms in darkness. A little
more light buys back the sparse case. A false trigger can take us
off the air before a strong first reply.

## Spend one start bit at a time

Every 8N1 character starts with light. We can restart the timing
calculation there. Take the midpoint of each group of hits. Compare
its offset from the start with multiples of $6250/3$ CPU cycles,
one bit at 115200 baud. Allow 1½ bank periods of relative placement
error plus 2% clock difference per slot. Even at 468 cycles per
bank and the eighth data bit the allowance is

$$
1.5 × 468 + 0.02 × 8 × 6250/3 = 1035.33 < 1041.67
$$

cycles, just under half a bit. The implementation compares integers.
A new start must leave room for the stop after the last zero. Silence
can last longer between characters. Competing or out-of-time marks
invalidate the read. There is no search over likely game messages.

This is why I favor storing the short record and deciding at the end.
A late flash can change how we read early ones, yet the timing
calculation needs only the current character. The diode handles
integration, the bus sets the cadence, and the sender keeps giving
us fresh clock references. The game can keep its own rules about
[checksums, replies and retrying](../docs/protocol.md).
