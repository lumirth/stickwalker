# Troubleshooting

## Connect

**No response.** Point the top of the Stick at the infrared window.
On a DS that window is in the Game Card. Start about 5 cm away in
shade. Aim the gap between the two lenses on the Stick. Keep both
windows clear of fingers and hold still through the result on both
screens. With a friend, press Center on **Connect** together.

**Check the diode.** Hold Power for 1.5 seconds with the screen on
and select **Diode guide** in Stick Settings, or choose **Diode Guide**
in Desktop. With the display up and the socket facing you, the flat
side of the BPV10NF goes to G5 in the upper left corner. The other
lead goes into GND directly below. Trim the leads so the lens sits
close to the socket. Leave a gap between the leads.

![The two marked holes at the emitter end of the socket](../crates/sw-desktop/assets/diode.svg)

**Connection error.** Check both screens. If you see **Saved here**,
the Stick has already kept the result. If it says it kept its previous
save, the other device may have finished anyway. Check the walk and
gifts on both sides before trying again. A missed [final reply](protocol.md#what-a-timeout-can-tell-us)
can leave only one player with a reward. The game can also recognize
a friend you already met. Resetting the walker erases its pairing and
progress.

**Export the attempt.** Before you try again or restart, plug the Stick
into USB and choose **Device → Diagnostics → Export Report…** in
Stickwalker Desktop. The offline HTML file shows the exchange,
calibration and the readings behind one decision. Include it with
what you tried and what both screens showed when [reporting a problem](https://github.com/lumirth/stickwalker/issues).
[How to read and replay the report](reports.md)

## An update made things worse

Choose **Device → Firmware Versions…** in Stickwalker Desktop and install the earlier version. A reinstall or a downgrade keeps your save.

## Stickwalker Desktop won’t open

For a SmartScreen prompt, see the [Windows download instructions](../crates/sw-desktop/README.md#windows). If the Linux app exits at startup, check the [Linux graphics and system requirements](../crates/sw-desktop/README.md#linux).

## The computer cannot see the Stick

Use a USB-C cable that carries data. On Windows, close any serial monitor using the Stick's COM port. On Linux, follow the [USB permissions instructions](../crates/sw-desktop/README.md#linux-usb-permissions) and reconnect the Stick.

If the Stick is frozen or a firmware installation was interrupted, follow [Recover over USB](recovery.md).

## The Stick cannot open its save

Connect it to Stickwalker Desktop. Choose **Import** if you have an exported save. **Reset Walker** starts a fresh save and clears the Stick's DS pairing.
