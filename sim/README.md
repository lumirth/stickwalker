# Booting the StickS3 firmware

Run from the repo root with the [firmware SDK](../docs/building.md#firmware),
Rust from rustup and Python 3.11 or newer. Cargo fetches the pinned esp32sim commit.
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

## Working on esp32sim

[Cargo.toml](Cargo.toml) pins all three direct emulator dependencies to one
commit of [the fork](https://github.com/lumirth/esp32sim). The normal run
uses [Cargo.lock](Cargo.lock) with `--locked`. The [upstream license](ESP32SIM-LICENSE)
applies. No emulator checkout is required.

To edit the emulator alongside Stickwalker, use a separate clone.

```sh
git clone https://github.com/lumirth/esp32sim.git ../esp32sim
sim/run --esp32sim ../esp32sim sleep journal power-cut
```

The option applies Cargo path patches for this invocation, including uncommitted
edits. Cargo keeps the development lockfile under `build/sim/local/`. Omit the
option to return to the pin. To adopt a change, run the [fork tests](https://github.com/lumirth/esp32sim#esp32sim),
push the emulator commit, update the three `rev` values together and run
`cargo check --manifest-path sim/Cargo.toml`. Review the lockfile and run
`sim/run` before committing both files.

## Simulator boundary

Read the [S3 timing audit](../docs/hardware/esp32s3.md) and
[board notes](../docs/hardware/sticks3.md) before interpreting timings.
The firmware selects RC_FAST/256 for the RTC. The current model uses a
fixed 150 kHz for calibration and sleep. Both runs below share that assumption.

- The native scheduler yields at a round boundary when the RTC requests
  light sleep. The host advances the sleeping device. The RTC latches enabled
  wake sources and handles interrupt status and write-one-to-clear bits.
- A simulated USB serial host can be unplugged. Changing the USB PHY owner
  or resetting the chip must preserve that choice. The sleep case checks
  the host stays absent on battery before testing a button wake.
- The journal and bank tests enable SPI1 logging to capture the resulting
  bytes of each completed program or erase. They replay prefixes onto the
  starting flash and cold boot those bytes. The full replay must match live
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
