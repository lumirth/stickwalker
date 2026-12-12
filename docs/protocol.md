# What each peer can know

Run `infrared/run peers` offline. It runs two instances of the walker
foreground task with separate RAM and EEPROM, then checks both images. A second
experiment pairs a walker with a small translation of one US HGSS branch.
The byte-level trials below isolate the protocol. The same command runs
[optical trials](../infrared/peers.md) with
the same peer software.

**A successful exchange can still save the wrong bytes.** Two opposite bit
errors in adjacent words of a trainer record survive the original checksum.
Both walkers finish and one stores incorrect history. Separately, losing
the last reply can leave just one gift, even after a retry. Keep acceptance,
correct data and agreement between saves as three separate observations.

## From the first byte to a session

Commands and arguments below are hexadecimal, before transport XOR.
See the walker [packet builder and receiver](../pokewalker/upstream/src/support/ir.c),
[command list](../pokewalker/upstream/include/protocol.h) and the independent
[HGSS sender][send] and [receiver][receive].

1. A walker's `IrBegin` sends the single byte `FC` (`56` on the wire).
   Both walkers probe. The one that hears the other's probe while probing
   answers `FA/02`. The DS normally listens and answers `FA/01`.
2. The probing walker answers either with `F8/02`. Each handshake packet
   carries the **sender's own** four token bytes. The walker starts from
   its PRNG state, the DS from the low word of `OS_GetTick`. Both use the
   bytewise XOR of those two tokens for subsequent packets. The walker
   receiving `F8` requires argument 02. The DS pending branch instead
   passes the argument to the [connection callback][connected], which
   accepts 01 or 02.
3. The sender of `FA` takes the next turn. That walker requests peer status
   with `10`, or the game requests device status with `20` for an ordinary
   walk operation. A probing walker which receives `FA` is called the
   initiator in pw, even though its partner now drives the transfer.

Each packet has command, argument, checksum low then high, four token bytes
and the payload. There is no length field. Sum big-endian byte pairs from
a seed of 2, with zeros in the checksum positions and a zero low byte on
an odd tail. Fold carry into the low 16 bits twice. XOR every byte with
`AA` on the wire. In particular a correct checksum does not bind a word
to its position. The argument can carry address bits in place of a role.

### Walker time

