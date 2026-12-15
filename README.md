# ![Stickwalker](crates/sw-desktop/assets/wordmark.svg)

Stickwalker runs the [Pokéwalker firmware reconstruction](https://github.com/lumirth/pw) on the M5Stack StickS3.

Add a BPV10NF photodiode to take a Pokémon for a walk from HeartGold
or SoulSilver. Use **Connect** to meet a friend with an original
Pokéwalker or another Stickwalker. [Photos and player guide](https://kukas.me/stickwalker/)

## Install a release

1. Download [Stickwalker Desktop](https://github.com/lumirth/stickwalker/releases/latest) and open **Diode Guide**.
2. Mark the longer leg of the diode near the rim before you trim it. Start with 6–7 mm on both legs. Put the leg beside the flat edge in **G5** and the marked leg in **GND**. Check the [fit](crates/sw-desktop/assets/diode-fit.webp) against the socket.
3. Connect the Stick with a USB-C data cable and choose **Install Stickwalker** in Desktop.

## Connect

![The lead beside the flat edge goes in G5. The longer lead, marked before trimming, goes in GND.](crates/sw-desktop/assets/diode.svg)

Point the diode at the Pokéwalker’s infrared window or the DS Game Card. With two Sticks, point the diodes at each other. Start about **5 cm** apart and hold still until both screens have finished.

A little **×** beside the socket means the diode looks missing. **Arrows** mean to check for touching legs or a reversed diode. **Stick Settings → Diode guide** shows the wiring and checks it as you work.

- **First walk.** On the DS, choose **Connect to Pokéwalker → Go for a Stroll** and follow the prompts. Aim at the Game Card itself. When the DS is ready, press Center on the unpaired Stick. Center is the Front button by default.
- **Back at the DS.** Choose **Receive a gift** or **Return from a Stroll** on the DS. On the Stick, press Center to open the menu, then select **Connect**. Use the same menu for the next stroll.
- **Meet a friend.** Both players select **Connect** at about the same time. The game remembers who you’ve already met.

Tap Front or Side to cancel while searching. [Button layouts](docs/controls.md) · [Connection help and reports](docs/troubleshooting.md#connect)

## Controls

By default, Power is Left, Front is Center, and Side is Right. Press Front or Side to wake the screen.
Hold Power for 1.5 seconds when the screen is on to open **Stick Settings**. [Troubleshooting](docs/troubleshooting.md)

## Inside Stickwalker

How does a digital pin see a change of a few millivolts? The Stick
can switch on an internal resistor to make the pin go low even in
darkness. It measures how much earlier the pin goes low in the light. [Follow one flash from the diode
to a trade](infrared/README.md) or [compare a Stick with an original
walker](infrared/qualification.md).

* [Build and test](docs/building.md) · [Contribute](CONTRIBUTING.md)
* [How the game runs](docs/architecture.md) · [The native port](pokewalker/README.md) · [Hardware and sources](SOURCES.md)
* [Play on a simulated Stick](sim/README.md) · [Read a Connect report](docs/reports.md)
* [Desktop](crates/sw-desktop/README.md) · [USB recovery](docs/recovery.md)

By [lumirth](https://github.com/lumirth). [MIT license](LICENSE) · [Credits](docs/references.md)
