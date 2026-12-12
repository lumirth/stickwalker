# Booting the StickS3 firmware

The harness boots Stickwalker on [the frozen K150](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-freeze.md).
[The first trial](held-out.md) records the predictions, failures and follow-up
checks. Use the fork's [independent workloads](https://github.com/lumirth/esp32sim/tree/b97347db/docs/evidence/k150-freeze)
to evaluate the board itself.

Run from the repo root with the [firmware SDK](../docs/building.md#firmware),
Rust from rustup and Python 3.11 or newer. Cargo fetches the pinned esp32sim commit.
No serial port, cartridge, game ROM, personal save or previous run is needed.

```sh
sim/run                  # all scenarios
sim/run connect          # one cold boot
sim/run usb recovery     # a selection
sim/run --fine sleep     # one instruction per core, one sleeping RTC edge
sim/run --double-cost motion
sim/run --slow-flash recovery
sim/run --slow-flash --fine recovery
```

The default schedule allows 64 instructions per core at one cycle each.
`--fine` changes scheduling, `--double-cost` changes issue cost and
`--slow-flash` changes program and erase times. Combine them to investigate
a timing-sensitive result. Keep a given board profile through cold boots.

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
through the emulated USB Serial/JTAG peripheral. The runner uses the same
[reply budgets](../crates/sw-host/src/protocol/wire.rs) as Desktop and polls
every 10 simulated ms. EEPROM comparisons validate both mirrors and their
checksums. The calendar may advance. The sleep case also requires the
original game’s minute counter to tick once.

## Standalone G5 experiment

With the [firmware SDK](../docs/building.md#firmware) installed, run
the [independent sampler](examples/g5.S) with a simulated photodiode.
The optional feature uses the Xtensa assembler and a native C compiler.
It needs neither the ROM nor the game. See [what the readouts mean](../infrared/g5.md).

```sh
cargo run --release --locked --manifest-path sim/Cargo.toml --features g5 --example g5
```

Append `-- --placement` to run the [compiled quiet calibration
study](../infrared/placement.md) separately. It expands the short
controls with threshold, recharge, background and dark exposure sweeps.

Append `-- --ambient` to study [background-driven crossings](../infrared/illumination.md).
Compare floating G5 with a continuous or delayed pull-up. Each score
lists distinct flashes detected, stray gates and flags with a changed
reference, for two fixed thresholds and the local comparison.

Append `-- --turn` to [observe G46 alongside G5](../infrared/turnaround.md).
The sampler retains nine G5 reads and one G46 marker per word.
The host supplies a digital transmit pattern and imposes its effects
on the node separately. Compare with `python3 tests/peers.py --turns`
for the timing of the original conversations.

Append `-- --conversation` for the [assembled measurement and desktop
reader](../infrared/conversation.md#what-the-processor-has-actually-done).
Check issue times, reprice the same program and compare a visible stall
with an equally long delay confined to the pad. The separate continuous
peer experiment runs with `python3 tests/peers.py --life`.

## Working on esp32sim

[Cargo.toml](Cargo.toml) pins all direct emulator dependencies to one
commit of [the fork](https://github.com/lumirth/esp32sim). The normal run
uses [Cargo.lock](Cargo.lock) with `--locked`. See the [emulator license](ESP32SIM-LICENSE) and the
[Bosch image license](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/src/board/k150/BOSCH-LICENSE). No emulator checkout is required.

The local override accepts a separate checkout for integration work.
Establish expected behavior from component evidence and independent programs
in the fork. Keep Stickwalker out of model selection and calibration.
If a firmware run exposes a discrepancy, isolate the hardware question
with a standalone probe. Record the evaluated revision before testing
the application. Agreement between accelerated and fine runs checks the
optimization. It leaves the underlying timing assumptions open.

```sh
git clone https://github.com/lumirth/esp32sim.git ../esp32sim
sim/run --esp32sim ../esp32sim sleep journal power-cut
```

The option applies Cargo path patches for this invocation, including uncommitted
edits. Cargo keeps the development lockfile under `build/sim/local/`. Omit the
option to return to the pin. To adopt an evaluated revision, update all
`rev` values together and run `cargo check --manifest-path sim/Cargo.toml`.
Review the lockfile and record the application results separately from
the fork's evidence.

## Test cost

Use `cargo test --locked --manifest-path sim/Cargo.toml` for the save
comparison tests and `cargo test --locked -p sw-host` for Desktop. Neither
needs a ROM. Use a single scenario for routine integration work. Every
restart runs a fresh boot from the mask ROM. The runner reports wall time
per case separately from simulated milliseconds. Polling resolution limits
the timing claims. See [the trial](held-out.md) for measured costs.

## Challenge the checks

Run `sim/check-faults` separately. It uses the pinned fork and disposable
copies of the firmware. Clean blank and USB controls must pass first. Each independent
edit must reach the scenario and produce the expected diagnostic. A build
failure or an unrelated timeout fails the check. Logs stay in `build/sim/`.

| Change in the copy | What catches it |
| --- | --- |
| Remove the first 450 µs wait after clearing power save | The BMI270 reports an early initialization attempt. The resulting device behavior is undocumented. |
| Force G38 PWM duty to zero | The panel is enabled but has no illumination. |
| Hold the unfinished import for another minute | Identify still reports busy after reconnect. |
| Flip one bit of the embedded BMI270 image | The board compares the uploaded bytes with its independently sourced Bosch profile. |

## Simulator boundary

The [same K150 constructor](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/src/board/k150/mod.rs)
supplies package, straps, clocks, rails and devices to Stickwalker and
independent programs. The app harness supplies flash contents, USB host
actions, button presses, motion and observations. Boot polls for an enabled
panel and a routed, nonzero backlight for up to five simulated seconds.

- The [S3 timeline](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/src/timeline.rs)
  schedules button contacts and releases, active execution and RTC wakes.
  Tests check visible actions, timer and GPIO wakes and saved time.
  Instruction timing, oscillator bounds and wake races need [separate evidence](../docs/hardware/esp32s3.md).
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
  remain open. See the independent [rail and reset checks](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-power.md)
  and [mixed workloads](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-challenge.md).
- The [G5 input experiments](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-inputs.md)
  cover selected pad and PCNT paths. The pinned fork adds
  [dedicated input routing](../infrared/g5.md#dedicated-input) beyond that freeze.
  Capture, ADC and touch still need independent evidence. Missing emulator behavior
  cannot disqualify hardware. The [diode, light and peers](../docs/infrared-research.md)
  belong here in Stickwalker, outside the K150 board model.

A passing boot is evidence for the tested sequence. Establish timing margins
with the independent probes before relying on cache, DMA or interrupt latency.
