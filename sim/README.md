# Booting the StickS3 firmware

This is the application harness from Step 2.5D. During the
[independent simulator work](../TASKS.md#25-build-a-reusable-sticks3-simulator),
leave this integration at that revision. Use the fork's [standalone checks](https://github.com/lumirth/esp32sim/blob/9eb283dfb9de9e0d4302e1033d50dcbfe05cf3c9/docs/k150.md#reproduce-the-checks)
for the board. Reassess the application checks in Step 2.6.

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

[Cargo.toml](Cargo.toml) pins both direct emulator dependencies to one
commit of [the fork](https://github.com/lumirth/esp32sim). The normal run
uses [Cargo.lock](Cargo.lock) with `--locked`. See the [emulator license](ESP32SIM-LICENSE) and the
[Bosch image license](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/esp32s3/src/board/k150/BOSCH-LICENSE). No emulator checkout is required.

For later integration work, the local override accepts a separate checkout.
Use it after recording the independently evaluated emulator revision.

```sh
git clone https://github.com/lumirth/esp32sim.git ../esp32sim
sim/run --esp32sim ../esp32sim sleep journal power-cut
```

The option applies Cargo path patches for this invocation, including uncommitted
edits. Cargo keeps the development lockfile under `build/sim/local/`. Omit the
option to return to the pin. To adopt an evaluated revision, update both
`rev` values together and run `cargo check --manifest-path sim/Cargo.toml`.
Review the lockfile and record the application results separately from
the fork's evidence.

## Test cost

Start with the independent register and device tests in the [fork guide](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/docs/k150.md).
On a local release build the clock, SPI3/USB and flash test binaries each
finished in 10 ms or less after compilation. The K150 tests including the
two Hello World ROM paths took about 100 ms. The separate IDF lock probe
requires its own firmware build.

One warm `sim/run` took 80 seconds including the firmware build check.
The nine scenarios accounted for about 61 seconds, including 29 seconds for
the two sleep runs. Under concurrent builds the scenarios took 181 seconds.
Use the per-case times printed by the runner for planning. Host seconds
do not measure device latency.

## Challenge the checks

Run `sim/check-faults` separately. It uses the pinned fork and disposable
copies of the firmware. A clean control must pass first. Each independent
edit must reach the scenario and produce the expected diagnostic. A build
failure or an unrelated timeout fails the check. Logs stay in `build/sim/`.

| Change in the copy | What catches it |
| --- | --- |
| Remove the first 450 µs wait after clearing power save | The BMI270 reports an early initialization attempt. The resulting device behavior is undocumented. |
| Change G38 PWM to 2.5 kHz | The board reports the routed signal. The application test expects 5 kHz. |
| Flip one bit of the embedded BMI270 image | The board compares the uploaded bytes with its independently sourced Bosch profile. |

## Simulator boundary

[The K150 guide](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/docs/k150.md) gives the board constructor,
primary sources, probe commands and timing sensitivity results. Independent
programs and the runner use the same package, straps, clock inputs and
devices. Stickwalker supplies the flash contents, host actions, motion and
outcome checks. Boot waits up to five simulated seconds for panel enable
and checks the routed backlight. PNGs show the glass window in RGB565.

- The [S3 model](../docs/hardware/esp32s3.md) follows CPU and APB selections.
  One second spans 240 million reference ticks. The sleep scenario checks
  10 and 80 MHz residency, RC_FAST/256 selection and both wake sources.
  [Sleep observations](src/sleep.rs) compare one-edge and batched advancement
  for elapsed time, RTC count, pixels, status, exported save and flash.
- The USB host supplies completed reset, address and configuration requests
  at attach. The firmware sees 1 ms frame events. This leaves host-specific
  enumeration latency and electrical reattachment untested.
- Journal and bank scenarios replay completed operations from the SPI1 log.
  They check the replay against live flash before booting prefixes. The fork
  models WIP, polling, power loss and flash startup. [Storage tests](../tests/storage.c)
  cover assumed partial writes. Exact interrupted bit patterns are unknown.
- The [board](../docs/hardware/sticks3.md) models digital power and device
  state. The sine wave tests step counting under a known input. Battery life,
  gait accuracy, audio quality, analog wake behavior and optical reception
  remain open. The external G5 diode and peers belong to later Connect work.

A passing boot is evidence for the tested sequence. Establish timing margins
with the independent probes before relying on cache, DMA or interrupt latency.
