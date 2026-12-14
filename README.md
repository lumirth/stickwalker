# ![Stickwalker](crates/sw-desktop/assets/wordmark.svg)

Stickwalker runs the [Pokéwalker firmware reconstruction](https://github.com/lumirth/pw) on the M5Stack StickS3.

For the full write-up and user guide, visit [my website](https://kukas.me/stickwalker/).

Use **Connect** with a HeartGold or SoulSilver Game Card, an original Pokéwalker or a friend’s Stickwalker.

## Install a release

1. Fit a trimmed BPV10NF photodiode. Put the lead by the flat side of the rim in **G5** and the other in **GND**.
2. Download [Stickwalker Desktop](https://github.com/lumirth/stickwalker/releases/latest) for your computer.
3. Connect the Stick with a data-capable USB-C cable. Open Stickwalker Desktop and choose **Install Stickwalker**.

## Connect

![Looking into the top of the Stick with the screen up, connect the flat side to the top left socket and the other lead directly below it.](crates/sw-desktop/assets/diode.svg)

Face the gap between the diode and the little onboard LED toward the other infrared window. Start about **5 cm** apart and hold still until both screens have finished. With two Sticks, line up the gaps.

A little **×** beside the socket means the diode looks missing. **Arrows** mean to check for touching legs or a reversed diode. **Stick Settings → Diode guide** shows the wiring and checks it as you work.

- **First walk.** On the DS, choose **Connect to Pokéwalker → Go for a Stroll** and follow the prompts. Aim at the Game Card itself. When the DS is ready, press Center on the unpaired Stick. Center is the Front button by default.
- **Back at the DS.** Choose **Receive a gift** or **Return from a Stroll** on the DS. On the Stick, press Center to open the menu, then select **Connect**. Use the same menu for the next stroll.
- **Meet a friend.** Both players select **Connect** at about the same time. The game remembers who you’ve already met.

Tap Front or Side to cancel while searching. [Button layouts](docs/controls.md) · [Connection help and reports](docs/troubleshooting.md#connect)

## Controls

By default, Power is Left, Front is Center, and Side is Right. Press Front or Side to wake the screen.
Hold Power for 1.5 seconds when the screen is on to open **Stick Settings**. [Troubleshooting](docs/troubleshooting.md)

## Development

[How Connect works](infrared/README.md) · [Comparing original pairs and Sticks](infrared/qualification.md) · [Build and test](docs/building.md) · [Simulate the Stick](sim/README.md) · [Hardware and sources](SOURCES.md) · [Architecture](docs/architecture.md) · [USB recovery](docs/recovery.md) · [Contributing](CONTRIBUTING.md)

By [lumirth](https://github.com/lumirth). [MIT license](LICENSE) · [Credits](docs/references.md)
