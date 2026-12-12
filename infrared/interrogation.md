# What should the Stick ask the diode?

Once two histories leave the same electrical state and the same
observations, no later operation can tell them apart if the rest of
the light is identical. The sampler gets to act *before* that happens.

These are two different experiments on the [G5 circuit](../docs/hardware/infrared.md#peer-to-stick).
All optical powers below are in µW/cm² at the diode. Use the [A(E)
waveform](peer.c), 1.7 µs equivalent duration, at nominal baud. Component
values and timing choices are illustrative.

## Let the decoder choose an action

Run `python3 tests/receiver.py --feedback`. The [desktop experiment](../tests/receiver/feedback.c)
retains charge continuously. The only observations are when the input
falls and when it rises. There is no periodic reset, read group or flash
detector. Allow unlimited computation between events.

Begin at a detected fall at 1.55 V. Pull up through 45 kΩ until G5
reads high at 1.75 V, then release. Leave it floating until the next
fall or a chosen timeout. On timeout, engage a 45 kΩ pull-down until
the input falls. Repeat. Observe at 80 MHz. Each detected transition
takes another 50 ns to change the load, including that first rise.
Keep integrating through every delay. These are hypothetical controls.
The S3 documentation doesn't establish those trip points or reaction
times. Use [unit A's capacitance and gain](discovery.md#a-reset-can-reveal-timing)
and vary the steady discharge current.

Consider all 256 bytes starting at 4 through 11 µs in 1 µs steps. The
controller knows the circuit and the set of possible inputs. At every
branch it simulates each surviving possibility under every timeout from
0 to 12 µs in 0.5 µs steps. Choose the timeout separating the most pairs
of **different bytes** per elapsed tick, summed over equally weighted
candidates. The two observed edge times select a branch. Stop when the
surviving bytes agree or at 100 µs. This is a one-step choice over a
finite menu. There is no claim of optimality.

| Steady current | Light | Wait for edges | Force after 5 µs | Force after 10 µs | Choose from observations |
| ---: | ---: | ---: | ---: | ---: | ---: |
| 0 µA | 2.25 | 0 | 206 | 69 | 316 |
| 0 µA | 9 | 8 | 2,048 | 1,274 | 2,048 |
| 0.3 µA | 2.25 | 1,699 | 1,617 | 1,123 | 2,048 |
| 0.4 µA | 2.25 | 2,048 | 2,002 | 2,048 | 2,048 |

Each entry counts histories distinguished from every competing byte
among 2,048 candidates. A little background can help. With no discharge,
a whole byte can pass before the input changes. At 0.4 µA, a complete
2.25 µW/cm² pulse during float removes 0.210 pC and advances a later crossing
by 526 ns. The same charge delivered just before a forced discharge at
about 2 V advances a crossing by roughly 5 ns. The natural ramp gives
time resolution at the expense of control over *when* a reading arrives.

### Which distinctions survive a new arrival time?

At 0.3 µA let the power be either 2.25 or 9 without telling the
controller which. Keep the same decision tree for new arrivals strictly
between the candidate times, 4.5 through 10.5 µs. Route each through the
chosen actions until the tree makes a decision, has no corresponding
branch, or runs out of time. The new arrivals have no vote in the tree.

| Strategy | Distinguished on grid / 4,096 | Correct between points | Wrong | Ambiguous | No branch |
| --- | ---: | ---: | ---: | ---: | ---: |
| Wait for edges | 3,747 | 412 | 10 | 310 | 2,852 |
| Choose from observations | 4,096 | 1,050 | 60 | 0 | 2,474 |

A missing branch can reflect a very informative observation. A wrong
answer proves the tree discarded a real possibility. Use the planner
to discover informative actions. Its stopping rule is unsafe for
reception. Compare [continuous clock inference](phase.md#give-back-the-clock).

There is also a physical limit on this approach. At 0.4 µA let the
first pull-up actually turn off 12.5 ns late with no change to the
recorded command or rise. That adds 0.356 pC relative to floating. An
extra 3.804 µW/cm² pulse starting at 1 µs takes that charge away. Neither path
falls before 4 µs. By then even the **analog charge** is identical.
This constructed ambiguity assumes an unobserved change in delay, a
single-state diode model and no intervening action. A repeatable delay
could instead be learned. More precise edge timestamps alone wouldn't
resolve this case.

## Move the load while the light arrives

Run `python3 tests/receiver.py --shape`. The [second experiment](../tests/receiver/shaping.c)
begins at 3.3 V. During float, equal doses give equal final charge on A.
During a resistive discharge, a small extra removal of charge $dQ$ at
voltage $V$ advances the remaining trajectory by approximately $R\,dQ/V$.
This follows by dividing by the instantaneous discharge current. The
capacitance curve determines when we reach $V$. It cancels from this
local conversion. With a background current, use the total discharge
current in the denominator.

Split 45 cycles of pull-down into 27 and 18 cycles. Start ten reads
at 4.5 µs, one 240 MHz cycle apart. Send the same flash at 0.30 or
2.55 µs. At power 9, both charge and voltage integrations give these
counts of initial high reads.

| First 27 cycles | Early flash | Late flash |
| --- | ---: | ---: |
| Before both | 4 | 4 |
| Between them | 5 | 4 |
| After both | 5 | 5 |

The operation in the middle preserves order that a single final pull
loses. The one at the front gives both pulses more influence. One count
can also be a change in intensity. The experiment holds intensity fixed.

### How much margin reaches the input?

Release every 600 cycles and read from cycle 548. Start the early pull
at cycle 12. Find the shortest final pull giving at most eight high
reads in quiet. Use the maximum of [four consecutive gates](phase.md#learning-quiet-while-receiving)
at each step. Six steps take 60 µs. On A and B a byte of zeros already
starting at 32 different offsets gave the same settings as silence.
That establishes the setting only. Some incoming data may have been
lost during adjustment.

At power 9, move one flash across 200 evenly spaced arrival phases.
Count a distinction when at least one of the two affected gates drops.
For a common error require a distinction for every fixed final-pull
offset of −1, 0 or +1 cycle. For varying error require a lit reading
strictly below every possible quiet reading even in its least favorable
timing. Keep the early pull fixed.

| Unit | Early + final cycles | At least two counts, ideal timing | Common error | Varying error |
| --- | ---: | ---: | ---: | ---: |
| A | 0 + 45 | 179 | 200 | 82 |
| A | 27 + 18 | 200 | 200 | 149 |
| B | 0 + 60 | 77 | 200 | 0 |
| B | 27 + 33 | 200 | 200 | 110 |

Now vary **both** pull durations independently by up to one cycle
each, including between neighboring gates. At the 27-cycle split,
zero phases on either unit retain that strict distinction at power 9.
Instead let one pull gain exactly the cycle the other loses, even if
the change varies between gates. All 200 retain the distinction on
both units. Without background or signal, the total time under the
same pull determines the endpoint exactly. With light, where we spend
that time matters too.

These are different uncertainty models. The independent case permits
twice the total error. Zero means that quiet and illuminated ranges
overlap under this test. It doesn't say all information has gone.
At 240 MHz, writes 27 cycles apart meet the same phase of an 80 MHz
clock. Rounding both to the next bus tick would preserve the interval.
A stall between writes needn't. Use the single pull as the engineering
starting point until the receiver can establish or observe that timing
relationship.

More early pull can also lose sensitivity at a [quiet transition](phase.md#let-the-quiet-readings-choose-the-exposure).
At power 2.25 on B, moving from 27 + 33 to 36 + 23 changed one-count
visibility from 200 phases to zero. These calculations grant full
recharge, no switching charge and stable light. The [compiled version](g5.md#keeping-the-bits)
uses finite recharge and a different capacitance curve.

## Can a reading date its own pull?

A bus tick spans three CPU cycles at 80 and 240 MHz. Suppose a pull
can start zero, one or two **bus ticks** late while the reads stay put.
Place the quiet crossing at count three for an on-time pull. If delay
simply translates the quiet crossing, the possible quiet counts are
**3, 6 and 9**. A count of five excludes quiet even though it's above
the lowest quiet count. A drop from six to three can hide completely.

### Learn the remainder during traffic

Use the [packed LX7 loop](g5.md#keeping-the-bits) with one pull,
600 cycles per gate and nine cycles per register write. The
[probe](../sim/examples/g5.rs) uses a quiet run to place the ten reads.
After that, infer the quiet remainder modulo three from the lit run alone.

- From release to the last read takes 557 cycles. Grant a complete
  reset and at most 624 cycles of light per flash (2.6 µs including
  ramps). A flash can affect gates over a span of at most 1,181 cycles,
  less than two gate periods. With [minimum spacing](phase.md#learning-quiet-while-receiving)
  of 12,275/6 cycles, distinct flashes can't affect adjacent gates.
  **Every three consecutive readings include at least one quiet one.**
- In each triple list the remainders of counts one through nine.
  Exclude zero and ten because we required all quiet crossings to fit
  inside the reads. Intersect the lists across triples. Keep every
  remaining possibility. A single all-quiet triple suffices. Even with
  a flash in every data bit, the stop bit leaves more than four gate
  periods clear between the last possible influence and the next.
  A majority vote over five gates can fail with two flashes.
- This calculation assumes stable electrical response, a fixed read
  clock and one source. The compiled run uses finite recharge. Check
  the inferred remainder against a separate dark run with identical
  delays. Repeating delays of 0, 1, 2 **CPU cycles** instead leave all
  three possibilities open in darkness. An occasional one-CPU-cycle
  shift can still masquerade as light.

Delay only the electrical pull by 0, 3, 6 CPU cycles in rotation.
Keep instruction times fixed. Start 54 consecutive FF characters at
1 µs, covering the 18 nominal start alignments at each position in
the rotation. The inference gets no rotation schedule. With that
schedule an observer could use the actual quiet count for each gate.
Every flash changed at least one count relative to that control.

| Power | Gates until one remainder | Flashes excluding quiet / 54 |
| ---: | ---: | ---: |
| 2.25 | 4 | 54 |
| 4.5 | 4 | 54 |
| 9 | 3 | 38 |
| 12 | 3 | 54 |
| 18 | 3 | 44 |
| 36 | 5 | 54 |

With 54 characters of 00 at power 2.25, the program recorded
**2, 6, 9, 2, 5** in one window. Three readings vote for remainder
two. Each triple permits both zero and two. After 32 gates the
intersection from the start of the burst leaves only the correct zero.
Reinterpreting the initial gates then gives 486 distinctions in 486
flashes. At power 9 the result falls to 342 of 486. The score counts
flashes with at least one incompatible reading. It says nothing about
framing or successful byte decisions.

### An entire byte can look identical

In the same program start one character at 1.8 µs at power 9. Delay
only the fifth pull by one bus tick. That gate covers data bit zero.

| Wire byte | On time | 12.5 ns late |
| --- | ---: | ---: |
| FF | 3 | 6 |
| FE | 0 | 3 |

**On-time FF and delayed FE match across all 84 published records**,
including all ten bits and both timestamps in each. This ambiguity
exists before reducing the observations modulo three. It requires
the unobserved delay to be possible. The experiment imposes it in
the circuit model and makes no claim about its prevalence on an S3.

### What would a second timestamp buy?

Run `python3 tests/receiver.py --shape`. Return to the [ideal resets](#how-much-margin-reaches-the-input)
on A and B. Place the single pull 50 and 65 cycles before the reads
respectively. Enumerate delays independently for each gate and each
hypothesis. Compare the full sets of possible quiet and lit readings.
Count an arrival phase if either gate has disjoint sets. Add a
hypothetical marker giving the bus tick of pull onset. Compare pairs
of (count, marker) with a fixed clock phase. In the last column allow
all integer delays from zero to six CPU cycles and show the range
over three marker phases.

| Unit, power | Whole bus ticks | With marker | Marker skew ±1 CPU cycle at bin edge | Any CPU tick with marker |
| --- | ---: | ---: | ---: | ---: |
| A, 4.5 | 200 | 200 | 200 | 0 |
| A, 9 | 118 | 200 | 118 | 81–82 |
| B, 9 | 200 | 200 | 200 | 0 |
| B, 18 | 136 | 200 | 136 | 133–134 |

At the center of a three-cycle bin, one cycle of varying skew in
either direction preserves the marker. At the boundary it can move
a reading into the neighboring bin. Changing the allowed pull delays
can matter even more than the precision of the timer.

One candidate is to enable G5 input and pull-down together in
IO_MUX_GPIO5_REG. If the charged pad produces a rising input edge,
MCPWM capture could date it while dedicated reads locate the fall.
See ESP32-S3 [TRM v1.8](../SOURCES.md) §§6.4.3–4 and 36.3.4.
[ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/api-reference/peripherals/gpio.html)
specifies zero for `gpio_get_level` with input disabled. That leaves open
the edge at the capture channel, its skew relative to pull current
and the effect of enabling
the input on stored charge. An already-low pad may produce no edge.
The experiment grants the timestamp. It doesn't emulate that route.

The [Xtensa MEMW instruction](https://www.cadence.com/content/dam/cadence-www/global/en_US/documents/tools/silicon-solutions/compute-ip/isa-summary.pdf#page=490)
orders memory operations. TRM §16.4.3 also uses it to clear the write
buffer. Neither gives a delay from that instruction to current at G5.
The [compiled probe](g5.md) charges time for each store and models
pad action separately. Retiring a barrier in that model cannot
establish their relationship on silicon.

Keep the full readings. A differing remainder can be useful evidence,
but matching quiet cannot certify a blank. Before spending another
peripheral, establish which delays can escape observation at the
write itself.
