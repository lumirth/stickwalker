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
For queued writes, use the [35.54–65.92 µs transition](../../infrared/peers.md#when-does-the-cartridge-make-data-available)
to decide when the gap matters in the walker scheduler. The status
check identifies neither write spacing nor the receive pause.

## Walker clocks

Read Renesas REJ09B0152-0300 with the 38606 addition notice for variant
differences. Dmitry Grinberg reports a 3.6864 MHz system clock. The following
timings are derived for that clock and the configuration in `IrConfigure`.
The [simulation grid](../../tests/peers/walker.h) runs at twice that
rate, 7,372,800 units/s. This puts 64 units in a serial bit and 225
in a watch tick with no rounding. An H8 clock takes **two** units.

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

**Kodenshi is the leading supplier hypothesis.** On 5 November 2009,
[Asia Economy](https://www.asiae.co.kr/article/2009110515320698020)
reported that Korea Kodenshi began supplying Nintendo DS infrared data
communication components in Q3 2009. [HGSS launched in Japan](https://www.pokemon.co.jp/game/ds/hgss/)
on 12 September with the Pokéwalker bundled. [Kodenshi's July 2010 notice](https://www.kodenshi.co.jp/top/2010/07/post-2456/)
connects Korea Kodenshi to the merged AUK group. Later that month
[NewsPim](https://www.newspim.com/news/view/20100728000427) reported that
the company attributed part of its growth to Nintendo DS infrared sales.

That dates a supplier relationship to the right platform and quarter.
The reports leave open which game, whether the group supplied whole
modules, and which endpoint used them. Model **KOI-6002A(E) for the
walker** and **KOI-6713BT for the cartridge** first. Package height
helps separate the families. The suffix choices are weaker. The A(E)
combines a 2.4 V lower limit with 0.5 µA maximum shutdown current, and
the BT has the thinner outline. The ordinary A remains a serious
walker alternative. Keep the AL and B only as sensitivity checks. HSDL-3208 supplies an independent
example with explicit receiver input limits.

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

### Which Kodenshi sheet applies?

The [archived sheets](../../SOURCES.md#original-equipment-and-software)
give the following values at 3.3 V and 25 °C for electro-optical tests.
Times are in µs. Pairs give typical / maximum. Dates refer to PDF archive
metadata. Only the earlier A copy predates launch in this collection.
A later archive date cannot establish when a part first shipped.

| Sheet | Operating V | Thickness | TX wake | RX wake | RX latency after TX | Optical width, typical |
| --- | --- | --- | --- | --- | --- | --- |
| KOI-6002A (2008) | 2.7–5.5 | 1.6 mm | 30 / 200 | 150 / — | — / 100 | 1.7 |
| KOI-6002A (2011) | 2.7–5.5 | 1.6 mm | 30 / 200 | 150 / 200 | 100 / 150 | 1.7 |
| KOI-6002AL | 2.4–5.5 | 1.6 mm | 30 / 200 | 150 / 200 | 100 / 150 | 1.7 |
| KOI-6002A(E) | 2.4–3.6 | 1.6 mm | 15 / 20 | 50 / 100 | 60 / 200 | 1.7 |
| KOI-6713B | 2.4–3.6 | 1.3 mm | 15 / 20 | 50 / 100 | 60 / 200 | 1.9 |
| KOI-6713BT | 2.4–3.6 | 1.2 mm | 15 / 20 | 50 / 100 | 60 / 200 | 1.9 |

**Compare the same view.** In side profile the 6002A(E) and both
6713s have a curved nose cut flat at the top and bottom. In plan
view all three have rounded ends at 5.10 mm spacing. A curved
highlight in the walker photo cannot separate their heights.
[Kako](http://www.kako.com/neta/2011-011/2011-011.html) reports a
thinner module and removal of the flex board in the Pokémon cartridge.
[Photo 7](http://www.kako.com/neta/2011-011/photo7.jpg) supports
prioritizing the 6713 class for that endpoint. It compares two
cartridges, so it cannot establish the walker's module height.

**Estimate height from parallax.** Run [`uv run tools/peer_height.py`](../../tools/peer_height.py)
from the repository root. It uses recorded pixel picks. The
[reference archive](../../SOURCES.md#original-equipment-and-software)
pins the originals for remeasurement.

- **Walker.** Register 18 board landmarks between each of four
  mamba2410 views and each of Grinberg and Kako 15. Project the mean
  residual shift of the two U5 edges onto the shift of U7 after removing
  the board-plane transform. Assume the same local scale and use a
  BMA150 as the ruler (Bosch fig. 17). The medians in opposite directions
  are 1.69 and 1.55 mm. Taking the median of the eight pair averages
  gives **1.62 mm**. Varying only the ruler from 0.8 to 1.0 mm gives
  1.44–1.80 mm. The views are shared, landmark depths vary and the
  apparent package edges can move with perspective.
- **SoulSilver.** In Kako 7 the package spans about 94 × 22 pixels.
  Assume 7 mm width, 1.6 mm depth and camera elevation θ above the board.
  Solving $7×22/94=h\cos θ+1.6\sin θ$ gives **1.18 mm** at 19°
  (hole axis ratio about 1/3) or **1.08 mm** at 23.9° (local foreshortening
  from 11 landmarks shared with photo 10). One vertical pixel changes
  height by about 0.08 mm. The unknown visible depth, seating and camera
  geometry easily matter at this scale. Prefer a thin part and keep both
  6713 heights plausible. Color and reflections give no calibrated height.

The 6002 drawings and 6713BT show LEDA, NC, TXD, RXD, SD, VCC, GND.
The 6713B uses pin 2 for a remote-control input. In photo 10 four vias
align with leads three through six from the left. Assigning the
rightmost via to pin 2 requires confirming orientation and routing.
An unused function alone would not eliminate the B.

**The BT ordering row is suspect.** It names KOI-6702ATS at 2,500 per
reel, but [AUK's own sheet](../../SOURCES.md#original-equipment-and-software)
for that part gives 8.6 × 2.0 × 2.0 mm and 3,000 per reel. The 6713BT
title and 7.0 × 2.7 × 1.2 mm body agree with the catalog (PDF p. 35).
Use the BT electrical table with its own outline. A copied ordering
code is plausible. This does not date the part to launch.

**The AL's lower supply limit depends on the document.** The two-page
Kodenshi sheet above says 2.4–5.5 V, AUK's three-page AL sheet says
2.7–3.6 V and the catalog says 2.7–5.0 V. Don't assume a 2.4 V
advantage over the ordinary A. The A(E) specifies 90 µA typical idle
and 0.5 µA maximum shutdown versus 100 and 1 µA for the 2011 A and AL.
The walker's [factory calibration](../../pokewalker/upstream/src/application/pw_selftest.c#L198-L227)
saves an ADC count. [BatteryCheckLow](../../pokewalker/upstream/src/application/pw_battery.c#L89-L120)
uses the full count for the warning and [19/20 at boot](../../pokewalker/upstream/src/startup/h8_resetprg.c#L231).
Neither threshold gives U5 supply voltage during transmission.

All six sheets give a typical 875 nm emission peak. Page 2 lists 20 cm
minimum communication distance for the 6002 sheets and 30 cm for the
6713 sheets. The 2011 A and AL give 100 cm typical, A(E) and the 6713
sheets give 60 cm typical. The other endpoint, drive and optical path
are insufficiently specified to turn these into Nintendo range targets
or infer absolute sensitivity. The [optical experiments](../../infrared/peers.md)
vary timing independently of the assumed link budget.

### Which RXD outputs meet the H8 input limits?

At a common 3.3 V supply, compare the [sheet values](../../SOURCES.md#original-equipment-and-software)
at 25 °C with Renesas §21.2.2 pp. 393–395. IrRXD requires at least
2.64 V high and at most 0.66 V low. The 38606 addition changes the
active-current entry here. The input limits stand.

| Module | Minimum high | Maximum low | Load for high / low |
| --- | ---: | ---: | --- |
| 6002A (2011) | 3.10 V | 0.40 V | −20 µA / 1 mA |
| 6002A(E), Kodenshi AL and B | 2.20 V | 1.10 V | −200 µA / 200 µA |
| AUK AL and B | 2.20 V | 1.10 V | −20 µA / 1 mA |
| 6713BT | 2.64 V | 0.66 V | Unspecified |

The [walker firmware](../../pokewalker/upstream/src/support/ir.c#L65-L70)
makes P31 an input and [selects IrRXD](../../pokewalker/upstream/src/support/ir.c#L124-L142).
PUCR31 resets off (§8.2). No explicit write to PUCR3 appears in the
pinned source. Pin leakage is at most 1 µA between 0.5 V and VCC−0.5 V.
This makes a lighter load plausible. The A gives positive static margins
under the tabulated conditions. The A(E) leaves compatibility at the
actual load open. Board loading, relative rails and dynamic edges matter.

For the cartridge, GBATEK identifies a 38600R and RXD on pin 25 on
**Walk with Me**. Its later Black listing leaves the CPU marking unread.
Transferring those H8 limits to HGSS is conditional. The BT matches them
with zero specified margin at equal supply. The B's table gives weaker
guarantees. Neither comparison proves a fitted part. The optical models
assume RXD reaches valid logic levels. These voltages say nothing about
the optical switching threshold.

### Does startup distinguish the parts?

On the ordinary interactive path, [MainTick](../../pokewalker/upstream/src/application/pw_main.c#L558-L580)
selects normal sleep, then [CaptureSample](../../pokewalker/upstream/src/application/pw_main.c#L501-L525)
sets `lowPowerClock` before view dispatch. [TryBeginIr](../../pokewalker/upstream/src/application/pw_home.c#L37-L63)
requires MainTick. After lowering PDR3, [IrHardwareStart](../../pokewalker/upstream/src/support/ir.c#L160-L180)
calls [LowClockDelay](../../pokewalker/upstream/src/support/lib_common.c#L684-L699)
twice. With the flag set, that gives 2 × 37 × 5 NOPs. At two states
per NOP (H8 manual p. 456) and the assumed 3.6864 MHz, the NOPs alone
take about 201 µs. Loop control adds time. Both 20 and 200 µs transmitter
wake limits fit this calculation. The 2.4 V HSDL-3208 alternative also
fits the apparent wiring and has 70 µs typical receiver latency at 3.0 V
and 25 °C. Startup does little to distinguish these candidates.

**Recovery after a send is a separate question.** The 2011 A and the
2008 A disagree about the maximum even under the same part name.
Check which [turnaround results](../../infrared/peers.md#which-side-acts-next)
change with that choice. In-band behavior alone leaves the response
to the Stick's 940 nm emitter open.
