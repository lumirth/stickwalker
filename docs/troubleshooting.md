# Troubleshooting

## Connect

**No response.** Point the diode at the Pokéwalker’s infrared window
or the DS Game Card from about 5 cm away. With two Sticks, line up
the diodes. With a friend, select **Connect** within a second of each
other. You have about two seconds to line up. Hold still until both
screens finish.

**Connection error.** Check the walk and gifts on both devices before
trying again. A missed [final reply](protocol.md#what-a-timeout-can-tell-us)
can leave only one player with a reward. Desktop’s report shows what
the Stick kept. If the game says you already met, it remembers that
friend. Resetting the walker erases its pairing and progress.

**Export the attempt.** Before you try again or restart, plug the Stick
into USB and choose **Device → Diagnostics → Export Report…** in
Stickwalker Desktop. The offline HTML file shows the exchange,
calibration and the readings behind one decision. Include it with
what you tried and what both screens showed when [reporting a problem](https://github.com/lumirth/stickwalker/issues).
[How to read and replay the report](reports.md)

**If Connect works intermittently.** Turn the pair away from bright
lamps or shade both devices. Some lamps flicker faster than you can
see. Keep fingers clear of both windows and the space between them.
With a Pokéwalker, try moving a little closer, to about 4 cm. [Why lighting and aim matter](../infrared/qualification.md#when-a-dim-walker-meets-a-bright-lamp)

**Check the diode.** Hold Power for 1.5 seconds with the screen on
and select **Diode guide** in Stick Settings, or choose **Diode Guide**
in Desktop. Look for G5 and GND on the back of the Stick. The lead
beside the flat edge of the BPV10NF goes in G5. The other goes in
GND. Keep the leads apart. If the rim sits above the socket, the
diode can [block the Stick’s outgoing light](hardware/infrared.md#aiming-by-hand)
even when the Stick hears its partner. Check the fit against the
[photo](../crates/sw-desktop/assets/diode-fit.webp).

Watch the little diode in the margin beside the socket when Connect
is selected. A small **×** means the Stick sees an empty contact. Push
both legs in. **Arrows** mean the contact stays low. Separate the
legs first, then check which way the diode faces. The guide shows
**Ready** when the connection looks good. The game leaves that
margin clear. The warning follows the socket when you flip the screen.

![The two marked holes at the emitter end of the socket](../crates/sw-desktop/assets/diode.svg)

## An update made things worse

Choose **Device → Firmware Versions…** in Stickwalker Desktop and install the earlier version. A reinstall or a downgrade keeps your save.

## Stickwalker Desktop won’t open

For a SmartScreen prompt, see the [Windows download instructions](../crates/sw-desktop/README.md#windows). If the Linux app exits at startup, check the [Linux graphics and system requirements](../crates/sw-desktop/README.md#linux).

## The computer cannot see the Stick

Use a USB-C cable that carries data. On Windows, close any serial monitor using the Stick's COM port. On Linux, follow the [USB permissions instructions](../crates/sw-desktop/README.md#linux-usb-permissions) and reconnect the Stick.

If the Stick is frozen or a firmware installation was interrupted, follow [Recover over USB](recovery.md).

## The Stick cannot open its save

Connect it to Stickwalker Desktop. Choose **Import** if you have an exported save. **Reset Walker** starts a fresh save and clears the Stick's DS pairing.
