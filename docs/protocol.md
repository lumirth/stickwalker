# What each peer can know

Two walkers meet. One shows a gift, the other a connection error.
Which one is right?

Both can be. To finish the visit one walker saves its gift and sends
a receipt. If the light is interrupted at just that moment, its
partner may still be waiting for permission to save. A retry brings
the same two identities back to the conversation, now with different
memories of having met.

There are three questions to ask about any exchange.

* Did each game accept the conversation?
* Did it receive the bytes its partner sent?
* What survives on each device after a restart?

Even the first two can have different answers. Two opposite bit
errors in adjacent words of a trainer record survive the original
checksum. Both walkers finish and one stores incorrect history.

Try `infrared/run peers` from the repository root. It gives each
walker separate RAM and EEPROM, plays the two examples above and
reads back the saves. It also exercises the [HeartGold and SoulSilver
link worker](../infrared/peers/hgss.c) through registration, gift
collection, return and the next walk. The same software can exchange
bytes directly or drive [simulated optical receivers](../infrared/peers.md).

## From the first byte to a session

Commands and arguments below are hexadecimal, before transport XOR.
See the walker [packet builder and receiver](../pokewalker/upstream/src/support/ir.c),
[command list](../pokewalker/upstream/include/protocol.h) and the independent
[HGSS sender][send] and [receiver][receive].

1. A walker's `IrBegin` sends the single byte `FC` (`56` on the wire).
   Both walkers probe. The one that hears the other's probe while probing
   answers `FA/02`. The DS normally listens and answers `FA/01`.
   A probe arriving during the walker's random wait can sit in the UART.
   The walker transmits its own `FC` before servicing that byte. In the
   [late arrival case](../infrared/qualify/field.c) the two writes are
   only 66 µs apart. During discovery the Stick accepts a lone `FC` or
   the complete `FC` followed by a checksummed `FA/02` in one listen.
   In the latter case the walker has already answered. Send `F8/02`.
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

### Reading a packet

Suppose the probing walker answers with `F8/02` and its four token
bytes are `10 20 30 40`. Here is that entire packet, in send order.

```text
                 command  argument  checksum  token
before summing      F8       02      00 00    10 20 30 40
after summing       F8       02      65 38    10 20 30 40
on the wire         52       A8      CF 92    BA 8A 9A EA
```

Read adjacent bytes as big-endian numbers and add them to a starting
value of two. In hexadecimal, `2 + F802 + 0000 + 1020 + 3040 = 13864`.
Add the carry back into the low word to get `3865`. Repeat the fold
in case that addition itself produced a carry. The walker writes
the answer **low byte first**, then XORs every byte with `AA`. The
last line is what the [reader](../infrared/inference.md) produces.

A payload follows the token and participates in the same sum. Pad
an odd final byte with a low zero for the addition. A longer packet
can use the argument for address bits. There is no length field.
The receiver needs the silence after a transmission to find its end.

Try swapping the two token words before adding them. The checksum
stays the same. So does the checksum if one word gains a bit and
another loses the same bit. This is why the simulator compares
the actual bytes even on a visit that both games accept.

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

Budget from the **peer's** reference through the
first complete reply byte. With ideal polling, delivering that byte before
3200 counts elapse avoids the inactivity edge for any phase. Allow for
turnaround and the drain at the other end of the window. The time to infer
a packet boundary, finish decoding, process a command, start transmitting
and serialize one character all consume that budget. The cartridge has a
different boundary.

### How long do two people have to find each other?

The walker's twenty quiet intervals buy 1.95 seconds. The nineteen
random pauses add up to 835 ms, about 418 ms on average. Each device
starts its own clock. A second player arriving a second later can still
meet the first on their opening probe. If the two come into view partway
through a search, either walker can start the conversation on its next
probe. One complete interval plus jitter takes at most 142 ms.

The [Stick foreground](../pokewalker/port/connect.c) listens through
the jitter. In the H8 that interval is a busy wait with the UART still
able to hold a character. On the Stick, G5 needs an active sampler.
Spending the pause asleep would throw away exactly the probe that breaks
a tie. Once the Stick answers it, the partner has a fresh interval to
send the acknowledgement.

A G5 trigger starts a measurement. Only a decoded byte counts as hearing
someone. After an empty trigger the Stick keeps listening to the same
deadline. After an unrelated byte it allows another 97.69 ms from that
read, with up to one extra interval shared across the search. Continuous
traffic can therefore neither spend twenty timeouts in a few milliseconds
nor hold the player indefinitely. A stray byte between two packets does
not end a linked exchange. The next packet still needs its checksum,
session token and the command the game expects.

