# Play on a simulated StickS3

The simulator runs the same ESP32-S3 boot ROM, bootloader and application
that a Stick runs. Choose a firmware package or build the current tree.
You need the [firmware SDK](../docs/building.md#firmware), Rust and Python
3.11 or newer. Each scenario supplies its own flash and player actions.
The peers, game saves and artwork for the experiments all come from code.

```sh
sim/run --list
sim/run connect
sim/run --time ir_decode --time esp_partition_write walk
sim/run --slow-flash --double-cost --apb-phase 2 contrast receipt
sim/run --firmware dist/firmware/*.swfw --jobs 2 journey twins
sim/run --firmware dist/firmware/*.swfw --time ir_decode weak
```

Run from the repository root. Omit the names to play all scenarios.
A run starts from the same 8 MiB flash image in every process. The
runner checks the SDK's 20241011 revision 0 ROM by SHA-256. For a
package, it runs the [firmware checks](../tools/package.py) and lays
out the bootloader, table and application at the manifest offsets. For a
local build, IDF supplies the offsets in `flasher_args.json`.

The default output directory is `build/sim/`. Use `--output DIR` to
keep a particular experiment. Look in `summary.txt` for the flash hash,
timing settings and wall times. Each scenario produces `run.log` and
can write panel PNGs and [Connect reports](../docs/reports.md).
Selecting several scenarios gives each a subdirectory. Independent
processes can run concurrently, up to four by default. Use `--jobs 1`
for a sequential run. The executable and flash image stay fixed across
the run, even during a subsequent build.

For a fresh experiment run the command as written. To finish one you
interrupted, repeat it with `--resume`. The runner checks each case’s
`stick-sim.json` against the executable, ROM, full flash image, timing
settings, case name and every saved output. It reports a match as
`Resumed`. A missing screen, changed bus price or failed attempt sends
the case back through boot. Keep the same output path and selection.
You can change the number of jobs.

## Two views of a conversation

[The K150 model](https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/src/board/k150/mod.rs)
supplies the processor, rails, straps, clocks, flash, display, motion
sensor, buttons and GPIO. [The first application trial](held-out.md)
explains how the board was evaluated using unrelated programs before
Stickwalker booted. The board runs without the game or the optical attachment.

[The optical attachment](src/optical.rs) watches actual GPIO and RMT
activity. Its inputs are physical. Read the DMA words to recover
G46's pulse levels and durations. Propagate that light through the
[optics and the other device](../infrared/bench/port.c). Advance the
external diode through each load change and dedicated input read.
Only the resulting pad level reaches the processor. A second Stick
runs a second machine. The two clocks synchronize to exchange light.
In `approach` both machines keep running while the aim changes.
Each flash travels along the ray for its own launch time. A probe
can arrive while its answer still falls short.

[The observer](../infrared/bench/observer.c) has a different job.
What did each end deliver, what does the display say, and what remains
after a cold boot? Read the partner's record of the conversation, the
panel memory, the NOR contents and the same USB exports available to
Desktop. The byte comparison accounts for which device was listening
during discovery and which terminal replies the cartridge waits for.
Unexpected peer results save `unexpected.swir` for replay. After a
multi-case run, `python3 tools/replay.py build/sim/*/*.swir` checks the
socket, calibration and retained reader decision across all downloads
through the same renderer as Desktop.

## Reading the clocks

The default `--service` schedule charges for taken branches, load
dependencies, cache misses, peripheral accesses and DMA contention.
One cycle of an active 240 MHz CPU takes 4.17 ns. At 80 MHz quad I/O,
an uncached 32-byte read takes 8 command, 6 address, 6 dummy and 64
payload clocks. That's 252 reference ticks. The [schedule](src/main.rs)
uses 9 reference ticks per peripheral access. Try `--mmio 6` or
`--mmio 12`. With `--apb-phase 0`, `1` or `2`, G5 writes land
on the latest 80 MHz edge at the chosen phase. The dedicated input
retains CPU resolution.

Use `--double-cost` to charge two issue cycles, `--slow-flash` to
stretch program and erase, and `--ideal` to isolate instruction count
without service costs. The ideal schedule batches up to 64 instructions.
`--fine` reduces that batch to one and advances a sleeping RTC one tick
at a time. [The timing evidence](../docs/hardware/esp32s3.md) explains
why the costs are varied. The useful comparison is whether a decision
or deadline changes.

Use `--time NAME` once per nonrecursive, exported LX7 windowed function.
Keep the corresponding `build/firmware/stickwalker.elf` for this. The
runner checks its SHA-256 against the digest in the booted application
before using its symbols. That lets us time the exact package we play.
The observer reads the PC and CALL8
return address while the optical attachment is present. Inclusive time
includes callees, interrupts, stalls and scheduling delays. For
`ir_decode`, the observer also divides time by the actual number of
retained samples. Compare with [the native experiment](../infrared/qualify/play.c),
which charges for the same work across many more physical assemblies.

Two timings need only the peripheral observer and work with a packaged
build. Measure the interval from our last RMT stop bit to releasing G5
for the first sample. Then measure from the start of one transmission
to the **end** of our next one. In an alternating exchange this longer
interval contains the peer’s response, all of our thinking, saving and
drawing, and both of our trains. It bounds the wait a partner experiences
even when a scheduler switch falls in the middle. Compare it to the
[walker's 3,201 ticks](../docs/protocol.md#walker-time) or the
[DS worker's 100 ms](../docs/protocol.md#the-ds-game-and-the-cartridge).
A repeated discovery after silence includes an intentional timeout,
so check the reported TX number.

## What each case observes

[The cartridge's miniature language pack](src/language.rs) supplies
menu and result artwork in the same EEPROM slots as the game's text.
Look for the requested words anywhere on the panel in the player's
palette. A rejection, twenty unanswered probes, an interrupted meeting
and a second visit all leave a perfectly readable screen. Only the
words tell us which result the game chose.

| Case | Exercise and check |
| --- | --- |
| `journey` | On battery, pair and receive a first walk, meet an original walker, collect gifts, return the companion, then go for another walk. Follow the animation back to the uploaded course. Replay every flash operation in each action, checking that the complete new game becomes visible before the last transmission. Connect USB only at the end. |
| `pair`, `reset` | Cancel partway through first registration, pair again from the unpaired screen, and separately reset from the cartridge. Check replies, identity and retained data. |
| `walk`, `lead` | Meet a walker in each role. In `lead` move out to 10 cm and vary the background at 120 Hz. |
| `visitors` | Shift a full Trainer House history and earn a gift. |
| `weak`, `bright`, `contrast` | Try a 0.9 mW/sr older walker, 490 µW/cm² steady illumination, then a dim walker 10° off axis against a rippling bright background. Change pad, wiring, leakage, pulse width and clock. |
| `shade` | Move a shadow across the [thermal source](../infrared/illumination.md) at 2 Hz. Check all turns while the background current swings between 9.96 and 23.15 µA. |
| `twins` | Line up the diode tips on independently booted Sticks, meet, check reciprocal records and gifts, reboot and reverse roles. The other player's record must prevent a second gift. |
| `simultaneous` | Match the two assemblies and press at the same instant. Count consecutive overlaps on the RMT timeline. Require an answer to the first clear probe, then check every delivered byte and packet boundary. |
| `approach` | Start 175 ms apart, turn into view from 65° off aim and correct a small overshoot. Compare both reports from the successful handshake through the last receipt. Reboot both devices and check the records and gifts. |
| `interrupted` | Block the last walker confirmation. Check the original's reward, the Stick's unchanged save and the game's connection error. |
| `collection` | Block the Game Card’s gift commit, deliver the following close, and check its receipt of the inventory, Watts and visitor records against the unchanged Stick, the game's result and the exported report. |
| `receipt` | Replay every actual flash write. A gift and the rest of the visit must appear together, before the final optical receipt. Boot on both sides of publication. |
| `socket` | Remove, reverse and refit the diode on the Connect menu. Flip the screen and change the palette. The warnings should face the player and stay next to the physical socket. Try darkness and light strong enough to defeat the pull-up. |
| `wiring` | Clamp G5 during recharge, read the original connection error, remove the diode, then download the pre-attempt inspection. Correct the wiring and try again under bright light. |
| `blank` | Boot erased storage and cancel during the course upload. The Stick should stay unpaired and the cartridge should time out after its unanswered page. Verify the save before and after reboot. |
| `cancel` | Send complete 40 ms Side and Front taps inside the masked listen, check the unchanged save and try again. |
| `silent`, `empty` | Let all twenty probes go unanswered, with a seated diode and with a bare contact. Check the report, the game's no-partner message and the return to play. With the diode fitted, switch a load every millisecond during the search, then reopen Connect under brighter light and reach the cartridge on the first probe. |
| `connect` | Open the paired menu with Front. Read the Connect label, press again, read both lines of the refusal while the continue cursor blinks, dismiss it, see the original course, reopen the menu and compare the save. |
| `settings` | Hold Power, navigate with Side and Front, change the palette, try each wiring state in the diode guide and restart. Read back the setting and check the changed pixels. Send a palette-only update with invalid mapping bytes and confirm the controls survive. |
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

With the [firmware SDK](../docs/building.md#firmware) and a native C
compiler, run `infrared/run compiled`. The [LX7 loop](../infrared/lx7/sample.S)
samples a simulated photodiode and stores the results in guest memory.
The [host](../infrared/g5.md) checks timing and reads the words. This
experiment needs neither the game nor the ROM.

To check the fast model of the **production** loop, run

```sh
cargo test --locked --release --manifest-path sim/Cargo.toml --features g5 native_schedule_matches_the_lx7
```

Give [the two machines](../infrared/lx7/schedule.rs) the same sequence of
pin levels. One executes [the assembly](../main/infrared/measure.S).
The other [computes the event times](../infrared/qualify/sampler.c).
Compare load changes, every read, stored counts and times, trigger
index, bank count and return time. Five load patterns, two instruction
prices, three MMIO prices, three bus phases and three exits give 270
comparisons. A final one fills the buffer. The clock runs through
CCOUNT wrap. Agreement here lets the optical studies ask a separate
question about the voltage at each of those instants.

Use `infrared/run assembly placement ambient turn` for the extended
controls. The [lab guide](../infrared/README.md#choose-a-question) covers
the experiments and the separate live peer comparisons.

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
the timing claims. See [the trial](held-out.md) for the first boot costs.

## Challenge the checks

Run `sim/check-faults` for all deliberate mistakes or select edits
with `sim/check-faults pulse fixed receipt`. This builds a disposable
copy of the firmware and boots the packaged result on the same K150
with the same peer. Each clean control must pass before any mutation.
Each change must then reach the scenario and trigger its specific
observation. Build failures and unrelated timeouts fail the test.
Read the logs and replay the reports under `build/sim/faults/`.

| Change in the copy | What catches it |
| --- | --- |
| Halve each outgoing pulse | The observer measures the high interval at G46. |
| Omit the tracking limits when entering the assembly loop | The Stick can still recalibrate before sending. It loses the moving background while listening in `shade` and the partner cannot finish the visit. |
| Publish after confirming the visit | The same gift survives a reboot, but `receipt` discovers that the last transmission started too early. |
| Remove the first 450 µs wait after clearing power save | The BMI270 reports an early initialization attempt. The resulting device behavior is undocumented. |
| Force G38 PWM duty to zero | The panel is enabled but has no illumination. |
| Leave a single low tick per backlight period | The observer sees G38 still switching while G5 is listening. |
| Skip brightness compensation | The displayed palette gets brighter during Connect. |
| Drive the spare input bits high | Check the GPIO matrix before summing the eight dedicated reads. |
| Let one dip open a burst | A periodic electrical disturbance spoils the quiet search in `silent`. |
| Hold the unfinished import for another minute | Identify still reports busy after reconnect. |
| Flip one bit of the embedded BMI270 image | The board compares the uploaded bytes with its independently sourced Bosch profile. |

## Other board observations

The [timeline](https://github.com/lumirth/esp32sim/blob/6ea7b81b4188e27cfa527f2cf06c6a7a3e852b2a/esp32s3/src/timeline.rs)
schedules button contacts, releases, active execution and RTC wakes.
The host delivers reset, address and configuration at USB attach. The
firmware sees 1 ms frame events. The [flash journal](../docs/storage.md)
experiments boot prefixes of the SPI1 operation log. Complement those
with [partial writes and driver errors](../tests/storage.c).

For power sequencing, sleep and board variation, start with the
[rail and reset checks](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-power.md)
and [mixed workloads](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-challenge.md).
For G5 see [input paths](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-inputs.md)
and [dedicated routing](../infrared/g5.md#dedicated-input).
