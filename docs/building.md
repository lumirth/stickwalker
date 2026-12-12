# Build and test Stickwalker

Run the commands from the repository root. The Rust workspace contains the desktop app and its USB host library. The firmware uses ESP-IDF for the ESP32-S3.

## Firmware

Use the pinned ESP-IDF checkout. If you already have that SDK, set `IDF_PATH` and `IDF_TOOLS_PATH` and skip the installation.

```sh
git clone https://github.com/espressif/esp-idf.git .deps/esp-idf
git -C .deps/esp-idf checkout fcae32885b0296b32044cb99ecbdc50d98dddb83
git -C .deps/esp-idf submodule update --init --recursive
IDF_TOOLS_PATH="$PWD/.deps/idf-tools" .deps/esp-idf/install.sh esp32s3
tools/build.sh build
```

The build produces a development package in `dist/firmware/`. Open the `.swfw` file with **Device → Open Firmware…** in Stickwalker Desktop. Connect is unavailable and CMake rejects release versions until the [infrared port](../TASKS.md) passes qualification.

### Flash a local build over USB

Use Desktop to migrate a save from an earlier Stickwalker preview. To write a local build directly to a Stick with the current partition layout, put it in download mode and set `PORT` to its serial port. Run esptool in the ESP-IDF Python environment. [USB recovery](recovery.md)

```sh
cd build/firmware
python -m esptool --chip esp32s3 --port "$PORT" \
  --before no_reset --after watchdog_reset write_flash @flash_args
```

## Original artwork

The default build includes placeholder artwork. To use the built-in graphics from your own 48 KiB Pokéwalker ROM, extract them locally and rebuild.

```sh
python3 tools/extract_resident.py /path/to/pokewalker-rom.bin
tools/build.sh -DSW_RESIDENT_ASSETS_HEADER="$PWD/assets/local/rom_assets.h" build
```

## Desktop

Run `cargo run --locked -p sw-desktop`. In a debug build, press Cmd/Ctrl+1 through 8 to preview the device states and Cmd/Ctrl+0 to return to the connected Stick.

On Windows and Linux, run `python3 tools/package.py desktop` to package a build. On macOS, install the Finder disk image tools first.

```sh
python3 -m venv build/dmg-tools
build/dmg-tools/bin/pip install -r tools/requirements-macos.txt
build/dmg-tools/bin/python tools/package.py desktop
```

## Checks

```sh
cargo clippy --locked --workspace --all-targets -- -D warnings
cargo test --locked --workspace
python3 tests/sources.py
python3 tests/port.py
python3 tests/optics.py
python3 tests/peers.py
python3 tests/firmware.py
python3 tools/lint_text.py
tools/build.sh build
sim/run
```

The [source guide](../SOURCES.md) checks run offline without downloading reference material.

The [optics tests](../infrared/README.md) run with Python and a C compiler
with address and undefined-behavior sanitizers. They require no original
game sources or assets.

The [peer tests](protocol.md) run offline with Git, Python and a C compiler with
address and undefined-behavior sanitizers. They use temporary synthetic saves
and include [continuous optical exchanges](../infrared/peers.md).
The incorrect acceptance they report is an observed limitation of the original
checksum. The test checks the exact bytes stored after the error.

The [port workflow](../pokewalker/README.md) tests use Python and Git. The firmware tests need a C compiler with address and undefined-behavior sanitizers and zlib. They exercise boot recovery, native record layouts, button mappings and USB commands. They interrupt flash operations and check the recovered image with the Desktop reader. The USB checks call the command handler directly, bypassing the serial transport.

The [simulator](../sim/README.md) boots the compiled app and exercises the board, screen, sleep, USB transport and save recovery. Run `sim/run connect` for a single scenario or `sim/run` for the full suite. It uses the SDK's S3 ROM and the default placeholder artwork. Connect is unavailable in this build.

See [release instructions](../crates/sw-desktop/release.md) for signing and distribution.
