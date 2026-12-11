# Booting the StickS3 firmware

Run from the repo root with the [firmware SDK](../docs/building.md#firmware),
Rust, Python 3, Git and tar. The first run fetches the pinned esp32sim commit.
No serial port, cartridge, game ROM, personal save or previous run is needed.

```sh
sim/run                  # all scenarios
sim/run connect          # one cold boot
sim/run usb recovery     # a selection
```

Each case starts with a fresh 8 MiB flash image. The runner builds the current
development firmware, places the files at the offsets in IDF's
`flasher_args.json`, then runs the S3 mask ROM, bootloader and app. It checks
the ROM ELF against the SHA-256 of the SDK's 20241011 S3 revision 0 file.
The firmware build log and screen PNGs are under `build/sim/`. The PNGs show
the panel RAM at twice native size. Tests inspect the current pixels in memory.

## What each case observes

| Case | Exercise and check |
| --- | --- |
| `blank` | Boot erased storage, see the unpaired screen, press Front, export and reboot. Check the signature, mirrors and unpaired state. |
| `connect` | Open the paired menu with Front. Check the Connect label, press again, see the original course, reopen the menu and compare the save. |
| `settings` | Hold Power, navigate with Side and Front, change the palette and restart. Read back the setting and check the changed pixels. Send a palette-only update with invalid mapping bytes and confirm the controls survive. |
| `motion` | Hold still, then apply a 2 Hz vertical acceleration. Check that the in-game step counter advances only with motion and survives a restart. |
| `sleep` | Wait through the display timeout on battery. Observe a timer wake, a GPIO wake, FIFO reads, a redrawn screen and a separate menu press. Attach USB and check time and save data. |
| `usb` | Send one replacement page and part of the next frame. Check busy status, a cold restart from that point, then timeout and reconnect on the original device. Both paths must retain the old game. |
| `recovery` | Boot damaged storage, see recovery, import a paired image containing escaped bytes, export, reboot and export again. |
| `power-cut` | Reboot after a bank erase, before its publication marker, and immediately after the marker. Only the published bank can contain the new progress. |
| `journal` | Cut power on either side of the last SPI program of a journaled USB import. Check the complete old and new images respectively. |

[The synthetic save](src/save.rs) has a trainer ID and simple graphics in
the original record layouts. Stripes identify Home. A small bar at a distinct
x coordinate identifies each menu choice. These markers let the tests check
where a button press landed without looking at game variables. The USB driver
uses [Desktop's frame encoder and decoder](../crates/sw-host/src/protocol/wire.rs)
through the emulated USB Serial/JTAG peripheral. Image comparisons allow the
two RTC counters and their checksums to advance, and validate both mirrors.

## Simulator boundary

Read the [S3 timing audit](../docs/hardware/esp32s3.md) and
[board notes](../docs/hardware/sticks3.md) before interpreting timings.
The firmware selects RC_FAST/256 for the RTC. The current model uses a
fixed 150 kHz for calibration and sleep. Both runs below share that assumption.

[The runner](run) extracts five crates from
[esp32sim](https://github.com/mikroverk/esp32sim/tree/088308a5b7723eebfb3381d1888e0e920d1a44b9)
and applies [one patch](esp32sim.patch). The generated tree must match the
result byte for byte. If the pin or patch changes, move `build/sim/core`
aside and rerun. The [upstream license](ESP32SIM-LICENSE) applies.

- The CPU yields when the S3 writes RTC sleep enable. Upstream otherwise
  leaves IDF polling for a wake interrupt. The patch also implements clearing
  the RTC raw interrupt bits on a write to INT_CLR.
- The SPI controller reports the bytes made durable by each program or erase.
  The tests replay prefixes of this operation list onto the starting flash
  and cold boot those bytes. They check the complete replay against the live
  flash. Cuts inside a program belong to [the component tests](../tests/storage.c).
- [Board code](src/board.rs) supplies the PM1 registers used by the firmware,
  codec register readback, routed I²C and SPI devices, and the ST7789 glass
  window. The BMI270 checks the configuration upload and samples at the
  selected 25 or 50 Hz. Its FIFO and 25.6 kHz clock follow virtual time.
- [Light sleep](src/sleep.rs) follows the pinned SDK's
  `esp_hw_support/port/esp32s3/rtc_sleep.c` and S3 `rtc_cntl_reg.h`.
  Digital execution stops. The 150 kHz RTC runs until the next alarm or
  external event, respecting the minimum sleep count and enabled GPIO levels.
  The sleep case also runs one RTC tick at a time. Both runs must agree on
  elapsed bus cycles, RTC ticks, menu pixels, USB replies and flash contents.

These are functional checks. The CPU uses upstream's native scheduler and
240 MHz time base. Dynamic CPU frequencies, flash latency, audio quality,
battery consumption, USB enumeration by a physical host and electrical wake
behavior remain outside this model. The motion signal exercises the pedometer
path without establishing real walking accuracy. There is no infrared model.