When both people press together, their first flashes can overlap. The
Stick mixes its device ID and opening time into a 32-bit word. Each wait
uses the next four bits XORed with four bits of game randomness. With
identical saves, two distinct words must give different delays within
eight ties. The [game check](../infrared/checks/game.c) includes two
devices whose words agree in all twenty low bits. Drawing repeatedly
from those bits can keep them synchronized for an entire search.
Selecting Connect again starts a new calibration, timing word and
handshake. The game advances its random state on a timeout that leads
to another probe.

### The first sighting

A probe occupies one 87 µs character. A status request takes nearly
10 ms. As someone turns a Stick, the two beams sweep past different
points. A short probe can reach the other player while the return
path is still in shadow. Follow the [two moving Sticks](../infrared/qualification.md#finding-each-other)
from the first button press through the first complete handshake.

After one quiet interval's worth of search time the Stick allows 14 ms
before sending an FA or F8. At 300°/s this buys 4.2 degrees of movement.
It spends that time **while the other unit is listening**. The first
probe still goes straight out, and the ordinary aligned handshake runs
at full speed.

Sending F8 to a walker tells us it was there. Receiving its status request
tells us it heard F8. In between, allow 150 ms for either the request or
the walker's next probe, covering the 142 ms watch interval plus dispatch.
A new FC means we can still answer with our own original token. Once the
first command arrives, the ordinary turn deadlines apply. A missed transfer
never becomes permission to repeat a write.

## Two walkers

[Status and finish](../pokewalker/upstream/src/support/ir.c#L479-L628) ·
[Bulk writes](../pokewalker/upstream/src/support/ir.c#L816-L909) ·
[Reads](../pokewalker/upstream/src/support/ir.c#L1066-L1115) ·
[Friend rewards and history](../pokewalker/upstream/src/application/pw_friend.c)

Call the walker which answered the probe A. In the test its own initial
probe preceded B's arrival. A requests status with `10`, B answers `12`.
The order of the checks determines what each player sees. Both must
be registered. Check the *other* player's companion, matching peer
protocol and the other firmware's compatibility byte first. Only then
can a missing local companion give the specific “no Pokémon” result.
The partner sees a refusal. With both companions present, look for the
remote device ID in history slots 1–10. A known peer can end the
exchange with `1C`.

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

The history check prevents a duplicate. It cannot distinguish a meeting
that just succeeded from another meeting with the same device. A local
timeout means “no confirmation”.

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
Both routines write `A042` to `040001A0`, then `A002` for the last byte.
Bit 6 holds the select line between transfers. The [low two bits](https://mgba-emu.github.io/gbatek/#40001a0h---nds7nds9---auxspicnt---gamecard-rom-and-spi-control-rw)
select the nominal 1 MHz clock. Budget 8 µs per byte for the bus. A
zero wait still calls `OS_GetTick` twice, multiplies, divides and checks
SPI busy. We allow 4 µs per byte for software, about 270 ARM9 clocks.
The [field study](../infrared/qualify/field.c) varies this from 2 to 8 µs.

A one-byte probe costs three bytes to read. The response takes nine to
write. There are two dummy waits on the read and one on the write.
With 80 µs for dispatch the first reply therefore starts about
`12 × (8 + 4) + 3 × 52 + 80 = 380 µs` after a poll finds the probe.
An empty poll takes `3 × 12 + 2 × 52 + 80 = 220 µs` in addition to
the worker's 4 ms sleep. The [controller evidence](hardware/peers.md#a-byte-we-can-follow-on-both-sides)
favors whole packets on reads. The delay between two writes on air
remains a separate question.

[Filtering and timeout][filter] run before application dispatch. Empty
polls, filtered single bytes and lengths 2–3 check pending or connected
inactivity. The first expired difference is 52366 OS ticks, from
`floor(delta * 64 / 33514) >= 100`. A valid checksum refreshes
time **before** the connection and token checks for commands below `F0`.
A checksum failure while linked latches an error that blocks ordinary
callbacks. Lengths 4–7 reach checksum code despite the incomplete header.
[Normal passive close][close] writes `F4`. Timeout closes without it.

**The first answer does not commit the cartridge to a meeting.** Suppose
the DS saw the walker's `FC`, but the walker missed its `FA`.

* If another `FC` reaches the pending worker, it refreshes the timer
  without eliciting a second `FA`. Even an overdue `FC` wins if the
  worker reads it before an empty poll can notice the expiry.
* If a poll expires first, the worker clears the pending handshake.
  The [foreground][result-reader] still reads 1 (searching). The next
  `FC` gets another `FA` from the same worker with the same token.
* After `F8` the foreground sees a link. Expiry now delivers result 2.
  The [screen][search-screen] remembers whether it saw the link and
  uses that distinction to decide when to stop looking.

Run the [ARM check](#checking-the-cartridge-on-arm) to exercise both
expiries in one worker. In the [paired check](../infrared/checks/exchange.c),
losing the first answer costs either one or two additional probes
depending on the walker's jitter. The cartridge can still send its status
request during the same press of Connect.

### What the game asks the walker to save

[Operation setup][modes] · [Eligibility checks][eligibility] ·
[Write requests][writes] · [Read requests][reads] ·
[Response dispatch][dispatch] · [Walker commands](../pokewalker/upstream/src/support/ir.c#L629-L814) ·
[Completion and storage](../pokewalker/upstream/src/startup/h8_resetprg.c#L64-L444)

On `20` the walker writes the mirrored save and walk watts before sending
`22`. HGSS copies 104 status bytes and reverses the step total at offset
`64` hex. In the tested start branch with the registration check enabled,
bit 0 at offset `5B` causes rejection if already set. The game writes
`36`, records result 4 and closes with another write, `F4`. The original
walker recognizes separate packets. With the two writes concatenated it
gets a bad checksum and times out. Stickwalker can still report the refusal
by verifying each packet at its command-specific boundary.

[The full exchanges](../infrared/checks/stroll.c) start with the same status
read. To take a Pokémon back, the game requires a paired walker carrying
one. It checks the trainer, Pokémon compatibility and version (ignoring
the two low version bits), and the maximum console protocol level. The
next walk requires an empty paired walker and uses the console fields
instead. Gift collection checks registration and protocol level. Accepted
requests set the rollover hour. Start, return and update supply a clock.
[Collection][clock] writes zero in this field so local time keeps running.
All four
branches use `24/26` as a ping before the final command.

| Operation | Request / acceptance | After the ping |
| --- | --- | --- |
| Start | `32 / 34` | DS sends `38`, waits for its echo. Walker queues start until finish. |
| Return | `40 / 42` | DS sends `4E` and closes. Walker answers `50`, finishes and clears the walk while retaining pairing. |
| Update | `52 / 54` | DS sends `5A`, waits for its echo. Walker finishes immediately and applies staged data. |
| Collect | `60 / 62` | DS sends `66` and closes. Walker replies `68`, queues watts and inventory clearing until finish. |

### Resetting a walker

Choosing [reset in the game][reset-ui] calls [7484 with argument 1][reset-mode].
The worker follows `F8` with [`2A` and `F4`][reset-action]. Its 40 data bytes
are the [console's RTC offset and entropy][owner]. The cartridge declares
success as it closes. A walker answers with its own 40-byte device ID.

Stickwalker accepts that command in place of the first status request,
after a console handshake. It checks the parameter, length, session token
and checksum. A joined close must also be intact. [PersistentReset](../pokewalker/upstream/src/application/pw_storage.c#L60-L117)
keeps the factory ID, event receipts and event resources. It clears
registration, the active walk, visitor history and lifetime progress,
and restores the original contrast and volume. It leaves the inactive
course bytes in storage. A subsequent pairing replaces them. Check that
registration actually cleared on the walker before pairing it again.

### Where the bytes go

The first send writes **46,898 logical bytes**. The [page builder][writes]
takes a source pointer, destination and count. Start at `0280` with `8C50`
bytes of menus, sprites, text and sound. The next two blocks also serve
subsequent sends. Write `28BE` course bytes to `D700` and 548 trainer
bytes to `D480`, copying the walker's 40 identity bytes into the latter
at offset 8. The three regions take **281 + 82 + 5 acknowledgements**.

[Preparing a send][prepare] happens **before** [starting the worker][install].
The first call sees a zero scratch pointer and sends plain pages. Starting
the worker installs the pointer, so another call in the same overlay can
pack its data. Use the longer first transfer to size a pairing test.

[Page compression][lz] starts a fresh LZ10 dictionary every 128 bytes.
A one flag copies 3–18 earlier bytes, possibly extending a repeating
pattern into the bytes being produced. The packed variant sends an entire
plain slot for a partial final resource or course page. The ordinary
variant sends just the remaining bytes. In both, the trainer block uses
plain writes. A reader needs the actual packet boundary even when it
knows the operation and the address.

The DS reads up to 128 bytes at a time with `0C/02`. Return starts with
42 bytes at `8F00`. Return, collection and update read 3,404 walk bytes
at `CE80`. The game converts the watt count, daily steps and diary
counters from big endian. Return and update read 1,736 event bytes at
`B800`. Return and collection read ten 548-byte friends at `DE24`.
That starts one record past the staging slot at `DC00`. Only a completed
meeting shifts a record into the returned history.

| Operation | Page writes | Read requests | Last transmission | End of local work |
| --- | ---: | ---: | ---: | ---: |
| First send, plain | 368 | 0 | 6.936 s | 8.303 s |
| First send, packed | 368 | 0 | 5.533 s | 6.899 s |
| Collect | 0 | 70 | 1.376 s | 1.495 s |
| Return | 0 | 85 | 1.655 s | 2.403 s |
| Next send, plain | 87 | 41 | 2.455 s | 3.903 s |
| Next send, packed | 87 | 41 | 2.146 s | 3.594 s |

These times follow the [synthetic payloads](../infrared/bench/console_data.c)
at 5 cm with the [card timing](../infrared/bench/session.c) above, a 1 ms
range pause, 100 µs between queued writes and 5 ms EEPROM programming.
164 pages compress in the packed first send. The walker's elapsed time
includes the page copies, mirrors and history updates after communication.

The [game's ping handler][ping] marks return and collection successful
without waiting for `50` or `68`. On the walker a queued completion takes
priority even if the later finish comes from inactivity. Start and update
set a mirrored marker, copy 82 resource and five trainer pages, then clear
the marker **before** the diary, history, registration and inventory work.
Boot can repeat the marked copy. It cannot infer what the DS saved.
Event delivery and factory modes have their own paths.

On the DS, [reporting start success][result] increments an in-memory
counter. [Save block helpers][save] copy or clear a boxed Pokémon.
[PC removal and a separate save call][pc] are distinct operations, as are
[return to storage][return] and [other save calls][publish]. The overlay
does not expose a durable-save acknowledgement to the walker. The tests
make no claim about DS flash completion, power cuts or reconciliation of
interrupted transfers.

## Checking the cartridge on ARM

From the root, with Clang, Python, uv and a C compiler, run

```sh
python3 tools/sources.py fetch peers/overlay-112.s peers/mi-compress.c
uv run --no-project --script infrared/overlay/check.py
```

[The assembler](../infrared/overlay/assemble.py) checks both source hashes,
keeps the worker at its original Thumb addresses and links the selected
SDK compressor. [A second cartridge](../infrared/overlay/check.py)
executes those routines on an emulated ARM CPU. Give it the same game
buffers, tick times and SPI reads as the fast C worker. Compare **every
SPI write** in order, including a second write in a single turn. At exit,
compare the result code, status, returning companion, walk, event and
visitor buffers after the DS byte swaps. This catches two kinds of
disagreement. Different LZ10 matches can reconstruct identical graphics
while putting different light on the wire. Copying the diary to the wrong
slot can produce identical light but change the player's history.

The ARM worker runs one poll per input. The host supplies thread services,
time and SPI, leaving the delivery and scheduling questions to the optical
model. Both versions use [synthetic data](../infrared/bench/console_data.c)
and the same reassembled US link code.

## Following a transfer

[Walker host](../infrared/peers/walker.c) · [Exact adaptations](../infrared/peers/ir.c.patch) ·
[HGSS subset](../infrared/peers/hgss.c) · [Delivery and assertions](../infrared/checks/exchange.c)

The test verifies the pw source pin, builds a temporary native variant and
runs its packet logic, PRNG, peer rewards, diary and history. The host
supplies time, bytes, a reduced completion dispatcher and in-memory EEPROM
through the port's record and mirror routines. A representation error
shared with the firmware could pass a round trip. Check consequential
wire and stored fields against independent layouts and byte order.

The console fixtures use distinct IDs, nonzero time and step fields,
and both sparse and dense pages. Assertions compare every activated
resource, course and trainer byte, then inspect the returned name,
inventory, counters, friend history and event data independently.

In the byte trials one unit is 1/7372800 s. A character costs 640 units
and a watch count costs 225. The scheduler services every byte and every idle watch edge. The two
walkers share a nominal clock and phase. Sends are contiguous and turns
do not overlap. These trials omit echo, collisions, UART overrun and drift.
Faults alter the bytes or delivery schedule outside the endpoints. Only
the test observer compares sent data to saved data.

The byte controls vary the poll interval and deliberately join or split
the two closing writes. The [optical trials](../infrared/peers.md) test
partial reads, write gaps, clock phase, collisions and retries independently.
The DS worker translates the ordinary link operations to C. Its returned
buffers and result are the observable console outcome at the link boundary.

[reset-ui]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L12617-L12646
[reset-mode]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L3612-L3632
[reset-action]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L2481-L2495
[owner]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L758-L770
[clock]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L2503-L2536
[prepare]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L14954-L14993
[install]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L4598-L4658
[lz]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L665-L746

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
[result-reader]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L3888-L3908
[search-screen]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L15125-L15235
[result]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L15126-L15179
[pc]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L17457-L17583
[return]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L17680-L17728
[publish]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L18500-L18586
[waits]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L21-L192
[read]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L193-L289
[write]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L291-L351
[save]: https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/src/pokewalker.c
