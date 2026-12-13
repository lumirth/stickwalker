# ESP32-S3 timing and execution

[Manuals, software pins and local copies](../../SOURCES.md#processor-and-tools) ·
[Board](sticks3.md) · [Simulator checks](../../sim/README.md#two-views-of-a-conversation)

The K150 uses a **PICO-1-N8R8**. PICO-1 v1.2 table 1-1 specifies 8 MB quad
flash and 8 MB octal PSRAM at 3.3 V. Account for the package's reserved pins
and straps even when a program leaves PSRAM unused. [Board initialization](../../main/board/board.c)
holds its CS inactive. The [runner](../../sim/run) checks a revision 0 mask
ROM from the SDK. A ROM filename alone cannot establish the chip revision,
eFuse state, memory identity or strapping of a particular board.

[The K150 constructor](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/src/board/k150/mod.rs)
sets the package, routes and boot inputs. TRM register 6.15 puts G46 in bit 2 and
G0 in bit 3. PICO-1 §2.3 and K150 sheet 4 indicate a pull-down on G46.
Normal SPI boot accepts either G46 value when G0 is high. The independent
ROM test checks normal and joint download boot, sampled straps and the
PSRAM density register. G3 defaults to an assumed low sample.

[Reproduce the probes](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/docs/k150.md)
for this pin. At 80 MHz, a one-microsecond deadline for 64 retired jumps
changes outcome between one and two cycles per instruction. A simultaneous
second-core miss changes the result again for a cold 32-byte read. Treat
these as sensitivity checks until execution and arbitration costs can be
bounded for a specific path.

## Which events can firmware see?

The [application pin](../../sim/Cargo.toml) uses the frozen K150 timeline.
The [decision guide](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-freeze.md)
records where changing the schedule or execution costs changed observations.

[Clocked S3 scheduling](https://github.com/lumirth/esp32sim/blob/9eb283dfb9de9e0d4302e1033d50dcbfe05cf3c9/docs/k150.md#scheduling-on-the-clocked-s3)
separates elapsed reference ticks, active CPU cycles and the next instruction
on each core. Light sleep advances the first and freezes the other two.
A change of frequency changes the duration of outstanding execution work.
A register effect occurs at issue in this model. Physical bus completion,
synchronization and interrupt entry still need separate bounds.

One [LX7 probe](https://github.com/lumirth/esp32sim/blob/9eb283dfb9de9e0d4302e1033d50dcbfe05cf3c9/esp32s3/tests/timeline.rs)
reads G5 every 12 reference ticks and sweeps a five-tick digital pulse
through the interval. The model records two transitions and latches the
interrupt for all 12 phases. Only five phases put a high level under a
read. This checks event ordering using synthetic widths. It says nothing
about the shortest pulse the physical pad or diode can deliver.

## A clock discrepancy that survives the sleep test

Trace the configuration through these files in the [pinned SDK](https://github.com/espressif/esp-idf/tree/fcae32885b0296b32044cb99ecbdc50d98dddb83/components).

1. [sdkconfig.defaults](../../sdkconfig.defaults) selects
   `RTC_CLK_SRC_INT_8MD256`. Check the generated `build/firmware/sdkconfig`
   too. The option's historical name is misleading on S3.
2. `esp_system/port/soc/esp32s3/clk.c` selects `SLOW_CLK_8MD256`, mapped to
   `SOC_RTC_SLOW_CLK_SRC_RC_FAST_D256`. See also
   `esp_hw_support/port/esp32s3/Kconfig.rtc`.
3. TRM v1.8 ch. 7 pp. 529–530 and `soc/esp32s3/include/soc/clk_tree_defs.h`
   give nominal RC_FAST = 17.5 MHz. Divide by 256 to get **68,359.375 Hz**.
   RC_SLOW is a different oscillator, nominally 136 kHz. Both are adjustable.
4. `esp_hw_support/port/esp32s3/rtc_time.c` calibrates against the crystal.
   Read the selected calibration source and count, including during switches.
   Calibration measures the clock. It cannot change which edges occur.

[board_init](../../main/board/board.c) writes 255 to `RTC_CNTL_MIN_SLP_VAL`
(TIMER5 bits 15:8, TRM ch. 10). At nominal frequency that count spans
**3.730 ms**. At a fixed 150 kHz it spans **1.700 ms**.
These are durations of a counter interval. Total sleep time, flash rail
off-time and the time at which the CPU can execute cached code differ.
Follow `esp_hw_support/sleep_modes.c` for the power-down decision and wake
delay, including short sleeps. The app explicitly calls light sleep in
`board_wait`.

The old calibration and sleep paths shared a fixed 150 kHz assumption.
Two errors could cancel. [Independent tests](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/tests/clocks.rs)
now count divided and undivided edges across 40 million crystal cycles,
check calibration completion and timeouts, change oscillator inputs and
exercise timer and GPIO wakes around the minimum count. The calibration
result uses a nominal ratio with integer truncation. Drift, startup and
source changes during a measurement still need characterization.

## Other clocks

- Boot defaults to 240 MHz. [app_main](../../main/main.c) requests 10–80 MHz
  and ignores the result of `esp_pm_configure`. Follow the actual clock
  writes and [IDF locks](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/api-reference/system/power_management.html).
  A common time coordinate is fine. CPU cycles, APB edges, SYSTIMER
  ticks, each serial clock and off-chip time must each reflect their source.
- A full-speed USB host issues frames at 1 ms intervals (USB 2.0 §7.1.12).
  K150 selects full-speed timing. The generic emulator retains its
  accelerated default. IDF's `esp_driver_usb_serial_jtag/src/usb_serial_jtag_connection_monitor.c`
  samples and clears a latched SOF bit from the tick hook with a budget
  of three misses at 1 kHz. At this SDK pin the hook restores that budget
  on a disconnected-to-connected transition. A good tick while already
  connected does **not** replenish it. Test scattered misses as well as a
  contiguous gap, varying host phase and interrupt delay. Check suspend,
  detach, bus reset, enumeration and reattachment separately. A powered
  USB cable can lack a responding host.
- The BMI270 has its own timebase. Its counter must advance during S3
  sleep when powered and running. See [board timing](sticks3.md).

## Flash and execution

S3 series v2.2 §5.7 table 5-11 gives vendor characterization. Use these
documented operating points until more specific installed-memory evidence
is available. Neither the exact die nor the distribution is known.

| Operation | Typical | Maximum |
| --- | ---: | ---: |
| Page program | 0.8 ms | 5 ms |
| 4 KiB erase | 70 ms | 500 ms |
| 32 KiB erase | 200 ms | 2 s |
| 64 KiB erase | 300 ms | 3 s |

Separate command transfer, internal busy time, polling, cache availability
and persistence. Exercise typical and slow parts consistently within one
run. Do not make a typical time a lower bound. The [S3 flash log](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/tests/flash_log.rs)
observes completed changes. K150 uses the typical profile. Mapped accesses
are conservatively blocked throughout busy and startup periods. Actual
cache hits and the cost of serializing a command remain open. The [power-cut scenarios](../../sim/README.md)
check completed operations. They cannot tell which bits survive loss of
power while busy. Keep [storage fault tests](../../tests/storage.c) for assumed
partial writes. Check interrupt delivery from IRAM and cache-dependent code
on both cores during writes before relying on timing across save operations.

## Where to audit the emulator

Check each [upstream experiment](https://github.com/mikroverk/esp32sim/tree/088308a5b7723eebfb3381d1888e0e920d1a44b9)
against [the current fork pin](../../sim/Cargo.toml) and its active options.
Chapter numbers refer to TRM v1.8. Begin with the documented register or
waveform, then check what the program wrote and what the model did.

| Area | Source and existing work | What to distinguish |
| --- | --- | --- |
| LX7 and memory | Xtensa overview, SDK core configuration, chs. 1, 4, 17. `xtensa-lx7`, `esp-soc/src/machine.rs`, `esp32s3/src/bus.rs` | Retired instructions, dependencies, fetch stalls, shared access and second-core progress. Host runtime measures simulator cost. Exact latency remains uncertain. |
| Clock, IRQ and power | Chs. 7–13. `esp32s3/src/periph.rs`, `esp-periph/src/{rtc_cntl,timg}.rs` and `emu-core/src/clock.rs` | Source and divider changes, gated clocks, pending vs enabled vs delivered interrupts, raw/clear semantics, wake vs reset. EX233 targets classic ESP32. |
| Pins and converters | Chs. 6, 35, 37–39. EX217, EX207, EX215 | Routing, drive enable, pulls, sampling instant, conversion completion, saturation, buffer loss. A supplied ADC count bypasses the G5 circuit. |
| Serial traffic | Chs. 3, 27, 28, 30, 33. EX216 and EX235 | Wire edges, descriptor progress, peripheral busy, interrupt order and visibility to polling code. The LCD uses GP-SPI3, separate from LCD_CAM. |

Consult the [experiment catalog](https://github.com/mikroverk/esp32sim/blob/088308a5b7723eebfb3381d1888e0e920d1a44b9/docs/experiments.md)
by ID. [EX216](https://github.com/mikroverk/esp32sim/blob/088308a5b7723eebfb3381d1888e0e920d1a44b9/docs/evidence/i2c-addressing-timing/README.md)
already schedules I²C byte/ACK deadlines. [EX235](https://github.com/mikroverk/esp32sim/blob/088308a5b7723eebfb3381d1888e0e920d1a44b9/docs/evidence/s3-spi3/README.md)
covers SPI3 DMA. A completion event at the last clock edge alone cannot
establish when the peripheral read each byte. The fork's optional
[execution and DMA experiments](https://github.com/lumirth/esp32sim/blob/1a7efd6414ae60af06f4cd32a0933a8c209e9370/docs/s3-service.md)
show that port contention can change a transmitted byte and event order
can decide an overrun. That profile covers SPI3 and memory copies. Check
each candidate input path separately before relying on its timing.

Filter errata by chip revision, active path and SDK workaround. For example,
RTC-126 concerns power-down of RTC peripherals on v0.0–0.2. Espressif reports
an IDF workaround since 4.4. Check the actual power domain transitions.
CACHE-126 concerns write-back conflicts. Neither entry justifies injecting
random stalls or corrupting arbitrary reads.
