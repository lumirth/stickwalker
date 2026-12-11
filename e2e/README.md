# Test Stickwalker end to end

The journeys run the real firmware in an ESP32-S3 emulator with a model of the StickS3 board: its power chip, motion sensor, flash, screen and infrared pad. Build the firmware with the resident artwork, and put two of your own EEPROM dumps in `e2e/local/`, which Git ignores: `registered.eeprom`, a paired walker with no Pokémon on a stroll, and `course.eeprom`, one with a Pokémon on a stroll. [Build instructions](../docs/building.md)

```sh
python3 e2e/journeys.py \
  .deps/idf-tools/tools/esp-rom-elfs/20241011/esp32s3_rev0_rom.elf build/firmware \
  e2e/local/registered.eeprom e2e/local/course.eeprom
```

`journeys.py --help` lists its options, and `e2e/target/release/stickwalker-e2e --help` lists the environment variables that vary a journey's board and peer. The binaries refuse to run if they were built from other sources than the tree's.

`src/peer.rs` plays the game's side of a send or return. It follows `pokewalker_ir.c` in the [pokeheartgold decompilation](https://github.com/ctrl-cheeb-del/pokeheartgold). The board model follows the [StickS3 schematic](https://docs.m5stack.com/en/core/StickS3), the [M5PM1 manual](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1207/M5PM1_Datasheet_EN.pdf) and the [GD25Q64E timing](https://download.gigadevice.com/Datasheet/DS-00484-GD25Q64E-Rev1.6.pdf).

## Saves and USB

`python3 e2e/storage.py` compiles the firmware's save code with sanitizers and cuts power during every flash write and erase, then checks which EEPROM survives. `cargo test --locked -p sw-host` covers the legacy save fixtures and the host protocol. The `management` journey sends USB requests through the emulated controller into the running firmware.

## Infrared

`python3 e2e/infrared.py` checks the receiver against [its requirements](../docs/infrared-requirements.md). It runs `ir_verify`, which compiles the production decoder for the host and feeds it readings from a model of the pad circuit: recorded GPIO5 captures ([provenance](fixtures/README.md)), sweeps of every circuit and light quantity, a fleet of simulated Sticks, falsifiers that must stay silent, and the firmware itself under priced CPU costs. Its noise is random, so the script runs several noise streams; `--quick` runs fewer. `ir_verify --help` lists what narrows a run and what it can dump.

To find why a case fails:

- `python3 e2e/ir_replay.py DIR` replays the dumps `IR_DUMP` wrote through the current decoder sources, in seconds. `python3 e2e/ir_margins.py DIR` asks the physics instead: how far each pulse stands above the quiet readings. A failing case with a wide margin is the decoder's to fix.
- `e2e/ir_tools/gate.sh` runs only the host sections in about a second. `e2e/ir_tools/report_card.py` prints each gated number at its worst beside its gate. `e2e/ir_tools/cost.sh` prints CPU0's instructions per reading by function.
- A journey that fails during an exchange writes `failed.swtrace`, and Desktop saves a real link's trace from **Device → Diagnostics**. `python3 e2e/trace.py inspect FILE` prints its timeline and `replay FILE` decodes it again. For a whole exchange, log every reading with `STICK_OBS_LOG` and replay it with `python3 e2e/ir_tools/obs_replay.py --continuous`.

The peer journeys link two firmware instances through their simulated emitters and photodiodes. `python3 e2e/connections.py` runs the HGSS connection scenarios (hot start, delayed alignment, a damaged burst, an absent peer) on several optical paths; run it after changing discovery, retries or infrared timing.

## Motion and pocket energy

After `journeys.py` produces `send/flash.bin`, `python3 e2e/motion.py` feeds one acceleration trace across midnight, with timer wakes and four-second batches, and compares the steps counted at nominal and skewed sensor clocks. The `pocket-walk` journey writes `residency.csv`, which estimates current from sleep entries, CPU time, bus traffic and the flash rail.
