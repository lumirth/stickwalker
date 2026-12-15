# Stickwalker Desktop

Connect an M5Stack StickS3 over USB to install Stickwalker, update its firmware, edit its palettes, or move a save between your Stick and an emulator. [Download Stickwalker Desktop](https://github.com/lumirth/stickwalker/releases/latest)

The device name, such as **Stick 1A20**, matches the ID in Stick Settings. If several Sticks are connected, click the name to switch between them. Selecting a Stick with Stickwalker installed wakes its screen.

## Palettes

Choose **Edit** beside a palette to rename it or change its colors. Drag a shade or enter a hex value to see it on your Stick. **Blend midtones** fills in the two shades between Background and Ink.

Paste four hex colors, or use a Hachistep palette in `Name|BG|INK` or `Name|BG|LIGHT|DARK|INK` format. Use the File menu to import or export a palette set. If you import fewer than six palettes, they replace the first palettes in the list.

## Saves

Choose **File → Export EEPROM…** to back up your save as `eeprom.bin`.
**File → Import EEPROM…** replaces the save on the selected Stick.

* **Import as-is** restores a backup or a retail Pokéwalker dump with its own ID.
* **Use this Stick's ID** copies a save from another Stick while keeping this Stick’s identity.

## Firmware

Desktop offers new firmware when it is released. To install a different version, choose **Device → Firmware Versions…**. Each row shows whether installing it updates, reinstalls, or downgrades your Stick. Desktop keeps the last five packages it downloaded, so they install without a connection.

To install firmware from a file, drag a `.swfw` package onto the window, or choose **Device → Open Firmware…** and select a `.swfw` package or a `firmware.json` file.

## Diode Guide

You can open **Diode Guide** before connecting the Stick. The three tabs show where to cut the legs, which holes to use and how the diode should fit. The [assembly photos](https://kukas.me/stickwalker/) are included in Desktop and work offline.

## Diagnostics

Open **Device → Diagnostics** to see the last connection on the selected Stick. Choose **Export Report…** before another attempt or a restart. The Stick keeps the latest attempt in memory, including during ordinary screen sleep. You can connect the USB cable after playing.

Open the HTML file in a browser. Pick a turn to inspect the packet, or zoom in on the retained G5 readings. To help investigate an [issue](https://github.com/lumirth/stickwalker/issues), include the report, what you were trying to do and what the other screen showed. **Copy Details** gives you a short summary including any unexpected restarts. See [reading a report](../../docs/reports.md) to replay it offline.

## Windows

Run the downloaded `.exe`. If SmartScreen displays **Windows protected your PC**, check that you downloaded the app from the Stickwalker release page. Choose **More info**, then **Run anyway**. [Stickwalker releases](https://github.com/lumirth/stickwalker/releases/latest)

## Linux

Extract the `Stickwalker` folder and run `./stickwalker` inside it. Keep saves and other personal files outside that folder so Desktop can update. To add an application menu entry, run `python3 install-launcher.py` from the folder. Run it again if you move the app.

The x86-64 build requires glibc 2.39 or later, a Vulkan driver for your GPU, and the Vulkan loader (`libvulkan1` on Ubuntu).

## Linux USB permissions

If Desktop reports a port permission error, run these commands from the extracted folder and reconnect the Stick.

```sh
sudo install -m 644 60-stickwalker.rules /etc/udev/rules.d/
sudo udevadm control --reload-rules
```
