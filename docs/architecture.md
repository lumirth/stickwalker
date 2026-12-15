# How Stickwalker runs the game

Pick a button press and follow it through the system. On a sleeping
Stick, Front wakes the display. On the unpaired home screen the same
press can start a walk. In the middle of a search it can cancel the
exchange. The board sees the same switch close in all three cases.

## Game and board

[Board drivers](../main/board/) sample the physical switches.
[Controls](../main/controls.c) decides whether a press wakes the screen,
opens Settings or goes to the game. Waking consumes the press until
release. That lets the player look at a sleeping Stick without making
a move. [The interface](../main/ui.c) owns the active screen.
[Settings](../main/settings.c) handles persistence and Desktop updates.
Only the control mapping waits for an explicit apply while editing.

[The main loop](../main/main.c) runs the game clock and schedules
motion, display, audio and sleep. Most of the game is the [pinned
Pokéwalker reconstruction](https://github.com/lumirth/pw/tree/6dc7bc09950078fa3fe0dffa4dae34e9549a99da).
The [source list](../pokewalker/game.txt) selects the original files.
[CMake](../pokewalker/CMakeLists.txt) adds the native drivers.
The [port guide](../pokewalker/README.md) shows how to change a
hardware dependency and verify the originals byte for byte.

## A turn in Connect

The unpaired home screen and the paired menu both call
[`TryBeginIr`](../pokewalker/upstream/src/application/pw_home.c#L37-L63).
The game prepares the two LCD frames and lends the foreground to
[`IrProtocolTick`](../pokewalker/port/connect.c). On a Stick this
call lasts through discovery, exchange and the local decision. The
normal loop resumes with the game's own result or arrival screen.

1. Checkpoint progress and [reserve space](storage.md#connect-while-the-game-owns-the-save)
   for the entire transaction. Stop motion sampling and audio. The
   [link driver](../main/infrared/link.c) sets the CPU to 240 MHz and
   the peripheral bus to 80 MHz for the duration of the exchange.
2. Check that G5 can charge. [Choose the loads and delays](../main/infrared/aim.c)
   on this assembly using the very same loop that will listen.
3. While we own the turn, render dirty strips, yield to the scheduler,
   and check the quiet level again. [Encode the whole burst](../main/infrared/transmit.c)
   for RMT and DMA. G46 drives the built-in LED. As soon as it finishes,
   listen through the external photodiode.
4. The [sampler](../main/infrared/measure.S) owns the core during a
   listen. Each bank contributes one count and its timestamp. After
   the burst, the [reader](../main/infrared/read.c) reconstructs
   8N1 bytes. Only the game knows which bytes make sense on this turn.
   The [report](reports.md) preserves the decision for Desktop.
5. Check the checksum, session, command and data for that turn. Stage
   changed pages as we go. The end of a successful exchange publishes
   the save before a final receipt. An abort reloads the previous image.
   [What the partner knows](protocol.md#what-a-timeout-can-tell-us)
   depends on who sent the last message. Release the radio, put
   the pins and clocks back and wait for button release.

[How the receiver works](../infrared/design.md) ·
[Whole-game comparisons](../infrared/README.md) ·
[Boot the actual firmware](../sim/README.md)

## Motion and sleep

The BMI270 samples at 50 Hz during play. With the screen off, it buffers 25 Hz samples while walking. Four seconds of samples use about 600 bytes of its 2,048-byte FIFO. While still, the game checks for activity once a second. Sound scores can pause motion acquisition.

The port timestamps the buffered samples using the sensor clock, interpolates them onto the game's 16 Hz tick, and advances the calendar between samples. Waking the screen drains the FIFO before the first frame. An overrun restarts the partial FFT. The same pedometer handles a pocket walk and an awake one.

The board can idle at 10 MHz. Audio powers down 50 ms after a score. The game's ten Shade levels map to backlight PWM values of 2, 5, 10, 18, 28, 42, 64, 96, 155, and 255. [During Connect](hardware/sticks3.md#during-connect) the palette takes over dimming so the backlight stays steady. The BMI270 shares a 400 kHz I²C bus with the power chip and codec.

When USB is active, the controller stays awake even if the LCD sleeps. On battery, the firmware checks for a cable during scheduled motion wakes, about every two seconds at rest. Voltage sampling and the watchdog share a 30-second interval in the pocket. At low battery it attempts one save before shutting down.

PSRAM is unused. On the StickS3, VDD_SPI can turn off during long light sleeps, so the firmware waits for flash to be ready on wake and waits in a task for short deadlines. The flash supply and its capacitance set the minimum safe wake delay. [ESP-IDF flash power-down](https://docs.espressif.com/projects/esp-idf/en/v5.5.1/esp32s3/api-reference/system/sleep_modes.html#power-down-of-flash) · [BMI270 datasheet](https://www.bosch-sensortec.com/media/boschsensortec/downloads/datasheets/bst-bmi270-ds000.pdf) · [StickS3 schematic](https://docs.m5stack.com/en/core/StickS3)

## Saves and USB

The port initializes a blank device with a board identity, then runs the original `BootRestore`. Reset uses a local status record, so boot has no dependency on a connection. A pending walk in an imported save still needs recovery. The boot driver copies the staged course and trainer pages verbatim before the game clears the mirrored commit marker.

The 64 KiB EEPROM working image lives in internal SRAM. The save service journals changes to 128-byte ranges and checks their CRC. Two flash banks let it replace a checkpoint while retaining the last committed image. An aborted import reloads that image. A flash read error blocks normal writes until the save can be recovered. See [save storage](storage.md).

[The USB protocol](../main/usb/management.h) is shared between the [serial transport](../main/usb/transport.c) and [command handler](../main/usb/commands.c). Protocol 1 frames requests with SLIP, a request ID, length, and CRC32. Status reads run without pausing the game. Explicit EEPROM reads and writes use bounded pages. An unfinished transfer times out after two seconds. Import and reset are also available while the game is in save recovery.

### Which Stick receives a command?

Suppose a player drops a firmware file onto Desktop, unplugs one
Stick and connects a second while the confirmation is open. The OS
can assign both the same port. Even plugging the first one back in
makes the original confirmation stale.

The [host worker](../crates/sw-host/src/worker.rs) owns the serial
port. The [device window](../crates/sw-desktop/src/device_window.rs)
remembers both the selected target and the connection number when
an action begins. After a file dialog, confirmation or download,
both must still match. The [installer](../crates/sw-desktop/src/device_window/install.rs)
keeps a pending download or a ready command on that connection.
Disconnecting it drops the pending install. A fresh action starts
on the new connection.

A palette edit reaches the screen immediately. The Stick saves it
after 300 ms without another edit. The control layout belongs to
the Stick throughout.

Firmware and Desktop update independently, so neither may require the other to update. Desktop changes only firmware, saves and palettes, and carries the Stick's own settings through without interpreting their values. The layout checks in `main/usb/management.h` and status tests in `crates/sw-host/src/usb.rs` cover the shared status format. Desktop accepts older link summaries and ignores extra diagnostics fields.

## Installation and updates

A routine firmware update flushes the current game and preferences, then flashes the application. The save banks and NVS stay in place. A fresh install initializes both.

For earlier Stickwalker previews, the host reads the old LittleFS or raw journal and decodes the EEPROM before writing any overlapping sectors. It stages the EEPROM at the start of the new save partition and writes the partition table last. The new firmware imports the EEPROM on boot. The host translates the old control and display settings and sends them over USB for the firmware to save. A recognizable but damaged legacy save stops a normal install.

Desktop reads `firmware-feed/versions.json` for the catalog. Its
fallback, `firmware-feed/firmware.json`, names just the latest version.
Each [`.swfw` package](../crates/sw-host/src/release/archive.rs) is
a ZIP containing `firmware.json`, the bootloader, partition table and
application images. Desktop checks the hashes and flash layout.
The [offline cache](../crates/sw-host/src/release/cache.rs) keeps
five versions. On startup Desktop opens each version once and keeps
the newest valid package ready to use.

Desktop offers an update when the latest version is newer than the
installed firmware. A release can replace a development build of
the same version. **Firmware Versions** also allows a downgrade.
**Open Firmware** installs a local package once and leaves the catalog
in place. Desktop updates use a [separate feed](../crates/sw-desktop/release.md).

## Power controller recovery

Stickwalker writes `0x1f` to PM1 register `0x49` to set the Power button timing. A previous configuration can leave the download lock latched. On affected revisions the lock also blocks the `SYS_CMD=0xA3` download request. Resetting the ESP32 alone leaves the power controller running.

On HW5 with PM1 revision `0x4f`, restarting the PM1 application from M5Stack's updater cleared the lock. The ESP32's USB downloader remains accessible over a working USB connection. [PM1 register reference](https://m5stack-doc.oss-cn-shenzhen.aliyuncs.com/1207/M5PM1_Datasheet_EN.pdf) · [USB recovery](recovery.md)
