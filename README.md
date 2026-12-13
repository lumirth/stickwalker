# ![Stickwalker](crates/sw-desktop/assets/wordmark.svg)

Stickwalker runs the [Pokéwalker firmware reconstruction](https://github.com/lumirth/pw) on the M5Stack StickS3.

For the full write-up and user guide, visit [my website](https://kukas.me/stickwalker/).

This branch includes Connect in development builds. [Qualification is in progress.](TASKS.md)

## Install a release

1. Fit a trimmed BPV10NF photodiode. Put the lead by the flat side of the rim in **G5** and the other in **GND**.
2. Download [Stickwalker Desktop](https://github.com/lumirth/stickwalker/releases/latest) for your computer.
3. Connect the Stick with a data-capable USB-C cable. Open Stickwalker Desktop and choose **Install Stickwalker**.

## Aiming

![Looking into the top of the Stick with the screen up, connect the flat side to the top left socket and the other lead directly below it.](crates/sw-desktop/assets/diode.svg)

Point the gap between the diode and the little built-in emitter at the other infrared window. Start about **5 cm** apart and hold still through the exchange.

## Controls

By default, Power is Left, Front is Center, and Side is Right. Press Front or Side to wake the screen.
Hold Power for 1.5 seconds when the screen is on to open **Stick Settings**. [Button layouts](docs/controls.md) · [Troubleshooting](docs/troubleshooting.md)

## Development

[Connect research](infrared/README.md) · [Build and test](docs/building.md) · [Simulate the Stick](sim/README.md) · [Hardware and sources](SOURCES.md) · [Architecture](docs/architecture.md) · [USB recovery](docs/recovery.md) · [Contributing](CONTRIBUTING.md)

By [lumirth](https://github.com/lumirth). [MIT license](LICENSE) · [Credits](docs/references.md)