[Clock derivation](hardware/peers.md#walker-clocks) ·
[IrProtocolTick](../pokewalker/upstream/src/support/ir.c#L307-L478)

At 115200 baud a contiguous ten-bit character takes 86.81 µs. A 136-byte
packet takes 11.81 ms. The receiver tests for a pending byte **first**.
Reading one restarts the 16-bit Timer W reference. On an empty poll, take
the difference modulo 65536 at 32768 counts per second.

| Observation | Consequence |
| --- | --- |
| Counts 0–4 | Keep gathering. |
| Counts 5–3200 | Dispatch a nonempty burst. The fifth edge is just over 122 to 153 µs after the last read, depending on phase. |
| Count 3201 or later | Inactivity wins even over a buffered burst. The first such edge is about 97.66–97.69 ms after the reference. |
| A byte pending on that same poll | Read it instead. Byte 137 overflows the receive window. |

After a packet send, pw waits for TEND and two watch counts, then drains a
pending byte. Most handlers refresh the reference at `packetDone`, after
any reply. Single-byte and bad-checksum paths return early and keep the
last byte's time. Commands below `F8` require an established phase and a
matching token. Even a wrong token reaches `packetDone`. Twenty checksum
failures end the session. There is no general minimum-eight-byte check on
the multi-byte path. Short input may use stale fields.

Probing and waiting for `F8` allow 19 more probes. Each expiry draws
`((RandomNext() >> 5) & 15) * 96` extra counts (0–43.95 ms). Expiry 20
ends discovery. No burst gives “no response”. Even a wrong single byte
can change that to “connection error”. A valid `FA` outside probing also
causes jitter and another probe. Established sessions stop on their first
inactivity expiry. There is no automatic resend of a missing page reply.

For a future receiver, budget from the **peer's** reference through the
first complete reply byte. With ideal polling, delivering that byte before
3200 counts elapse avoids the inactivity edge for any phase. Allow for
turnaround and the drain at the other end of the window. The time to infer
a packet boundary, finish decoding, process a command, start transmitting
and serialize one character all consume that budget. The cartridge has a
different boundary.

## Two walkers

[Status and finish](../pokewalker/upstream/src/support/ir.c#L479-L628) ·
[Bulk writes](../pokewalker/upstream/src/support/ir.c#L816-L909) ·
[Reads](../pokewalker/upstream/src/support/ir.c#L1066-L1115) ·
[Friend rewards and history](../pokewalker/upstream/src/application/pw_friend.c)

Call the walker which answered the probe A. In the test its own initial
probe preceded B's arrival. A requests status with `10`, B answers `12`.
Each checks registration, Pokémon presence, matching peer protocol,
the remote firmware compatibility byte and the remote device ID against
history slots 1–10. A known peer can end the exchange with `1C`.

A pushes its icon, name and 548-byte record in chunks of at most 128 bytes.
`02/82` encode address bit 7, the argument gives the high byte. B writes
immediately and returns `04`. A then pulls B's equivalents with `0C`
(address high, low, byte count) and receives `0E` data. Both write slot
zero before either earns a gift. A sends `14` with peer information, B
returns its `14`. A sends `16`. B sends `16` back and finishes locally.
A needs to receive that reply to finish successfully. On completion
`PeerFinalize` awards the gift, shifts history and appends the item diary
entry in the tested inventory state.

| Injected change | A | B |
| --- | --- | --- |
| None | Item, diary, B in slot 1 | Item, diary, A in slot 1 |
| One bit in the first icon write | Times out | Bad checksum, then timeout |
| Opposite bit changes at record offsets 48 and 50 | Success | Success with wrong trainer data in slots 0 and 1 |
| Lose A's first `16` | Staged only, timeout | Staged only, timeout |
| Lose B's final `16` | Staged only, timeout | Item, diary, A in slot 1 |
| Retry that last case with both images intact | Already seen, still no item | Already seen, no duplicate |

The ordinary test takes **53 bursts and 3274 wire bytes** from the first
heard probe. The 384-byte icon, 320-byte name and 548-byte record take
3 + 3 + 5 chunks. Each chunk costs four packets across both directions.
Add two handshake, two status, two peer information and two finish packets
to get 52 headers plus one bare probe. The byte count is
`1 + 52 × 8 + 2 × (104 + 384 + 320 + 548 + 56) + 11 × 3`, including the
three-byte read requests. Serialization alone costs 284.20 ms. With the chosen watch
phase and RAM storage the byte control finishes in 291.26 ms from the
heard probe. [The clocked EEPROM](../infrared/peers.md#a-storage-byte-costs-one-infrared-bit)
moves the last reply and local completion by different amounts.

## What a timeout can tell us

After A sends `16`, two losses in the table above look identical to A.
If the request disappeared, B earned nothing. If only the reply disappeared,
B earned a gift. In both trials A has the staged record, no reward and
no incoming reply before timeout. A cannot infer B's commit from those
observations. A later [history check](../pokewalker/upstream/src/application/pw_friend.c#L342-L372)
compares device IDs across ten slots. It carries no transaction identifier.

This limits what the port can promise. Keep local saves consistent through
interruption and avoid awarding a second gift on retry. Check what new
evidence a retry supplies before telling the player the remote outcome.
The experiment establishes ambiguity at timeout. It leaves open what
a later interaction might resolve.

## The DS game and the cartridge

The [US overlay][setup] starts a worker that locks, polls once, unlocks and
calls `OS_Sleep(4)`. Locking, SPI, callbacks and scheduling add time.
[Initialization][init] drains a range and selects byte waits of 50.
The worker setup reads status twice. If the second result is `AA`, both
byte waits become zero. The separate dummy wait stays at 50. The
[library loops][waits] compare integer `elapsed_ticks * 64000 / 33514`
against the wait, so 50 needs at least 27 OS ticks. Even zero retains SPI
busy checks.

[Command 1][read] obtains a count, treats counts over `B9` as zero and
reads that many bytes with XOR removal. The zero path performs a dummy
read. [Command 2][write] writes the already masked range. Neither tells
the game when the last optical pulse leaves the cartridge.
The [controller evidence](hardware/peers.md#a-byte-we-can-follow-on-both-sides)
favors whole packets on reads. The delay between two writes on air
remains a separate question.

[Filtering and timeout][filter] run before application dispatch. Empty
polls, filtered single bytes and lengths 2–3 check pending or connected
inactivity. The first expired difference is 52366 OS ticks, from
`floor(delta * 64 / 33514) >= 100`. A pending `FC` refreshes time without
sending another `FA`. A quick retry can therefore be ignored. A later one
may come after an empty poll closed the attempt. A valid checksum refreshes
time **before** the connection and token checks for commands below `F0`.
A checksum failure while linked latches an error that blocks ordinary
callbacks. Lengths 4–7 reach checksum code despite the incomplete header.
[Normal passive close][close] writes `F4`. Timeout closes without it.

### What the game asks the walker to save

[Operation setup][modes] · [Eligibility checks][eligibility] ·
[Write requests][writes] · [Read requests][reads] ·
[Response dispatch][dispatch] · [Walker commands](../pokewalker/upstream/src/support/ir.c#L629-L814) ·
[Completion and storage](../pokewalker/upstream/src/startup/h8_resetprg.c#L64-L444)

On `20` the walker writes the mirrored save and walk watts before sending
`22`. HGSS copies 104 status bytes and reverses the step total at offset
`64` hex. In the tested start branch with the registration check enabled,
bit 0 at offset `5B` causes rejection if already set. The game writes
`36`, records result 4 and closes with another write, `F4`. Separate
packets let the walker report rejection. Concatenating those same two
writes in the trial gives one bad checksum and a timeout. The SPI evidence
supports both as hypotheses about delivery. It cannot choose between them.

The following paths are source analysis. Accepted requests apply time
settings. Start, return and update also write the mirrored save. Transfers
can use offset writes (`0A`), ordinary pages, compressed pages (`00/80`,
raw for exactly 128 payload bytes) and reads. The game uses `24/26` as a
ping before the final command in these branches.

| Operation | Request / acceptance | After the ping |
| --- | --- | --- |
| Start | `32 / 34` | DS sends `38`, waits for its echo. Walker queues start until finish. |
| Return | `40 / 42` | DS sends `4E` and closes. Walker answers `50`, finishes and clears the walk while retaining pairing. |
| Update | `52 / 54` | DS sends `5A`, waits for its echo. Walker finishes immediately and applies staged data. |
| Collect | `60 / 62` | DS sends `66` and closes. Walker replies `68`, queues watts and inventory clearing until finish. |

The [game's ping handler][ping] marks return and collection successful
without waiting for `50` or `68`. On the walker a queued completion takes
priority even if the later finish comes from inactivity. Start and update
set a mirrored marker, copy 82 resource and five trainer pages, then clear
the marker **before** the diary, history, registration and inventory work.
Boot can repeat the marked copy. It cannot infer what the DS saved.
Event checks and receipt bits, reset and factory commands have their own
paths outside these four operations.

On the DS, [reporting start success][result] increments an in-memory
counter. [Save block helpers][save] copy or clear a boxed Pokémon.
[PC removal and a separate save call][pc] are distinct operations, as are
[return to storage][return] and [other save calls][publish]. The overlay
does not expose a durable-save acknowledgement to the walker. The tests
make no claim about DS flash completion, power cuts or reconciliation of
interrupted transfers.

## Experiment boundaries

[Walker host](../infrared/peers/walker.c) · [Exact adaptations](../infrared/peers/ir.c.patch) ·
[HGSS subset](../infrared/peers/hgss.c) · [Delivery and assertions](../infrared/bench/exchange.c)

The test verifies the pw source pin, builds a temporary native variant and
runs its packet logic, PRNG, peer rewards, diary and history. The host
supplies time, bytes, a reduced completion dispatcher and in-memory EEPROM
through the port's record and mirror routines. A representation error
shared with the firmware could pass a round trip. Check consequential
wire and stored fields against independent layouts and byte order.

Fixtures use zero peer step counters and RTC fields, nonzero status steps
and distinct IDs. Tokens are opaque. The trial does not cover all native
record representations, the H8 instruction stream, arbitrary malformed
input or UI transitions.

In the byte trials one unit is 1/7372800 s. A character costs 640 units
and a watch count costs 225. The scheduler services every byte and every idle watch edge. The two
walkers share a nominal clock and phase. Sends are contiguous and turns
do not overlap. These trials omit echo, collisions, UART overrun and drift.
Faults alter the bytes or delivery schedule outside the endpoints. Only
the test observer compares sent data to saved data.

The DS stand-in implements passive discovery, the registration refusal
above and selected errors. It stops at rejection or timeout. It assumes
whole ranges and samples two nominal poll periods, about 4 and 5.43 ms,
with no SPI latency. It executes no DS binary. Real buffering, partial
reads, gaps between writes, polling delays and execution costs can change
these outcomes. The [optical trials](../infrared/peers.md)
test partial reads, write gaps, clock phase, collisions and retries independently
of the byte trials.

[send]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L9-L163
[receive]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L394-L609
[connected]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L2336-L2518
[setup]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L3511-L3593
[init]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L75-L101
[filter]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L235-L393
[close]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L166-L211
[modes]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L3634-L3845
[eligibility]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L2537-L2943
[writes]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L869-L1009
[reads]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L1155-L1180
[dispatch]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L2945-L3489
[ping]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L3153-L3230
[result]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L15126-L15179
[pc]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L17457-L17583
[return]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L17680-L17728
[publish]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L18500-L18586
[waits]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L21-L192
[read]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L193-L289
[write]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L291-L351
[save]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/src/pokewalker.c
