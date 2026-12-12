# First application trial on the frozen K150

## Predictions recorded before boot

Use the clean development build of Stickwalker
`8cf37c2b887ecd1a2794e9afbae72e023db59852` with placeholder art,
[the pinned SDK](../docs/building.md#firmware) and the revision 0 ROM
verified by [sim/run](run). SHA-256 of the app is
`463022fa287915b5b6ac19a83a6c5aec44278b7c312d5724d5ef195a2003c19f`.
The erased 8 MiB flash with the three IDF images installed hashes to
`8483c70bf57ebd97838f759f33c940c9fc86c3ed8486b7a38fc0a65910535e42`.
These identify the trial inputs. Build timestamps can change on rebuild.

Use [esp32sim e7dad98b](https://github.com/lumirth/esp32sim/commit/e7dad98be13aad8c53db1b19e9c1c317e45575c5)
with the reference unit, MAC 02:05:00:00:00:01, 3900 mV, normal boot,
one cycle per issue and a cap of 64. Use the [generated EEPROM](src/save.rs)
with ID 12345 unless specified. Attach a USB host except during battery
sleep. Use 120 ms button presses with 440 ms to release and redraw.
Recheck sensitive outcomes at cap one with single-edge sleep and vary
costs separately. Retain disagreements. Previous application runs through
2.5E mean only the later model changes were held out.

[HomeUpdate](../pokewalker/upstream/src/application/pw_home.c) distinguishes
unregistered Center from the registered menu. [Menu selection](../pokewalker/upstream/src/application/pw_pictogram_menu.c)
dispatches Connect. [The port](../docs/architecture.md#connect-during-development)
currently ends that action at Home. [Controls](../docs/controls.md),
[Desktop requests](../crates/sw-host/src/protocol.rs) and
[the storage format](../docs/storage.md) specify the port behavior.

| Case and input | Expected observation |
| --- | --- |
| blank, erased save | Visible unpaired screen, normal status, valid unregistered image. Front and cold boot preserve that image. |
| connect, Front three times | Course stripes → Connect label → course → Connect label. No change to the paired game. |
| settings, Power 1.75 s then two rounds of Side, Side, Front | The next palette visibly changes the course and survives reboot. A Desktop palette-only edit with invalid control fields preserves the previously reported controls. |
| motion, still 8.1 s then 2 Hz vertical sine of amplitude 0.52 g about 1 g for 16.1 s | Zero steps while still, positive progress with motion, retained after boot. The clock tracks elapsed seconds. This is a stimulus for the [pedometer](../pokewalker/upstream/src/application/pw_pedometer.c), not a gait calibration. |
| sleep, idle on battery | The [60 s countdown](../pokewalker/upstream/include/application/pw_power.h) brackets panel shutoff between 58.1 and 61.1 s after the first lit frame. Observe light sleep, timer maintenance and FIFO drain. Front wakes to Home, a separate Front opens Connect. Attach USB, read normal status, same game and elapsed time. |
| usb, first page of ID 98765 and 100 bytes of another frame | Status remains available, prepare is busy. A restart or disconnect beyond the two-second transfer deadline preserves the entire old game and allows requests again. |
| recovery, byte zero of erased storage cleared | Recovery status and screen. Import ID 54321 including 128 escaped byte pairs. Normal play and the imported game survive restart. |
| journal, complete import of ID 98765 | Reboot on either side of the last program completing the record. Recover the entire old game before and the new one after. |
| power-cut, dirty first bank and 12.1 s of motion | Recover the original game after erase and before publication. After SWK6, recover committed progress with the same trainer. |

Check both EEPROM mirrors and checksums. Only calendar seconds and their
checksums may advance in otherwise unchanged images. Allow whole-second
rounding and USB transfer time. Compare stable regions of the synthetic
artwork, since Home can animate. Do not require a particular sensor read
count, clock register, CPU residency, host iteration count or identical
flash across execution schedules. Report device diagnostics and unsupported
operations separately. Panel enable without illumination is insufficient.
Five seconds is a boot investigation limit. A particular PWM frequency
is a driver observation, not a visibility requirement.

Challenge the checks with disposable firmware that skips the first BMI270
power-save wait, changes the backlight drive and corrupts the Bosch image.
Expect the two sensor diagnostics and a detectable loss of illumination
when duty is forced to zero. Keep the original trial separate from reruns.
