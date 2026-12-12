# What can the original peers tell us?

[Experiments and commands](README.md) · [Candidate parts](../docs/hardware/peers.md#what-is-u5) ·
[Game behavior](../docs/protocol.md) · [Sources](../SOURCES.md#original-equipment-and-software)

The [original-pair standard](standard.md) uses a KOI-6002A(E) walker
with another A(E) walker or a KOI-6713BT cartridge.
At 5 cm, facing each other with unit transmission, the simulated walkers
complete a trade for all four pairings of KOI-6002A(E) and the earlier KOI-6002A.
The tests check session tokens, both stored records and both gifts.
They exercise ideal background rejection and a filtered receiver,
including opposing ±0.87% serial clock offsets in the filtered case.
This establishes a result for the tested hypotheses. The same models
disagree about weaker signals and fast replies.

## Which input levels constrain the answer?

| Independent choice at each end | Intensity | Optical width | Low input | High input | Recovery |
| --- | ---: | ---: | ---: | ---: | ---: |
| KOI-6002A(E) | 3.6 mW/sr | 1.7 µs | — | ≥9 µW/cm² assumed | 60 typical / 200 µs maximum |
| KOI-6713BT | 3.6 mW/sr | 1.9 µs | — | ≥9 µW/cm² assumed | 60 typical / 200 µs maximum |
| KOI-6002A (2011 typical) | 3.6 mW/sr | 1.7 µs | — | ≥9 µW/cm² assumed | 100 µs typical / 150 µs maximum |
| HSDL-3208 comparison | 8 mW/sr | 1.6 µs | ≤1 µW/cm² | ≥8.1 µW/cm² | 70 µs typical |

A dash means there is no separate specified rejection level in the
candidate sheet. Keep the HSDL low test local to HSDL. For the KOI
comparison everything required at 9 can be tested directly, and a
weaker signal can be evaluated against both responses below.

HSDL-3208 pp. 4–5 give high-power intensity at 50 mA and 25 °C and
width at 1.6 µs TXD. Its input limits apply to qualifying in-band
signals. The Kodenshi sheets give width for a 1.63 µs
test pulse. For each we borrow the intensity and high input from the
[IrPHY v1.4](../SOURCES.md#interfaces) low-power limits in tables 3–4. All scenarios flag signal levels above
500,000 µW/cm² as outside the comparison. None establishes gain for
the [Stick's 940 nm source](README.md#what-g46-must-deliver).

The [independent tests](../tests/optics/receiver.c) challenge each
receiver with 24 consecutive zero bytes, 1.41 µs optical pulses, both
ends of the high-input interval and the low level where known. They
check RXD pulse counts, bytes and results after subdividing time. Passing
this finite set is weaker than establishing IrPHY compliance.

- **Shared result.** All seven tested responses pass those probes. HSDL
  scenarios use instantaneous decisions at 1.1 and 8.1 µW/cm² or a
  filtered decision at 4.05. KOI uses 9 instantaneous or 4.5 filtered.
- **Depends on the receiver.** At 5 µW/cm² an instantaneous decision at
  2 accepts the dense signal and one at 8.1 misses it. Both decisions
  lie within the HSDL transition interval. Even a perfect inverse-square
  path gives a limiting distance ratio approaching $\sqrt{8.1}$ across
  that interval for a fixed source. This is sensitivity to an input,
  with no information about the population distribution.
- **Use the overlap.** Start with the [finished-port comparison](standard.md#two-ways-to-account-for-loss).
  Keep tail results for each receiver separately. For instance, a filtered
  receiver accepting a weaker pulse is evidence for that alternative
  even if the direct receiver misses it.

[Path geometry](light.c) separates distance, projection and throughput.
A hypothetical 5.1 mm lateral offset at 5 cm changes 320 to about
315 µW/cm² from distance and projection alone. Lens spacing needn't
equal misalignment. At 1 cm the same offset is about 27° off axis,
outside the ±15° reference cone. Directional intensity and window losses
then matter much more than this calculation can establish.

## How does background light enter?

The [optical front end](peer.c) accepts summed piecewise-linear light.
Steady illumination is already present when the receiver settles.
A change in illumination is a separate input. The ideal comparison
rejects the steady component exactly. The second uses the difference
of two unity-gain low-pass responses with 1.5 and 250 kHz corners from
IrPHY Appendix B.4.2, table 8. For each ramp integrate both states
analytically, locate any internal extremum, then search the rising
interval for a crossing. A step can cause a pulse even when the response
at both ends of a long interval is below threshold.

The same **example** gives 17.2 nA per µW/cm² and 0.244 nA receiver
noise. Add the sunlight shot noise in quadrature using $2q I B$ for its
variance and $B≈π f_{high}/2$ for the dominant pole. At 490 µW/cm²
this reproduces about 1.05 nA RMS. Varying the filtered HSDL decision
by three such RMS units in either direction changes the number of edges
at 5 µW/cm² while preserving the high and low examples. This perturbation
has no assigned probability. We have no calibrated noise or gain-control
model for either part.

A 0–0.3 µW/cm² square wave alone produces no filtered crossings at
the tested frequencies from 20 to 200 kHz. This is an **at-port**
experiment. IrPHY A.1 specifies that level on a horizontal surface.
[Illumination and orientation](../docs/hardware/infrared.md#operating-conditions)
are necessary to relate the two. Neither this result nor ideal rejection
of steady background establishes performance in a named room or outdoors.

## Which side acts next?

The [scheduler](../tests/peers/world.c) advances both endpoints to the
next light boundary, serial completion, foreground action, or equipment
state change. A bound of nine bit times also prevents an unseen new
frame completing inside an interval. A device sees the other emitter
plus local interference. It cannot receive during its own send.
Afterward compare full suppression with [gradual recovery](standard.md#what-changes-the-answer). No turn list, expected byte count or incoming packet boundary
schedules a reply. The original task can block during backoff or a send
while its serial register continues to receive.

- Serialize masked bytes in 8N1 with pulses for zeros. Use trapezoids
  with width at half height. H8 figure 14.16 draws
  pulses within slots. Test both immediate onset and a 3.5 µs shift.
  A receiver crossing starts an active-low 1–4 µs RXD pulse. Suppress
  retriggering during that interval.
- The [serial model](serial.c) uses H8 §§14.4.4, 14.6.2, 14.8.4 and
  table 14.11. Invert RXD, recognize short pulses and align the start
  to a 16× clock or keep continuous edge time. Nearest-slot assignment
  and latching at the stop sample (9.5 bits) are hypotheses about the
  IrDA conversion. A framing error can update RDR without setting RDRF.
  Overrun retains the unread byte. Errors block reception until cleared.
  The cartridge uses the same timing approximation with immediate reads.
- The walker services a pending byte at the next local simulation unit
  and polls on watch edges. A packet send blocks through the modeled
  character end and two watch edges, then drains pending data. Execution
  and EEPROM costs, startup, self-echo and precise TEND timing remain open.

**Which Kodenshi timing matters?** The [turnaround test](../tests/peers/physical.c)
starts the second walker 1 ms later. The first reply starts 133.898 µs
after the probe character ends. Under hard blanking, 60 or 100 µs
recovery allows F8. At 150 or 200 µs the receiver misses the start.
At a 986 µs stagger a 3.5 µs shift of the reply pulses changes the
150 µs outcome.

**When does recovery begin?** The scheduler counts from the end of
the stop bit. For the 0x56 probe, the last optical pulse ends 15.64 µs
earlier with the A settings. Counting 150 µs from that pulse instead
allows the acknowledgement at a 986 µs stagger even without shifting
the reply. At 1 ms it still misses. [IrPHY table 4 and accompanying
text](../SOURCES.md#interfaces) concern recovery of specified sensitivity.
A strong signal may be detectable earlier. Neither timing convention
establishes when these modules actually suppress RXD.

The timing comparisons use 0.05 µs rise and 0.1 µs fall for A(E) and BT,
1.7 and 1.9 µs widths respectively, and 60 µs typical recovery. Treat
the tabulated edge times as full linear ramps. HSDL retains symmetric
0.4 µs ramps. IrPHY defines edges between 10% and 90%. Reading a
Kodenshi maximum that way extends a linear ramp by 25%, e.g. from
0.60 to 0.75 µs. For a trapezoid of fixed peak and half-height width,
the extra area outside that width exactly replaces what was lost
inside. The total charge at constant responsivity is invariant. A
partial exposure can still change. At each candidate's shortest width
and the 9 µW/cm² reference on 490 steady background, the [dense train
test](../tests/optics/receiver.c) retains all 216 pulses and 24 bytes
under both conventions for the responses tested here.

The 2011 ordinary A uses 0.02 µs typical ramps and 1.7 µs width.
Its typical 100 µs latency equals the older maximum. Exercise 1.6 and
1.9 µs widths with 0.6 µs ramps in both trade roles and with the BT.
The [serial tests](../tests/optics/receiver.c) sweep all bytes in both
clock directions for the A, A(E) and BT at their own short, typical
and long widths. Holding the same conditional low-power levels fixed
isolates timing. A and A(E) complete
trades in both orders. Both also exercise the cartridge with the shared
6713B/BT timing. The buffered refusal and partial-read results hold
at RXD widths of 1.4, 2.2, 3 and 4 µs (BT maximum 3, B maximum 4).
These settings do not reproduce the vendor distance tests.

**Does the last byte matter?** In the [cartridge test](../tests/peers/physical.c)
the A(E) acknowledgement starts 127.33 µs after the end of FA. With
200 µs of hard blanking from the last pulse, only wire endings FE and
FF of the 256 tested leave enough darkness to link at this phase.
Counting from the stop bit loses even FF. The experiment varies the
token's high byte, polls at 4 and 8 ms and groups the entire reply
with a 1 ms pause threshold even if bytes go missing. This isolates
recovery from queue behavior. It gives no failure rate for real units.

**Three other changes reverse an outcome in these experiments.**

1. With probes staggered by 160 µs, changing recovery from 70 to 100 µs
   suppresses the answer. At 155 µs with 70 µs recovery, moving pulses
   3.5 µs later allows the answer. Recovery starts at character end here.
2. At a 1 ms stagger, one extra pulse in a data-one slot prevents the
   normal answer despite unchanged transmitter bytes.
3. Simultaneous starters miss both first probes. With seeds from IDs 1
   and 2 both can hold a probe through backoff and both are awaiting an
   acknowledgement at 800 ms. With IDs 1 and 22, the latter draws zero
   backoff. Equal watch rates and a 0.01% faster second watch still leave
   both unfinished at 800 ms. At +0.1% the probe arrives before the other
   timeout and both earn gifts. The clock offsets test sensitivity. They give no
   estimate of oscillator tolerance or retry frequency.

## When does the cartridge make data available?

[Cartridge evidence](../docs/hardware/peers.md#a-byte-we-can-follow-on-both-sides) ·
[Controller and clock experiments](../tests/peers/physical.c)

The leading hypothesis exposes a packet only after a pause. Try 150 µs
since the last byte completion and a 4 ms worker interval with zero
SPI costs. At 12, 16 and 20 ms the game reads **0, 0, 112** bytes.
Giving it every available prefix instead yields **36, 46, 30** and
three checksum errors. All 121 received bytes through the status
response match across experiments. Charging 8 µs per SPI byte separately
also permits the buffered refusal. The model snapshots the count on
each poll, queues a second write behind the first and assumes uninterrupted
UART service while reading. Multiple unread packets, SPI contention,
controller scheduling and the actual pause duration remain open.

For the [36 and F4 writes](../docs/protocol.md#what-the-game-asks-the-walker-to-save),
let $r$ be the phase of the last 36 byte read in walker simulation units.
Dispatch is due in $5×225-r$ units. The next byte takes 640 units after
the gap and wins a tie. The first whole-unit gap giving separate handling
is $486-r$. Testing both sides at every phase with continuous edge timing
gives **35.54–65.92 µs**. The short side joins the writes and fails the
checksum. The long side gives a clean refusal. For this scheduler any
integer gap below 262 units merges at every phase and 486 or more
separates at every phase within the reply deadline. Only the intervening
224 gaps need a phase decision. The 100 µs reference is safely above
this transition. Preserve the merged outcome when testing a cartridge
that queues the writes back to back.
