# Other ways of asking the same question

A useful comparison gives the alternative something it is unusually
good at. Test the winning circumstance, then change the part of the
world that made it easy.

## The attraction of 625 cycles

At 240 MHz the [nominal walker bit](../docs/hardware/peers.md#walker-clocks)
lasts $T=6250/3$ cycles. Write $T/G=m/n$ in lowest terms. Consecutive
8N1 starts visit $n/\gcd(n,10)$ phases. The stop is exactly nine bits
after the start, so they share a phase when $n$ divides nine.

| Cycles | Readings per bit | Distinct start phases | Gates to stop |
| ---: | ---: | ---: | ---: |
| 600 | 125/36 | 18 of 36 | 31.25 |
| 625 | 10/3 | 3 of 3 | 30 |
| 375 | 50/9 | 9 of 9 | 50 |
| 250 | 25/3 | 3 of 3 | 75 |

At 625, seeing three successive starts teaches us how to see a flash
at every data phase. At the exact clock, three isolated one-count drops
at readings 1, 34 and 68 settle an entire string of FF bytes. After
one, two and three characters the first byte's possible extra flashes
have masks DB, 92 and 00. Erase reading 11 and bit 2 remains open.
A stop is a required blank. Its alignment alone proves no visibility.

On unit B, begin ten reads 60 cycles after pull onset. Release every
625 cycles. Send `FF FF FF` or `FF FF BF` at 5 µW/cm² starting at cycle
488. The extra flash in slot 27 is exactly 90 gates after the start at
nominal baud. It changes reading 91. Shorten both messages' bit periods
by one part per million. The extra flash moves just 0.05625 cycles
earlier and **all 100 counts agree** between messages. Both have three
drops, at 1, 34 and 67. Insisting on the exact clock now gives a unique
wrong answer for the second message.

That is a discontinuity at a constructed boundary. I'd spend the
precision on controlling our own edges and let the [clock fit](inference.md)
range over the sender. Run `infrared/run cadence`.

## Could the reader choose the next action?

Give a controller the circuit, an 80 MHz timer, and a 50 ns response
to both edges. On A, pull up through 45 kΩ from 1.55 to 1.75 V.
Float until the next fall or a timeout, then pull down if needed.
For every remaining byte and arrival hypothesis the [planner](studies/feedback.c)
tries timeouts 0–12 µs every half microsecond and chooses the one
separating the most unlike bytes per elapsed tick. Stop by 100 µs.

At 0.3 µA with either 2.25 or 9 µW/cm² the planner separates **all
4096** possibilities (256 bytes, starts at 4 through 11 µs, two powers).
Move every launch halfway between training points. It gets 1050 right,
60 wrong and has no branch for 2474. I'd use the planner to find
informative questions. Its list of surviving senders is too brittle
for decisions. Run `infrared/run feedback`.

## A clock that remembers

With the matrix returning an inverted input to an open-drain output,
a pull-up would charge the diode until the output sinks current, then
release it as the voltage falls. Grant that loop a 5 ns delay each way,
18 Ω sink, the same thresholds and 45 kΩ pull-up as above. A new cycle
begins whenever the last one ends. A delay from light **persists as
phase** long after the charge is replaced.

Quiet cycles last about 316 ns. A single 9 µW/cm² A(E) pulse stretches
any one by at most 3.03 ns but delays the last edge of 24 by about 16 ns.
Even if we miss the middle eight rises but know their count, all 1536
combinations of 24 arrival offsets and 64 timer phases contradict a
quiet oscillator. For two rising timestamps separated by d whole ticks
and n periods, intersect the open intervals ((d−1)/n, (d+1)/n).
The catch is preserving the cycle count and a repeatable feedback
delay in the actual routing. [Try the ideal circuit](studies/oscillator.c)
with `infrared/run oscillator`.

## Ask a second question in darkness

Take circuit A in darkness with ideal recharge, a 45 kΩ weak pull-up
and a falling threshold of 1.645 V. Use 240 MHz cycles. Float for 12,
pull down for 27, pull up for 24, pull down again and read after 33.
Repeat every 147 cycles. Start a 4.5 µW/cm² A(E) flash ten cycles after release.

- Send `FF`. The start hits three times.
- Send `FE`. Give the start the same light and the first data pulse
  a 3.6 µW/cm², 1.5 µs flash with 0.1/0.15 µs ramps. The **entire 512-bit record**
  is identical. The conditional reader confidently returns `FF` twice.
  Here a short pulse has no common visible interval with the start.
- Keep the incident light fixed and add 60 cycles of float to each
  measurement. The records differ. This costs opportunities to sample.
- Instead raise the threshold just 1 mV. The same quiet search selects
  the same original setting. Now the reader gets `FE` right.

For that pair try 12 cycles floating, 48 down, 27 up, then 22 down
to the read. The answers differ even without light. With 0.25 ns
integration steps the observer sees +0.400 and −0.600 mV relative to threshold.
A single pull with arbitrary extra float has [no such fine control](measurement.md#place-the-boundary)
in ideal darkness. The weak pull-up puts charge back in proportion to
how far the voltage has already fallen. Its effect depends on *when*
we turn it on.

Sweep each of A and B ±16 mV in 1 mV steps, zero background, ideal
recharge. Record the last high tick under a single pull. Then record
it for each combination of 12 through 48 cycles in steps of three
for the first pull-down and pull-up. The plain probe distinguishes
**two** groups on A and **three** on B. The 169 shaped probes together
distinguish all 33 settings on each. For each neighboring pair the
observer finds at least one probe with over 0.25 mV clearance on
both sides. The successful probe depends on the pair.

This is why I like changing the **order** of electrical actions when
the usual float has no effect. Even all those questions in darkness
leave the diode's light gain free. Run `infrared/run edges`.

## Can we settle one blank without proving every phase?

The [single-character reader](reader/edges.c) assumes an intact grid,
a shared response interval [L,R], optional extensions a on the left and b
on the right, one hit run per visible pulse and occupied offsets within
600 cycles of their slot reference. It tests possible earlier starts
before accepting the first visible run as a start.

For first and last hit times S and E relative to that pulse, the quiet
neighbors and the two hits imply

    S − G < L ≤ S + a
    E − b ≤ R < E + G

A run of n hits therefore establishes at least (n−1)G − a − b cycles
of common response. A width of G covers every phase. We can do better
by combining runs, or by asking only about slots where light could
actually have arrived.

Date runs relative to the first. Round first-hit differences to the
nearest nominal slot. Over eight bits, clock error costs at most 300
cycles and the leading edge costs less than G+a. Keep their sum below
half a bit. At the supported cadences different pulses have at least
one quiet sample between them. Use one unknown period T per 8N1
character, 6250/3 cycles ±1.8%. Intersect the constraints on L and R
across runs to limit T.

For a missing pulse at relative slot k to hide in the open gap from
iG to (i+1)G, **every** observed run j at relative slot h must allow

    iG < Sⱼ + (k−h)T + a
    Eⱼ + (k−h)T − b < (i+1)G

Here Sⱼ and Eⱼ are record times relative to the first hit. Intersect
these strict inequalities at one common T. Every endpoint denominator
divides 3,360. A grid twice as fine preserves endpoints and interiors.
A surviving gap is a reason to withhold judgment.

An alternative [burst search](reader/receive.c) works directly with
contacts rather than an edge budget. Run `infrared/run sweep`.

Search one contiguous 8N1 burst of 1–136 bytes after calibration. Assume
every pulse changes exactly the gates released in $(φ+kT,φ+kT+w]$ for
slot $k$, with a common effective span $w$ of 0.25–6 µs. Search nominal
115200 baud and offsets ±0.435% and ±0.87%. Propose one more period by
bracketing both edges of changed runs with adjacent releases and rounding
the slot count between runs. Other clocks can escape the search.

At each period the intervals are disjoint. Slide their left edges back
until one touches a valid release or the calibration boundary. An open
left edge still excludes that contact. Keep the right edges fixed where
possible, then shrink the span to cover the last required hit in each
slot or the minimum span, whichever is larger. No new quiet constraint
is introduced. Thus testing these contacts covers continuous phase and
span for completed strings under this model. Missing gates impose no
constraint. Enforce start and stop bits, retain both values for unseen
data, and require agreement on length and every bit with no pending
continuation. Counts of placements have no probabilistic meaning.

## Other ways to observe G5

- **Voltage.** ESP-IDF v5.5.1
  [caps continuous sampling](https://github.com/espressif/esp-idf/blob/v5.5.1/components/soc/esp32s3/include/soc/soc_caps.h#L119)
  at 83,333 samples/s on S3. The [driver checks that limit](https://github.com/espressif/esp-idf/blob/v5.5.1/components/esp_adc/adc_continuous.c#L473).
  Use 12 µs as a rounded comparison, with 250 ns recharge and the
  ideal charge sharing in [the circuit](physics/node.c). At phase 2/16, start at 77.5 µs.
  Bytes 10 and 20 hex exchange a flash between slots 5 and 6. Both
  possible flashes fit inside 120.25–132 µs. With no load during the
  float they give the same final charge even before quantization.
  Another load, offset or intermediate edge could carry information.
- **Rising edge.** Grant an autonomous open-drain low reset, a 45 kΩ
  pull-up and a perfect 80 MHz edge timer. In the
  [voltage calculation](studies/equality.c) continuous 18 and
  36 µW/cm² during charging delay the crossing by about 5.5 and 11 ns.
  Over one 12.5 ns bin only about 44% and 88% of timer phases change
  code. Locked clocks can repeat the same phase. An RMT receiver
  counts levels from the first edge. It needs wrap or draining for
  long trains and a suitable idle threshold (TRM §37.3.5). This is an
  electrical and quantization experiment. It grants routing and capture.
- **Touch.** A count over charge/discharge cycles (TRM §39.2.6.1)
  can respond to accumulated light. A count alone leaves the order of
  cycles unknown. The touch path, ADC switching and any RMT loopback
  still need independent peripheral models before a firmware claim.
