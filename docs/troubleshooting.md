# Troubleshooting

## Connect returns to the home screen

Connect is unavailable in this development build. To exchange data with a cartridge or another walker, choose **Device → Firmware Versions…** in Stickwalker Desktop and install a released version. You can keep your pairing and save.

## An update made things worse

Choose **Device → Firmware Versions…** in Stickwalker Desktop and install the earlier version. A reinstall or a downgrade keeps your save.

## Stickwalker Desktop won’t open

For a SmartScreen prompt, see the [Windows download instructions](../crates/sw-desktop/README.md#windows). If the Linux app exits at startup, check the [Linux graphics and system requirements](../crates/sw-desktop/README.md#linux).

## The computer cannot see the Stick

Use a USB-C cable that carries data. On Windows, close any serial monitor using the Stick's COM port. On Linux, follow the [USB permissions instructions](../crates/sw-desktop/README.md#linux-usb-permissions) and reconnect the Stick.

If the Stick is frozen or a firmware installation was interrupted, follow [Recover over USB](recovery.md).

## The Stick cannot open its save

Connect it to Stickwalker Desktop. Choose **Import** if you have an exported save. **Reset Walker** starts a fresh save and clears the Stick's DS pairing.
