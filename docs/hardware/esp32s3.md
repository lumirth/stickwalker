# ESP32-S3 timing and execution

A lens sees a flash for 1.6 µs. How many instructions fit inside it?
At 10 MHz the CPU has 16 cycles. At 80 MHz it has 128. At 240 MHz it
has 384. Each of those numbers describes the same Stick at a different
moment. To understand a reading we need both the clock the CPU was
using and what it spent those cycles doing.

[Hardware references](../../SOURCES.md#processor-and-tools) ·
[StickS3 wiring](sticks3.md) · [Run a timing comparison](../../sim/README.md#reading-the-clocks)

## From boot to the first read

The K150 uses a **PICO-1-N8R8**. PICO-1 table 1-1 specifies 8 MB
quad flash and 8 MB octal PSRAM at 3.3 V. At reset the chip samples
some of its pins to select the boot path. G46, which will drive the
infrared emitter, is one of them. S3 TRM register 6.15 assigns G46
to bit 2 and G0 to bit 3. K150 sheet 4 shows the pull-down on G46.
G0 high selects normal SPI boot with either value of G46.

The [board model][board] sets up the memory, pins and straps.
The [ROM test][rom] exercises normal and download boot and checks the
PSRAM density. The [runner](../../sim/run) boots the SDK's revision 0
ROM. Stickwalker keeps PSRAM deselected and runs on one CPU. See the
[build configuration](../../sdkconfig.defaults) and [board initialization](../../main/board/board.c).

| Activity | CPU frequency | What sets it |
| --- | ---: | --- |
| Application startup | 240 MHz | ESP-IDF default selected at build time |
| Ordinary play | 10–80 MHz | [Main loop setup](../../main/main.c) and [power management locks](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/api-reference/system/power_management.html) |
| [Socket inspection](../../main/infrared/diode.c) and [Connect](../../main/infrared/link.c) | 240 MHz | `board_link_clock(true)` sets both the minimum and the maximum. The link checks the result before starting. |
| Light sleep | Stopped | The RTC and powered devices keep time. |

An RMT symbol lasts a number of **peripheral** clocks. During Connect
the peripheral bus runs at 80 MHz, so a 130-clock pulse is 1.625 µs.
The CPU can spend 390 cycles in that interval. An aligned register
write uses the 80 MHz bus. The dedicated GPIO input can be read at CPU
resolution. This difference drives the [sampler's choice of phase](../../infrared/design.md#why-the-bus-phase-matters).

## Which events can firmware see?

Imagine reading G5 every 12 ticks and moving a pulse five ticks wide
past those reads. There are twelve possible start times modulo the
read period. The [independent chip test][timeline] sees both transitions
and latches the interrupt at every phase. Only **five** phases put a high
level under a read. A correct pulse generator, a correct interrupt flag
and a processor that misses the pulse entirely can all agree.

[The scheduler][clocks] tracks elapsed reference ticks, active CPU
cycles and the next instruction on each core separately. An instruction
can take longer when the CPU slows while a transfer already in progress
keeps its own deadline. At a shared timestamp the board settles and
scheduled inputs arrive before the next CPU instruction. During sleep
the board and RTC can advance to the next relevant event.

For the [optical attachment](../../sim/src/optical.rs) a write changes
the load at issue by default. With `--apb-phase` it lands on the
preceding bus edge or on the edge itself. Compare the individual reads
under all three phases. One extra 12.5 ns tick of pull-down can remove
as much charge as a weak flash.

## What runs while the CPU sleeps?

The RTC counts a divided oscillator. The name `RTC_CLK_SRC_INT_8MD256`
in the build settings suggests an 8 MHz source. Follow the selection
through the [pinned SDK][sdk] for this chip.

1. `esp_system/port/soc/esp32s3/clk.c` selects `SLOW_CLK_8MD256`.
   The clock tree maps it to `SOC_RTC_SLOW_CLK_SRC_RC_FAST_D256`.
2. S3 TRM chapter 7, pp. 529–530 and
   `soc/esp32s3/include/soc/clk_tree_defs.h` give nominal RC_FAST
   as 17.5 MHz. Divide by 256 to get **68,359.375 Hz**. RC_SLOW
   is a different oscillator, nominally 136 kHz.
3. `esp_hw_support/port/esp32s3/rtc_time.c` calibrates the selected
   clock against the crystal. Calibration estimates the duration of a
   tick. The oscillator determines when the next edge arrives.

[Board initialization](../../main/board/board.c) sets
`RTC_CNTL_MIN_SLP_VAL` to 255 (TIMER5 bits 15:8, TRM chapter 10).
Those 255 ticks span **3.730 ms** at nominal frequency. Suppose a
simulator instead used 150 kHz for both calibration and sleep. A
one-second alarm could still wake on time because the two errors
cancel. But now the minimum interval is **1.700 ms**. A two-millisecond
sleep request distinguishes the models immediately.

The [clock tests][rtc] count divided and undivided edges over 40 million
crystal cycles, vary the oscillator inputs and exercise timer and pin
wakes around the minimum. The CPU's first instruction after sleep can
come later still. Flash power and the startup delay enter separately
in `esp_hw_support/sleep_modes.c`. Meanwhile the BMI270 keeps sampling
on [its own clock](sticks3.md). The game has to account for those steps
when it wakes.

### The difference between cable power and a host

A full-speed USB host issues a start-of-frame every millisecond
(USB 2.0 section 7.1.12). The K150 uses full-speed timing.
The SDK's `esp_driver_usb_serial_jtag/src/usb_serial_jtag_connection_monitor.c`
samples and clears a latched frame bit at the 1 kHz tick. Three
misses can exhaust the connection budget. It resets on transition
from disconnected to connected. A good tick while already connected
leaves the budget unchanged. Three scattered misses can therefore
matter as much as a continuous gap. A powered cable alone sends
no frames.

## Flash and execution

Fetching an instruction from flash can cost more than executing it.
At 80 MHz quad I/O the 32 bytes in one cache line take 64 bus clocks
for data. Allow eight for the command, six for the address and six
dummy clocks. A cold fill takes 84 clocks or **252 ticks at 240 MHz**.
A warm loop can spend that time doing useful work. The [measurement
loop](../../main/infrared/measure.S) runs from internal instruction RAM.

Writing progress is a separate timing problem. S3 series v2.2
section 5.7 table 5-11 gives these operating points. The simulator
uses the typical profile by default and the maxima with `--slow-flash`.

| Operation | Typical | Maximum |
| --- | ---: | ---: |
| Page program | 0.8 ms | 5 ms |
| 4 KiB erase | 70 ms | 500 ms |
| 32 KiB erase | 200 ms | 2 s |
| 64 KiB erase | 300 ms | 3 s |

One slow erase would consume several reply deadlines. Stickwalker
[reserves space before searching](../storage.md#connect-while-the-game-owns-the-save)
so erases stay out of the conversation. The [flash observer][flash]
records completed operations. At each such boundary we can boot from
the resulting bytes and ask which game survived. To interrupt a write
itself, the [native tests](../../tests/storage.c) apply partial writes
and check recovery.

A similar distinction matters for the display. The last clock edge
on SPI3 tells us when a transfer ends. To predict the bytes transmitted,
we also need to know when DMA fetched each one. Overwriting a byte
already in the FIFO leaves that byte unchanged on the wire. Overwrite
a later byte before DMA reads it and the display sees new data. The
[execution and DMA probes][dma] test the ordering of those accesses
independently of Stickwalker.

[board]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/src/board/k150/mod.rs
[rom]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/tests/k150.rs
[timeline]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/tests/timeline.rs
[clocks]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/docs/k150.md#scheduling-on-the-clocked-s3
[rtc]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/tests/clocks.rs
[flash]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/tests/flash_log.rs
[dma]: https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/docs/s3-service.md
[sdk]: https://github.com/espressif/esp-idf/tree/fcae32885b0296b32044cb99ecbdc50d98dddb83/components
