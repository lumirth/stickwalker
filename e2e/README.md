# Test Stickwalker end to end

Build the firmware with the resident artwork. The ESP-IDF installation provides the ESP32-S3 mask ROM ELF. Put two of your own native EEPROM dumps in `e2e/local/`, which Git ignores: `registered.eeprom`, a paired walker with no Pokémon on a stroll, and `course.eeprom`, a walker with a Pokémon on a stroll. [Build instructions](../docs/building.md)

```sh
python3 e2e/journeys.py \
  .deps/idf-tools/tools/esp-rom-elfs/20241011/esp32s3_rev0_rom.elf build/firmware \
  e2e/local/registered.eeprom e2e/local/course.eeprom
```

Independent journeys run in parallel, one per performance core on macOS and one per core elsewhere (`--jobs N`). Each result prints as it finishes, with its wall time and simulated time. A failure does not stop the run. Journeys that depend on a failed one are skipped, and the summary lists every failure. `--filter PATTERN` runs the journeys whose names match the shell-style pattern, plus the journeys they depend on.

`src/peer.rs` plays the game's side of a send or return. It follows `pokewalker_ir.c` in the [pokeheartgold decompilation](https://github.com/ctrl-cheeb-del/pokeheartgold): the packet framing, the handshake, the walker identity checks, the 128-byte page transfers, LZ10-compressed course pages, and the 100 ms link timeout.

Use `--output DIRECTORY` to keep the screens and packet traces. Add `--pair BEFORE TRACE PREDICTED` to replay a recorded pairing and compare the resulting save against the captured page writes. Flash timing defaults to typical values. Use `--timing maximum` for the datasheet’s worst-case program and erase times at −40 to 85 °C.

## Saves and USB

`python3 e2e/storage.py` compiles the firmware save code with address and undefined-behavior sanitizers. It cuts power during NOR writes and erases, replaces banks, and checks which EEPROM survives each interruption. It requires a C compiler and zlib. Run `cargo test --locked -p sw-host` for the legacy save fixtures and host protocol tests.

To send USB requests through the emulated controller into the running firmware, run the management journey.

```sh
e2e/run /path/to/esp32s3_rev0_rom.elf build/firmware \
  /path/to/registered.bin management build/desktop-management
```

It exports after a pocket walk, abandons transfers, sends malformed frames, imports over a damaged save, and resets the walker. A palette edit must wake the screen and survive a reboot.

## Play, input, and recovery

The gameplay journey plays Radar and Dowsing using the supplied course’s encounter and item thresholds. It catches a Pokémon, checks the inventory after reboot, and returns the stroll to HGSS. Pairing, send, return, and gameplay compare all 65,536 EEPROM bytes in RAM against the decoded flash.

The palette journey checks Amber in both screen orientations. Rapid Confirm and Back presses exercise the speaker after wake and after the amplifier powers down. Settings closes at different game-tick phases to catch a closing press leaking into gameplay.

Recovery journeys enter the USB downloader through the Power button or USB control lines. They also stall the CPU three times to exercise the watchdog, repair damaged application firmware through the mask ROM, and boot back into the game. Unplugging USB during an optical exchange on a depleted battery must preserve the completed transfer across shutdown.

A run's result must not depend on where the host stops the emulator. The emulator advances devices in rounds that stay inside an absolute 1 µs grid, and harnesses stop only on that grid. Within each grid cell, the rounds start at an offset derived from the cell's index. Each round runs CPU0's slice and then CPU1's over the same interval. With fixed offsets, a loop that briefly releases a spinlock could hold it at the end of every slice and lock the other core out, which silicon never does. To check invariance after a scheduler change, run one journey with `SIM_STOP_US=1000` and again with `SIM_STOP_US=10`, both with `SIM_STOP_DUMP=FILE`. The dumped core states must agree wherever both runs stopped. The emulator prices bus and cache stalls only while the infrared waveform runs. Outside it, stalls are dropped as they occur, so a backlog can never freeze a core when a connection starts.

