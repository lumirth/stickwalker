# Walker and cartridge evidence

[Original equipment, photos and candidate datasheets](../../SOURCES.md#original-equipment-and-software) ·
[Optical paths](infrared.md)

[Operating conditions](infrared.md#operating-conditions) distinguish
Nintendo's positioning guidance from the optical limits of the link.
[Timed exchanges](../protocol.md) cover the software on each side.

## A byte we can follow on both sides

[Walker ir.c](../../pokewalker/upstream/src/support/ir.c) and
[ir.h](../../pokewalker/upstream/include/support/ir.h) give a useful first
cross-check. `IrBegin` passes 0xfc to `IrTransmitByte`. XOR with 0xaa gives
**0x56 on the serial link**. In pret's US HGSS reconstruction,
[CARD_SpiWaitReadRange](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L193-L289)
XORs returned bytes with 0xaa. The [overlay's one-byte case](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L330-L345)
checks 0xfc. Test the value at each interface. The initial probe has no
eight-byte header.

| Walker | DS software at the pinned pret revision |
| --- | --- |
| `PacketChecksum`, `SendPacket` | [ov112_021E5900 and ov112_021E59B4](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L9-L163). Header construction, checksum bytes, XOR then write. |
| `IrProtocolTick` | [ov112_021E5B98](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L394-L448). Read, filter, check and dispatch. Follow the token and command branches. |
| Bulk phases, EEPROM writes and `IrFinish` | [Save layout and mutations](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/src/pokewalker.c) and [overlay save calls](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L17485-L17727). Track in-memory changes separately from successful persistence. |

[libirc.s](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s)
exposes the DS side of the cartridge boundary. Reads issue command 1 and
obtain a count. The routine treats a count above 0xb9 as zero. Writes
issue command 2. Trace byte waits, status and SPI busy transitions separately
from optical transmission. The 0x32 arguments at `ov112_021E5964` configure
initial library waits. [Worker setup](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/asm/overlay_112.s#L3557-L3564)
sets both byte waits to zero if the second status read returns 0xaa.
Neither setting specifies the cartridge's IR turnaround.

[GBATEK](https://problemkaputt.de/gbatek-ds-cart-infrared-cartridge-spi-commands.htm)
distinguishes two controller versions. Its newer version answers command 8
with 0xaa. [CARD_SpiWaitGetStatus](https://github.com/pret/pokeheartgold/blob/1bb969ba758933a0bc319bbf4017ea0a2ffda588/lib/asm/libirc.s#L347-L455)
sends 8, and HGSS tests precisely that response. This supports using the
newer version as the leading hypothesis. GBATEK reports 0xb8 bytes of
capacity, half-duplex operation, empty reads until a pause closes the
packet and transmission after chip select releases a completed write.
The game's 0xb9 guard and the controller's reported capacity are separate.
GBATEK also reports suspending IR polling during SPI block transfers.
It leaves the [packet gap and write queue](../../infrared/peers.md#when-does-the-cartridge-make-data-available)
unresolved. The status check alone cannot establish the internal behavior
of a particular cartridge.

## Walker clocks

Read Renesas REJ09B0152-0300 with the 38606 addition notice for variant
differences. Dmitry Grinberg reports a 3.6864 MHz system clock. The following
timings are derived for that clock and the configuration in `IrConfigure`.

- SCI3 sets SMR3, SEMR and BRR3 to zero. With asynchronous ABCS = 0,
  n = 0 and N = 0, §14's divisor is 32. This gives 115200 baud, 8N1,
  8.681 µs per bit and 86.806 µs per contiguous ten-bit character.
- IrCR = 0x80 enables IrDA with the default pulse selection. Figure 14.16
  and table 14.12 describe a high pulse for a serial zero. Nominal width
  is 3/16 bit or 1.628 µs. For 0x56 sent least-significant bit first, expect
  pulses in bit slots **0, 1, 4, 6 and 8**, counting the start as slot 0.
  This describes the transmitter input. Optical and RXD widths can differ.
- Timer W runs from φW (TCRW CKS = 100, §10.3.2), independently of
  SCI3. Using the 32768 Hz watch clock assumed in
  [pw_buzzer.c](../../pokewalker/upstream/src/application/pw_buzzer.c),
  one count is 30.52 µs. `SendPacket` waits for TEND and two timer counts
  before draining pending input. Treat the drain as behavior, not proof
  that every part echoes exactly one byte.
- `IrProtocolTick` reads a pending byte before testing elapsed counts.
  It returns through count 4 and checks inactivity **above** 0xc80.
  Model counter phase, 16-bit rollover, polling and retry jitter. A strict
  comparison on a counter is not a fixed wall-clock delay from an optical edge.

The [timed exchanges](../protocol.md) follow the two walkers through a lost
final reply and a retry. The DS experiment also checks how the gap between
two cartridge writes changes the result the walker sees.

## What is U5?

The walker and cartridge photographs each show a miniature seven-lead
two-lens part. Compare lens center spacing with the span between the first
and last lead centers. This cancels uniform scaling. The estimates below
use the original image sizes and rounded visual picks, without perspective
correction. Re-pick the points before interpreting small differences.

| Evidence | Lens centers | Outer lead centers | Ratio |
| --- | ---: | ---: | ---: |
| Grinberg walker, 1878 × 1491, approximate y coordinates | 601–810 | 605–836 | 0.90 |
| Kako SoulSilver, 640 × 480, approximate x coordinates | 258–371 | 251–376 | 0.90 |
| HSDL-3208 p. 7 and 3209 p. 6 | 5.10 mm | 6 × 0.95 mm | 0.895 |
| Kodenshi KOI-6002A p. 1 | 5.10 mm | 6 × 0.95 mm | 0.895 |
| TFBS4650 p. 8 fig. 3 | 4.47 mm | 6 × 0.95 mm | 0.784 |

This favors the 5.10 mm geometry over the Vishay drawing. It cannot distinguish
identical packages. The second lead from the bottom in the walker photo
has no obvious outgoing trace. With the proposed orientation, HSDL-3208
pin 2 is left open, whereas 3209 pin 2 is RXD. The two iFixit views can
help trace vias near R11. A hidden route is possible. Neither continuity
nor a resistor value follows from a photograph.

The archived **KOI-6002A** drawing has the same apparent wiring and
lens spacing as HSDL-3208. The PDF metadata dates the archive copy to
June 2008. Distinguish this part from KOI-6002AL and KOI-6713BT, which
also have the LEDA, NC, TXD, RXD, SD, VCC, GND sequence in Kodenshi's
catalog. No readable marking establishes which Nintendo bought.

### What the two leading walker candidates change

| Datasheet quantity | HSDL-3208 pp. 4–5 | KOI-6002A pp. 1–2 |
| --- | --- | --- |
| Operating supply | 2.4–3.6 V | 2.7–5.5 V |
| Typical emission peak | 875 nm | 875 nm |
| RXD pulse width | 1–4 µs | 1–4 µs |
| Receiver latency | 70 µs typical | 100 µs maximum |
| Receiver wake | 90 µs typical | 150 µs typical |

Kodenshi gives electro-optical values at 3.3 V and 25 °C. HSDL typicals
use 3.0 V and 25 °C. Keep the published conditions and distinguish wake
from latency after transmitting. A design that requires a reply after
exactly 70 µs has no guarantee from either sheet. The KOI sheet also
gives **transmitter** wake as 30 µs typical and 200 µs maximum. None of
these values establishes the time from game command to first emitted bit.

`IrInitPins` and `IrHardwareStart` are consistent with HSDL-3208 high
power if TXD stays low across SD falling (p. 3). Ordinary startup can do
this too. Both pairs of [LowClockDelay](../../pokewalker/upstream/src/support/lib_common.c)
calls straddling shutdown release only run their delay loops when
`lowPowerClock` is set. Check that flag and H8 instruction timing before
crediting any settling interval.

Keep both candidates available for comparison. The cartridge can use a
different part and wiring. Avoid transferring a teardown of the Activity
Meter to HGSS. Production variation, supply at U5, drive network, window
transmission and 940 nm response on each peer remain unresolved.
