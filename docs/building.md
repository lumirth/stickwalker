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

For a first change, start with `tools/check`. It runs the same commands
as CI and stops at the first failure. Name one or more groups to narrow
the run. Add `--verbose` to follow each command as it runs.

```sh
tools/check
tools/check firmware infrared
tools/check board
```

The default groups run on macOS and Linux with Python 3.11+, Git, Rust
(including rustfmt and Clippy), a C11 compiler with address and undefined
behavior sanitizers, and zlib. On Linux install the [Desktop build
dependencies](../.github/workflows/ci.yml) too. On Windows use
`python tools/check desktop` for the Rust workspace.

| Group | What it checks |
| --- | --- |
| `docs` | Offline [source catalog](../SOURCES.md), local links, headings and comments. |
| `firmware` | [Native adaptations](../pokewalker/README.md), boot, buttons, saves and USB. Interrupt flash writes and read the recovered image with Desktop's code. |
| `infrared` | [Optics and peer models](../infrared/README.md), decoding, game exchanges and the qualification tools. Compare accelerated and direct calculations at every read. |
| `desktop` | Format, lint and test the host library and Desktop. |
| `board` (separate) | With the [SDK](#firmware), run the Rust simulator checks and drive the native sampler and compiled LX7 loop with identical pin levels. Compare each register operation, timestamp and count. |

Why check the sampler twice? In the first comparison the schedule is
fixed. We want to know whether two ways of computing the voltage agree
when the pin is almost exactly at threshold. In the second we supply
the logic levels ourselves. A wrong timestamp or a missing write is
now visible even if neither would have changed a decoded byte.

To follow a Connect change into the game, try these in order.

```sh
infrared/run check
infrared/run match route twins
sim/run connect
```

The first runs the component checks under sanitizers. The second replaces
one walker, follows a walk through five actions, then replaces both
walkers. The last builds firmware and [boots it from the S3 ROM](../sim/README.md).
Use `sim/run --list` to see the other scenarios. `sim/check-faults`
builds deliberately broken copies of the firmware and checks that
the observer spots the faults.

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
