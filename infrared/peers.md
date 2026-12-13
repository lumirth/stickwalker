# The clocks inside a conversation

At 115200 bit/s a bit occupies 8.681 µs. A zero gives a short flash, a
one leaves the slot dark. A start zero, eight data bits least significant
first and a stop one use 86.806 µs. The first flash tells us where to
look for the rest. Then the interesting question is when to listen again.

Follow [a byte through both games](../docs/hardware/peers.md#a-byte-we-can-follow-on-both-sides)
or run `infrared/run turns` to follow the light through a trade. The
[comparison](standard.md) begins with a 6002A(E) walker and a 6713BT
cartridge. Replacing either walker with a 6002A still gives both gifts
at 5 cm in all four combinations.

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
signals. The Kodenshi sheets give width for a 1.63 µs test pulse.

Use the low-power port levels from IrPHY tables 3–4 for Kodenshi.
[Why these parts?](../docs/hardware/peers.md#which-kodenshi-sheet-applies)
Compare an instantaneous detector at the high input with a filtered
alternative below. The [component checks](checks/receiver.c) send 24
consecutive zero bytes at the short 1.41 µs pulse limit, subdivide time
and count all 216 RXD pulses. Both detectors can satisfy the same input
examples and disagree at greater distances. A direct HSDL decision of
2 accepts 5 µW/cm², a decision of 8.1 misses it.

## How does background light enter?

The [optical front end](peers/peer.c) accepts summed piecewise-linear light.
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
at 5 µW/cm² while preserving the high and low examples. The filtered
Kodenshi comparison uses the example's decision current of 77.2 nA,
or about **4.5 µW/cm²**. That number happens to be half the specified
high input. It comes from the circuit example independently of that limit.

A 0–0.3 µW/cm² square wave alone produces no filtered crossings at
the tested frequencies from 20 to 200 kHz. This is an **at-port**
experiment. IrPHY A.1 specifies that level on a horizontal surface.
[Illumination and orientation](../docs/hardware/infrared.md#operating-conditions)
are necessary to relate the two.

## Which side acts next?

The [scheduler](bench/session.c) takes the earliest change in light,
serial state or foreground work on either side. The sender has no
receive service during transmission. The other end sees a trapezoid,
specified at half height. Changing a linear edge from a full ramp to
a 10–90% specification lengthens it by 25%. The extra area outside
the half-height width exactly replaces the area lost inside. A short
exposure is sensitive to that change even at constant pulse energy.

The [serial model](peers/serial.c) uses H8 §§14.4.4, 14.6.2, 14.8.4 and
table 14.11. Invert RXD, recognize short pulses and align the start
to a 16× clock or keep continuous edge time. Nearest-slot assignment
and latching at the stop sample (9.5 bits) are hypotheses about the
IrDA conversion. A framing error can update RDR without setting RDRF.
Overrun retains the unread byte. Errors block reception until cleared.
The cartridge uses the same timing approximation with immediate reads.

The walker services bytes on its own clock and polls the foreground
on a 32768 Hz watch. After sending it waits two watch edges and drains
pending data. The [game](../docs/protocol.md#walker-time) decides what
to send. Independently, the [serial front end](peers/serial.c) can
latch another byte while the task waits.

## A storage byte costs one infrared bit

The [foreground](../pokewalker/upstream/src/application/pw_main.c#L519)
uses the low power clock selection. The [bus setup](../pokewalker/upstream/src/application/pw_eeprom_m95512_bus.c)
writes SSMR = 0x86. CKS = 110 gives φ/4 in the
[H8 manual](../SOURCES.md#original-equipment-and-software) §15.3.3.
At φ = 3.6864 MHz that is 921600 bit/s, exactly eight times the
serial rate. One EEPROM byte and one infrared bit each cost 64 units
on the 7.3728 MHz simulation grid.

Follow the [driver](../pokewalker/upstream/src/application/pw_eeprom_m95512_io.c).
Reading N bytes takes N + 5 transfers (status command and response,
read command, two address bytes). Writing takes N + 6 per page including
write enable. Split at 128 bytes. The chip then programs while the CPU
continues. Poll busy on the **next** operation. The [storage model](peers/storage.c)
counts one logical bus operation even when the native port converts a
structure in pieces.

Reading both 104-byte copies of status and their two checksums costs
2 × 109 + 2 × 6 = 230 bytes, or **1.997 ms**. Look at the first request.
For the bulk exchange each direction moves 384 + 320 + 548 = 1252
bytes in 11 chunks. Just the source reads and destination writes cost
at least 2 × (2 × 1252 + 11 × 11) = 5250 bytes or **45.57 ms** on top
of 284.20 ms for 3274 serial characters, before page splits, mirror
operations or waiting for a watch edge.

| 5 cm, 1 ms walker stagger | First request | Link ends | Last local result | HGSS refusal in a separate run |
| --- | ---: | ---: | ---: | ---: |
| RAM control | 1.869 ms | 291.206 ms | 291.206 ms | 20.813 ms |
| SSU transfers | 3.865 ms | 356.574 ms | 462.651 ms | 24.841 ms |
| SSU and 5 ms page programming | 3.865 ms | 369.575 ms | 772.952 ms | 44.830 ms |

The [M95512](../SOURCES.md) write maximum gives the third row. The
two walkers each issue 72 page writes. Most of the **extra** wait
falls after the last reply, when [finalization](../pokewalker/upstream/src/application/pw_friend.c)
shifts the local history. Adding 5 ms per packet gets both the duration
and the available reply time wrong. The local result marks a foreground
return. Programming the last page can outlive it.

## Which pulse starts the recovery clock?

At a 1 ms stagger the reply to the probe begins 133.90 µs after the
character ends. A 100 µs mute passes it and 150 µs hides it. For the
A, the last pulse of 56 ends 15.64 µs before the stop ends. At a 986 µs
stagger counting from that pulse admits the reply even at 150 µs.
A strong signal can also [beat a falling threshold](standard.md#what-changes-the-answer).

The **data itself** can decide this. The cartridge receives a reply
127.33 µs after FA ends. Sweep the final wire byte by changing the
token. With 200 µs of hard blanking from the last pulse, only FE and
FF leave enough darkness at this phase. Count from the stop instead
and both disappear. See [turnaround](turnaround.md) for what we can
learn from our own pulses.

## When does the cartridge make data available?

In the [buffering experiment](bench/physical.c) the worker polls every
4 ms. The same 121 bytes arrive on both runs. Observe the polls after
the request at 8 ms.

| Policy | 12 ms | 16 ms | 20 ms | 24 ms | Game |
| --- | ---: | ---: | ---: | ---: | --- |
| Publish after 150 µs of silence | 0 | 0 | 0 | 112 | Recognizes registration |
| Publish every prefix | 5 | 46 | 46 | 15 | Four checksum errors |

This comparison isolates publication by leaving SPI costs at zero.
Charging 8 µs per byte also works with buffering. For full exchanges,
[price both the bus and library](../docs/protocol.md#the-ds-game-and-the-cartridge).

At the edge of reception a lamp can break one packet into two. What
happens when a second fragment arrives before the worker drains the
first? Use one [184-byte packet store](../docs/hardware/peers.md#a-byte-we-can-follow-on-both-sides).
Once closed, that range stays intact until the DS takes it. Count later
arrivals during that interval or the SPI block as drops. This choice
matters most when a short first fragment passes the game's filter.
Once a linked worker has rejected a checksum, even a queue of later
intact packets would leave the error latched.

In the other direction a **write** boundary can disappear between
the cartridge and the walker's packet timer.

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
