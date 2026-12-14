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

The build produces a development package in `dist/firmware/`. Open the `.swfw` file with **Device → Open Firmware…** in Stickwalker Desktop.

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
tools/build.sh --rom /path/to/pokewalker-rom.bin build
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
cargo fmt --all -- --check
cargo fmt --manifest-path sim/Cargo.toml --all -- --check
cargo clippy --locked --workspace --all-targets -- -D warnings
cargo clippy --locked --release --manifest-path sim/Cargo.toml --features g5 --all-targets -- -D warnings
cargo test --locked --workspace
python3 tests/sources.py
python3 tests/port.py
python3 tests/simulator.py
infrared/run check match route twins
infrared/run --check-reads field --first 3912873 --count 4 --timing grid --noise-mv 2
python3 tests/firmware.py
python3 tools/lint_text.py
tools/build.sh build
cargo test --release --locked --manifest-path sim/Cargo.toml --features g5 --all-targets
infrared/run compiled
sim/run --firmware dist/firmware/*.swfw connect weak shade receipt
```

The [source guide](../SOURCES.md) checks run offline without downloading reference material.

The [infrared lab](../infrared/README.md) uses Python, Git and a C11
compiler. `infrared/run check` runs the optics, sampling and peer checks
with address and undefined-behavior sanitizers. The [protocol checks](protocol.md)
verify a pair of cancelling bit errors that the game accepts and stores.
`match` substitutes the game for one original on the first-attempt grid.
`twins` replaces both. `route` follows the same walk through five actions.
Use `--check-reads` to carry a second circuit through every probe and
compare its individual readings and electrical state with the accelerated
calculation. With the SDK installed, the Rust tests compare the native
sampling schedule to the firmware assembly running on the K150.
`compiled` runs standalone probes on that same board.

The [port workflow](../pokewalker/README.md) tests use Python and Git. The firmware tests need a C compiler with address and undefined-behavior sanitizers and zlib. They exercise boot recovery, native record layouts, button mappings and USB commands. They interrupt flash operations and check the recovered image with the Desktop reader. The USB checks call the command handler directly, bypassing the serial transport.

The [simulator](../sim/README.md) boots the compiled app from the S3 ROM.
Run `sim/run connect` to rebuild and play one scenario, or omit scenario
names for the full suite. `--firmware` boots an existing package. Use
`sim/check-faults` to exercise the checks with deliberate firmware errors.

## Qualify a build

```sh
infrared/run qualify --full
sim/run --firmware dist/firmware/*.swfw
python3 tools/replay.py build/sim/*/*.swir
```

The [comparison](../infrared/qualification.md) asks how often the first
attempt works, how long it takes and what both players keep. Omit `--full`
for a smaller sample. Both `qualify` and `sim/run` start fresh by default.
Use `--resume` to reuse intact results from identical inputs. Use
`--output DIR` to keep runs separate. For example, keep one directory
per assembly range and use `infrared/run review DIR1 DIR2` to score the
combined sample.

See [release instructions](../crates/sw-desktop/release.md) for signing and distribution.
