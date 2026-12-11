# ESP32-S3 timing and execution

[Manuals, software pins and local copies](../../SOURCES.md#processor-and-tools) ·
[Board](sticks3.md) · [Simulator checks](../../TASKS.md#25-build-a-reusable-sticks3-simulator)

The K150 uses a **PICO-1-N8R8**. PICO-1 v1.2 table 1-1 specifies 8 MB quad
flash and 8 MB octal PSRAM at 3.3 V. Account for the package's reserved pins
and straps even when a program leaves PSRAM unused. [Board initialization](../../main/board/board.c)
holds its CS inactive. The [runner](../../sim/run) checks a revision 0 mask
ROM from the SDK. A ROM filename alone cannot establish the chip revision,
eFuse state, memory identity or strapping of a particular board.

**Boot check.** [Step 2](../../sim/src/main.rs) calls `set_strap(15)`.
TRM register 6.15 puts G46 in bit 2 and G0 in bit 3. That value reports
both high. PICO-1 §2.3 and K150 sheet 4 indicate a pull-down on G46, the
TX gate. Normal SPI boot accepts either G46 value when G0 is high, so a
successful boot misses the difference. Sample the pins at reset, including
PM1 control of G0. Check normal boot and joint download (both low), then
verify later GPIO writes leave the sampled strap value unchanged.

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
**3.730 ms**. At Step 2's fixed 150 kHz it spans **1.700 ms**.
These are durations of a counter interval. Total sleep time, flash rail
off-time and the time at which the CPU can execute cached code differ.
Follow `esp_hw_support/sleep_modes.c` for the power-down decision and wake
delay, including short sleeps. The app explicitly calls light sleep in
`board_wait`.

At the Step 2 pin, `esp-periph/src/timg.rs` reports calibration ready immediately
and supplies a count derived from the same `RTC_SLOW_HZ` constant as [sleep.rs](../../sim/src/sleep.rs).
The guest can see plausible elapsed time when the errors cancel.
Comparing single ticks with jumps checks batching under this shared assumption.

**First independent test.** Select each source in a small S3 program. Measure
RTC count deltas against a fixed input of 40 million crystal cycles. With
nominal clocks and no transition in the window, expect 68,359 or 68,360
divided edges depending on phase, versus 136,000 RC_SLOW edges. Separately
measure the reported calibration. Change the modeled oscillator frequency
and verify both readouts move together. Exercise a wake level before, at
and after the minimum count. Repeat with tick batching enabled. Preserve
fractional phase through sleep, source changes and event boundaries where
the underlying oscillator keeps running.

## Other clocks

- Boot defaults to 240 MHz. [app_main](../../main/main.c) requests 10–80 MHz
  and ignores the result of `esp_pm_configure`. Follow the actual clock
  writes and [IDF locks](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/api-reference/system/power_management.html).
  A common time coordinate is fine. CPU cycles, APB edges, SYSTIMER
  ticks, each serial clock and off-chip time must each reflect their source.
- A full-speed USB host issues frames at 1 ms intervals (USB 2.0 §7.1.12).
  `esp-periph/src/usb_serial_jtag.rs` uses `cpu_hz / 4000`, four times that
  rate. IDF's `esp_driver_usb_serial_jtag/src/usb_serial_jtag_connection_monitor.c`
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
run. Do not make a typical time a lower bound. The [S3 flash log](https://github.com/lumirth/esp32sim/blob/93cad73794f01e361b987ccf9475d8337e869450/esp32s3/src/bus.rs)
observes immediate changes. The [power-cut scenarios](../../sim/README.md)
check completed operations. They cannot tell which bits survive loss of
power while busy. Keep [storage fault tests](../../tests/storage.c) for assumed
partial writes. Check interrupt delivery from IRAM and cache-dependent code
on both cores during writes before relying on timing across save operations.

## Where to audit the emulator

The original audit used the [Step 2 checkout](https://github.com/mikroverk/esp32sim/tree/088308a5b7723eebfb3381d1888e0e920d1a44b9).
Recheck against [the current fork pin](../../sim/Cargo.toml) when changing a model.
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
explicitly commits SPI3 DMA immediately. Investigate shared scheduling before
adding device-specific delays.

Filter errata by chip revision, active path and SDK workaround. For example,
RTC-126 concerns power-down of RTC peripherals on v0.0–0.2. Espressif reports
an IDF workaround since 4.4. Check the actual power domain transitions.
CACHE-126 concerns write-back conflicts. Neither entry justifies injecting
random stalls or corrupting arbitrary reads.