The board model follows the StickS3 schematic, the PM1 register definitions, and the flash timing table. [StickS3 schematic](https://docs.m5stack.com/en/core/StickS3) · [M5PM1 manual](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1207/M5PM1_Datasheet_EN.pdf) · [GD25Q64E timing](https://download.gigadevice.com/Datasheet/DS-00484-GD25Q64E-Rev1.6.pdf)

## Infrared

`python3 e2e/infrared.py` runs `ir_verify`, which compiles the production decoder for the host and feeds it observations from a model of the pad circuit. It replays recorded GPIO5 signals, sweeps capacitance, pull-down resistance, input threshold, photocurrent, ambient light, and timing, and checks a fleet of simulated Sticks, falsifier channels that must stay silent, and the sampler's assembly against the emulator. [Capture provenance](fixtures/README.md)

The pad model solves the pin's stored charge directly, so the result does not depend on how often the sampler reads it. Its noise and bus stalls are random, so one run is one draw. The script runs four fixed noise streams and compares every failing Tier 1 case with `ir_baseline.json`. A new failing case, or a known case that fails on more streams, fails the check. After an intended decoder change, run it with `--record` and review the baseline diff. To inspect one stream, run `e2e/target/release/ir_verify --stream N`. `IR_ONLY=TEXT` runs only the Tier 1 cases whose label contains it (separate several with `|`), and `IR_DUMP=FILE` writes that case's pulses, sampler readings and decoded bytes; a path ending in `/` writes one file per case, named by its job index. The check also runs the firmware with branch and flash-cache costs on both cores and sends the longest packet, 136 bytes, in room light and in daylight, from a moderate signal to one that saturates every pulse. It fails if the receive ring overflows. Set `HEADROOM_AMB`, `HEADROOM_SIGS`, `HEADROOM_LENS` or `HEADROOM_WIRES` with `ir_verify --sweeps-only` to explore other conditions, and `HEADROOM_CURVE=1` or `HEADROOM_PC=1` to print the backlog or CPU0's location each millisecond. The cost model is a model: a dim room costs more in it than on a Stick, so `trace.py inspect` reports each real link's ring peak and decoder cycles per observation.

`python3 e2e/ir_replay.py DIR` replays every dump in `DIR` through the current decoder sources and judges each case by ir_verify's own rule; keep ir_verify's output as `DIR/index.log` to label them. A dump holds the decoder's state at the start of traffic and a digest after every batch, so on the decoder that wrote it the replay is exact and says so. `--trace FILE` prints every decided reading with its background, excess and threshold. On a changed decoder the same readings show what the change does, in seconds rather than a full ir_verify run. `python3 e2e/ir_margins.py DIR` asks the physics instead of the decoder: from the true pulse times, how far each pulse's charge stands above the quiet readings. A failing case with a wide margin there is the decoder's to fix.

`python3 e2e/ir_tools/report_card.py --name NAME` runs ir_verify on all four streams and prints each gated number at its worst beside its gate from [the requirements](../docs/infrared-requirements.md), saving the card under `e2e/local/ir/report/`. `e2e/ir_tools/gate.sh` builds ir_verify and runs only the host sections (real captures, bootstrap, quiet-line false bytes) in about a second. `e2e/ir_tools/cost.sh` builds the cost firmware, prints CPU0's instructions per reading by function in the dark, room light and daylight, and leaves a normal build behind.

Decoder optimizations that must not change a decision sit behind `IR_DECODER_REFERENCE`. `python3 e2e/ir_equivalence.py` builds `ir_verify` both ways, runs every Tier 1 and Tier 2 case on four noise streams, and requires the same decoded bytes and the same decoder state after every batch. `--only` narrows the cases and `--keep DIR` keeps the dumps; set `IR_DUMP_STATE=1` to dump the full state when locating a difference.

The peer journeys link two firmware instances through their simulated emitters and photodiodes. They check discovery collisions, gifts, same-day repeat suppression, and the midnight reset. The base `peers` journey idles through the gift screen's timeout and a full minute before midnight. The optical variants start 30 seconds before midnight and wait for the game to return home, so they spend their time on the three links. To vary the receiver circuit, set `STICK_IR_PATH` to `nominal`, `weak`, `weak-low-trip`, `high-trip`, `wide-pad`, `slow-pad`, `slow-pad-low-trip`, `lamp-room`, `bright`, or `daylight`.

A journey that fails during an exchange writes the receiver's trace as `failed.swtrace`. `python3 e2e/trace.py inspect FILE` prints its timeline, and `python3 e2e/trace.py replay FILE` decodes it again with the production decoder.

The firmware trace keeps only the observations since its last checkpoint, which can miss the start of a long packet. For a whole exchange, set `STICK_OBS_LOG=FILE` and run one journey or scenario with `--filter`, `--path` and `--story`. Each new sampler observation goes to `FILE` as a 20-byte record: the bus cycle it was copied at, then the 12-byte `InfraredObservation`. Once a millisecond, and whenever the driver rearms the decoder for a new receive turn, the decoder's state, read cursor and turn go to `FILE.state`, so a replay can start from any millisecond or turn. `python3 e2e/ir_tools/obs_replay.py --continuous FILE REPLY` replays a whole log through the current decoder, turn by turn, and says which reply first fails; `--dump DIR` writes the failing turn for `e2e/ir_replay.py --trace`. With two Sticks, the second one writes `FILE.1`. `STICK_PULSE_LOG=FILE` appends every light pulse the model schedules, one `on off scale self 940nm` line each, which gives the bytes the peer actually sent. Both read memory without simulated cost, so the run is the same with or without them.

The emulator skips sampler polls that the optics model proves will read high. Set `ESP32SIM_NO_POLL_SKIP=1` to evaluate every poll. Both settings produce the same receipts, so comparing them checks the skip.

For changes to cartridge discovery, retries, or IR timing, run the HGSS connection scenarios.

```sh
python3 e2e/connections.py .deps/idf-tools/tools/esp-rom-elfs/20241011/esp32s3_rev0_rom.elf \
  build/firmware e2e/local/registered.eeprom e2e/local/course.eeprom --seed 1
```

Hot startup runs on the weak, slow-pad, and bright optical paths and must accept the first reply at a 140 µs turnaround. The other stories use 380 µs, one path each: delayed alignment on weak, a damaged burst on slow-pad, and an absent peer on bright. After a failed transfer, the next attempt must succeed in the same boot. Return starts from the flash produced by send. After the first return, the runner cold-boots to check the pairing and course survive.

Scenarios run in parallel, one per CPU core by default (`--jobs N`), and each result prints as it finishes. `--story hot|delayed|glitch|retry` and `--path weak|slow-pad|bright|nominal`, each repeatable, run every combination of the ones given. The seed controls bus delays and optical noise. A failure preserves traces under `build/connection-failure-*` and prints the seed.

## Buffered motion and pocket energy

After `journeys.py` produces `send/flash.bin`, run the motion comparison.

```sh
python3 e2e/motion.py /path/to/esp32s3_rev0_rom.elf build/firmware \
  /path/to/journeys/send/flash.bin build/motion
```

The runner feeds the same acceleration trace across midnight with frequent timer wakes and four-second batches. It compares total, daily, and archived steps at nominal and ±1.5% sensor clock rates. It also checks pickup after rest, button wake, and an overwritten FIFO. Use `--reference-firmware /path/to/earlier/build` for comparison with another firmware build. Set `STICK_POWER_BASELINE=1` when running `pocket-walk` on firmware that predates FIFO batching.

`residency.csv` records sleep entries, active CPU time, sensor and PM1 traffic, and the fraction of time the flash rail is off. It estimates component current from those observations. The sleep/wake journey presses Front and Side at different times during sleep, checks the panel and USB, and rejects flash power-off intervals shorter than 2 ms. [Power budget and assumptions](../docs/architecture.md#pocket-power-budget)
