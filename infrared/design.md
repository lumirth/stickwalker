# Measuring a flash in eight reads

Suppose a dim walker gives us 18 µW/cm² for 1.6 µs. With a response
of 0.04 µA per µW/cm² that's 1.15 pC. Catch half the pulse on a 10 pF
[node](node.md) and the voltage moves about **58 mV**. A bare digital
input could stay high throughout the entire conversation.

We can choose when that input changes state. Arrange for it to cross
its threshold even in the absence of a flash. Read it eight times in
quick succession around the crossing. If five reads usually come back
high and suddenly only two do, we have a candidate flash.

Here are four measurements on a falling voltage. Each digit is one
read of the pin. The space between rows includes the time it takes
to charge the pin again.

```text
                 earlier → later    number of highs
quiet               11111000              5
flash begins        11100000              3
flash ends          11110000              4
quiet               11111000              5
```

There's only one flash here. It started during one measurement and
continued into the next. The counts preserve both how far it moved
the crossing and how long it affected the pin. Keeping only a yes
or no per row would force us to decide immediately whether four was
a signal. [That decision](inference.md#is-four-a-low-count) is much
easier when we have the rest of the packet.

## One measurement, two directions

Call one pass through the [measurement loop](../main/infrared/measure.S)
a **bank**. First drive G5 high. Then let go and choose which internal
resistor, if any, to connect. A pull-down removes charge, a pull-up
replaces some, and leaving the pin open lets the diode do the work.
We can change our choice twice more before reading the pin. Even
when the choice stays the same we issue the register write so each
version takes the same path through the bus. Calibration and reception
run the same loop.

| Start | Middle | Finish | Why |
| --- | --- | --- | --- |
| Open | Open | Open | Ambient alone takes us through the threshold at a useful time. |
| Down | Open | Open | Remove most of the charge before integrating. Let ambient set the final slope. |
| Down | Open | Down | The last pull guarantees a crossing even in darkness. |
| Down | Open | Up | Cross through low and read on the way back. The gentler edge can give more counts per flash. |
| Up | Up or open | Open | Delay discharge under strong background. Release the pull-up to get a definite crossing. |

There is a shorter bank hiding in the first row. When ambient light
can do all the work, clear both pulls **once** before listening.
Each pass needs just the driver, a read to order the store, and release.
With expensive instructions we can now sample a crossing that would
have passed while writing the same load three times.

Why would we ever want a pull-up at the end? At 1.4 V a 35 kΩ
pull-down draws 40 µA. A 55 kΩ pull-up at a rising threshold of
1.9 V supplies only 25.5 µA from a 3.3 V rail. An extra picocoulomb
now takes about 39 ns to replace, compared with the 25 ns it took to
remove. We can use the slower of the two crossings on each board.

For a falling edge, more light means an earlier crossing. For a rising
edge it means a later one. **Both give fewer high reads.** This makes
the same evidence useful to the reader on every instrument. To follow
a change in background we move the reads earlier on a falling edge
or later on a rising edge to recover highs.

Record the count in four bits and the low twelve bits of the CPU
cycle counter in the rest of a halfword. A 32 KiB ring holds 16,384
banks. Computing the count, timestamp and next alignment occupies
time we wanted to spend recharging anyway. We finish the previous
record and choose the next read delay while the diode integrates.
There is no queue of unfinished work to drain at the end of a flash.

### Reading fast enough

The [GPIO matrix](../main/infrared/receive.c) makes the count cheap.
CPU 0 reserves the low four dedicated inputs, connects bit zero to G5
and ties bits one through three low. Add all eight words, then mask
once. The sum in the low nibble is at most eight and no activity on
the other channels can carry down. The seven instructions saved here
pay for part of the trigger.

The ESP32-S3 uses an Xtensa LX7 processor. A dedicated GPIO input
connects directly to the processor. Reading it avoids the trip across
the slower peripheral bus needed for changing a pull.

How fast can consecutive reads be? The [S3 technical reference
manual](../SOURCES.md#board) describes the dedicated input path in
sections 1.5.2.2, 1.7 and 6.4.2–3. The firmware bypasses both input
synchronizers. Table 1.7-2 places both the use of GPIO_IN and the definition of the
destination register in stage E. Consecutive reads target distinct
registers. There is no operand dependency to stall them. This and
[Espressif's dedicated GPIO interface](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/api-reference/peripherals/dedic_gpio.html)
are good reasons to start at one read per CPU cycle. In the compiled
`ir_measure` the eight 3-byte reads occupy 24 contiguous bytes of
IRAM. At arbitrary alignment this touches at most seven fetch words.
The [configured core](https://github.com/espressif/esp-idf/blob/fcae32885b0296b32044cb99ecbdc50d98dddb83/components/xtensa/esp32s3/include/xtensa/config/core-isa.h)
fetches four bytes at a time. Sustaining one instruction per cycle
through that straight run fits both fetch bandwidth and dependencies.
The loop exit and the register writes have separate costs.

A fixed delay from the pad to stage E moves the crossing that calibration finds.
A change in delay between banks moves the crossing **after** calibration.
The [timing checks](../sim/README.md#checking-the-sampler) also try
two cycles per instruction. This stretches both the interval between
reads and the time we spend blind during recharge.

## Calibrating a new instrument

[Calibration](../main/infrared/aim.c) asks the very same loop for ten
banks. Discard the first two, compare the rest in pairs four banks apart
and take the higher count of each pair. At ordinary cadence a lone
flash can reduce only one member of a pair. Four surviving readings
give us the center and spread. The first two questions differ only
by 72 loop iterations, so we can separate the cost of waiting one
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
The [circuit calculation](checks/optics/circuit.c) gives 1.216–2.089 V over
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

For example, a diode with a response of 0.032 µA per µW/cm² collects
0.35 pC in 0.6 µs of our dim flash. On 12 pF that's 29 mV.
If a delay step costs 5 mV, spacing the reads three steps apart buys
less than two counts. At two steps we get almost three. Both settings
can look perfectly steady in quiet light. Only one reliably clears
a two-count threshold for that dose.

[The search](../main/infrared/aim.c) trades time under one load for
time under another. This moves the crossing while keeping the overall
period nearly fixed. Once it falls among the reads, the count tells us
how far to shift them to put it near five. A rising measurement needs
one more precaution. First discharge past the falling threshold. The
pin remembers its last state between the two thresholds. An apparent
return that never went low may stay high for the entire next bank.

## Finding a fraction of a read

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

The same idea works in bright light with a different control.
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

## Leaving room to follow the light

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
spread, allow for a 50% increase in current. That brings the reserve to
$(1-1/1.5) × 2/3 = 2/9$. This can favor reading on the return.

During an exchange the firmware can [check quiet](../main/infrared/aim.c)
before each send. Consider a lamp that adds 0.8 µA during a 1 µs
exposure. At 4 µA the extra 0.8 pC takes 200 ns to discharge. Aim for
that much room on a falling open slope. With a 35 µA pull the same
charge takes just 23 ns. Here it pays to spend more of the pull early
and leave time for a weak flash to accumulate.

During a listen only the last delay changes. Four consecutive counts
below four call for one step toward more highs. A seven or eight
calls for a step toward fewer. A single flash can take highs away,
so a low count deserves patience. It cannot add one.

The [shadow check](checks/radio.c) exercises this distinction. On a
396-cycle bank a moving shadow can advance the crossing by 76 cycles
over a 51 ms wait. Following it leaves a 320-cycle period, still
1.33 µs between measurements. The available travel follows from
the measured time per instruction and the period limits below.

## Why the bus phase matters

The 240 MHz CPU can issue a store at any of three phases of the
80 MHz peripheral bus. A pull-down that runs for one extra bus tick
at 35 µA removes 0.44 pC. That's more than the dim flash in our
spacing example. CPU timestamps can be perfectly regular while one
store lands on the far side of the bus edge.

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
The [independent LX7 comparison](../sim/src/optical/schedule.rs) checks the writes,
reads, timestamps, branch out of the loop and time of return. It
also checks the first bank, which has no preceding count to store.

Run `sim/run --service contrast` to compare the predicted cadence
with the [timestamps from compiled firmware](../sim/src/optical/timing.rs).
A change that calibration absorbs could otherwise pass a packet test.

### Why the timestamps alone are insufficient

Suppose a pull-down removes exactly as much charge in one bus tick
as a weak flash supplies in extra photocurrent over a whole exposure.
With the pulse alone the crossing advances. Delay the pull-down by
one tick on that particular exposure as well and it moves back.
A CPU timestamp taken at the register store can be identical in the
two cases. Even every subsequent read can agree. Controlling the
relative timing of our own actions removes a whole class of
explanations that the decoder could never separate.

## Deciding when to save a packet

A valley two counts deep relative to readings three banks either side
is a candidate flash. A single switching edge can make one too.
Keep collecting at the same cadence. A second valley **4.27–95.29 µs**
later starts or extends a 400 µs timer. This separates multiple views
of one flash from consecutive flashes. Even a run of `ff` gives a
start every 86.81 µs on a continuous 115,200 baud transmitter. All
three discovery headers start with several flashes.

In the [assembly](../main/infrared/measure.S) this interval check
requires just one comparison. Scale the elapsed time by three and
subtract three times the minimum delay of 1,024 cycles. If the result
is negative it wraps to a large unsigned number. The valid range
fits in the low sixteen bits. At 240 MHz the test becomes
$3\Delta t - 3072 < 2^{16}$ with $\Delta t$ in cycles. At 125 µs
between electrical dips the sampler simply keeps searching. Without
the upper bound they could hold the sampler in a fictitious message
right through a real probe.

Protect 512 earlier banks at confirmation. A train can start with
several weaker characters. The [reader](../main/infrared/read.c)
recovers the preceding valley directly from those counts. Until then the
circular buffer keeps only the recent past.

[The timing limits](../main/infrared/radio.h) give a useful check on
both ends of the design. At the shortest period of 204 cycles,
allowing a bus clock of rounding, the space after confirmation holds

$$
(16384-512) \times 201 / 240 = 13292.8\ \mathrm{µs}.
$$

A continuous 144-byte reply at 2,125 cycles per bit takes 12,750 µs.
Add the 400 µs closing gap and it still fits. The longest period of
468 cycles comes from the [precision needed to tell adjacent bits
apart](inference.md#borrow-the-clock-for-one-byte).

### A weak signal can keep missing in the same place

A wire byte of `ff` has a single flash, at its start. Send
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
timer. This is why the [qualification](qualification.md)
varies clock and arrival as well as power. Triggering on every
one-count dip instead would let ordinary switching noise occupy
the receiver just as a real reply arrives.

## Why this measurement?

A voltage reading would give us more than one bit. Would it tell us
more about the message? The S3 [continuous ADC driver](https://github.com/espressif/esp-idf/blob/v5.5.1/components/esp_adc/adc_continuous.c#L473)
[limits the rate](https://github.com/espressif/esp-idf/blob/v5.5.1/components/soc/esp32s3/include/soc/soc_caps.h#L119)
to 83,333 samples/s, about 12 µs apart. A bit lasts 8.68 µs.
Float the diode for 11.75 µs between a recharge and a voltage reading.
Two possible 1.6 µs flashes in adjacent slots can each fit completely
inside that interval. With no other load and equal pulse charge,
[the final voltage](node.md#why-the-threshold-can-cancel) is identical
even with an ideal converter. We need to preserve *when* light fell.

One can also choose a sampling period to exploit the message clock.
At 240 MHz and 115,200 baud, 625 CPU cycles give exactly 10/3
measurements per bit. The data bits visit just three phases of this
grid. Start bits are ten slots apart, so the next two starts visit
both of the other phases. A run of three characters could teach us
which signatures to expect from every subsequent flash.

The catch is how quickly a clock error moves those signatures.
One part per million shifts the 27th slot by just 0.05625 cycles.
Near a read boundary that's enough to gain or lose a count. A longer
message accumulates more error. We use the regularity of the **local**
bus to hold the instrument steady, sample often enough to catch a
flash at several positions, and let the sender give us a fresh time
reference with every byte.

[Next · Reading the bytes](inference.md)
