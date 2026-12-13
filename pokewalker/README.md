# Editing the Pokéwalker port

[upstream/](upstream/) is a byte-for-byte copy of the selected sources from
[pw](https://github.com/lumirth/pw/tree/6dc7bc09950078fa3fe0dffa4dae34e9549a99da).
Each change to an original file lives beside its peers in [patches/](patches/),
under the same relative path with `.patch` appended. For example, the
[radar change](patches/src/application/pw_pokeradar.c.patch) removes two
byte swaps because the Stick reads those little-endian thresholds directly.

## Change an original function

From the repo root, run

```sh
python3 pokewalker/port.py edit
```

Open the resulting C files and headers in `build/pw-edit/`. The editor and
CMake share [game.txt](game.txt), which lists every original C file compiled
on the Stick. The editor includes these files and the original headers with
all current adaptations applied. Edit normally, then review and save your changes.

```sh
python3 pokewalker/port.py diff
python3 pokewalker/port.py save
git status --short -uall pokewalker/patches
tools/build.sh build
```

`diff` shows just your pending changes. `save` prints the patch paths it changed.
Commit those files, including any new ones. Restoring a file to its original
contents removes its patch. For a new function used only by the port, add
ordinary C under [port/](port/) and list new compilation units in
[CMakeLists.txt](CMakeLists.txt).

The edit directory is ignored by Git. Save before switching branches or
cleaning build outputs. Run `edit` again to refresh a clean copy. If patches
changed while you had unsaved edits, move the edit directory aside, run
`edit` and reapply those changes.

## Where changes belong

| Concern | Code |
| --- | --- |
| Native drivers, compiler options, artwork selection | [CMakeLists.txt](CMakeLists.txt) |
| Bit order, EEPROM member offsets, record layouts | [Header patches](patches/include/) |
| Little-endian fields, 16-bit arithmetic, host motion and time | [Application patches](patches/src/application/) |
| Scratch pointer width and bounds | [Scratch patch](patches/src/support/lib_common.c.patch) |
| Boot, display, sound, battery, buttons, EEPROM device | [Native drivers](port/drivers/) |
| Discovery, exchanges, completion and rollback | [Connect](port/connect.c) and [the host radio](../main/infrared/) |
| Stored counter byte order and raw transfers | [EEPROM](port/eeprom.c) |
| Scheduling and calls into the board | [Lifecycle](port/lifecycle.c) and [host interface](include/pokewalker_host.h) |

## Verification

`python3 pokewalker/port.py check` checks the file list and SHA-256 of every
original against [upstream.sha256](upstream.sha256). It applies the patches
in isolation and recreates them from the result. The paths, context and
contents have to match exactly. Keep the manifest pinned until a deliberate
upstream update.

CMake prepares a separate source tree under the firmware build directory.
Every build checks that tree against the verified result and catches pending
edits. The game compiles once, with ordinary C definitions. The native
register header leaves H8 peripherals undefined so live access fails to link.

Run `python3 tests/port.py` to exercise the workflow in a temporary checkout.
`python3 tests/firmware.py` uses the same source preparation for boot, the
radio, an encounter threshold and save recovery. `infrared/run game`
selects Connect in the game and checks what the participants keep after
successful and interrupted transfers.
