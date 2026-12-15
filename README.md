# ![Stickwalker](crates/sw-desktop/assets/wordmark.svg)

Stickwalker runs the [Pokéwalker firmware reconstruction](https://github.com/lumirth/pw) on the M5Stack StickS3.

For the full write-up and user guide, visit [my website](https://kukas.me/stickwalker/).

## Install

1. Download [Stickwalker Desktop](https://github.com/lumirth/stickwalker/releases/latest) for your computer.
2. Trim the legs of a BPV10NF photodiode as shown in Desktop's **Diode Guide**. Plug the cathode (flat side) into G5 and the anode into GND.
3. Connect the Stick with a data-capable USB-C cable and choose **Install Stickwalker** in Desktop.

![Stickwalker Desktop and the palette editor on macOS](docs/images/desktop.webp)

## Controls

By default, Power is Left, Front is Center, and Side is Right. Press Front or Side to wake the screen.
Hold Power for 1.5 seconds when the screen is on to open **Stick Settings**. Select **Diode guide** to check the wiring.

[Button layouts](docs/controls.md) · [Troubleshooting](docs/troubleshooting.md)

## Connect

From about 5 cm away, aim the photodiode at the DS Game Card or the other Stick's photodiode. Hold a Pokéwalker a little closer and aim at the window on top.

![The Game Card sits below the DS hinge. The Pokéwalker is closer to the Stick. The two Sticks are offset so their photodiodes line up.](docs/images/connect.svg)

In HeartGold or SoulSilver, choose **Connect to Pokéwalker** and follow the prompts. When the DS is ready, press Center on the Stick to pair it. If it's already paired, choose **Connect** from the Stick's menu.

To meet a friend, choose **Connect** on both devices at about the same time.

## Development

[Build and test](docs/building.md) · [Architecture](docs/architecture.md) · [Infrared](infrared/README.md) · [Simulator](sim/README.md) · [Desktop](crates/sw-desktop/README.md) · [USB recovery](docs/recovery.md) · [Contributing](CONTRIBUTING.md)

By [lumirth](https://github.com/lumirth). [MIT license](LICENSE) · [Credits](docs/references.md)
