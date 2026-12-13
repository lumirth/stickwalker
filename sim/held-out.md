# First application trial on the frozen K150

## Predictions recorded before boot

Use the clean development build of Stickwalker
`8cf37c2b887ecd1a2794e9afbae72e023db59852` with placeholder art,
[the pinned SDK](../docs/building.md#firmware) and the revision 0 ROM
verified by [sim/run](run). SHA-256 of the app is
`463022fa287915b5b6ac19a83a6c5aec44278b7c312d5724d5ef195a2003c19f`.
The erased 8 MiB flash with the three IDF images installed hashes to
`8483c70bf57ebd97838f759f33c940c9fc86c3ed8486b7a38fc0a65910535e42`.
These identify the trial inputs. The embedded version depends on Git.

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
dispatches Connect. In the frozen app, that action ends at Home.
[The current foreground](../docs/architecture.md#a-turn-in-connect) runs the exchange. [Controls](../docs/controls.md),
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

## Investigation

The predictions above are preserved at `04a1721`. The first adapter is
`baebf35`. The firmware image was built before editing the adapter.
All first runs used those same bytes, the Cargo pin and a fresh board per
cold boot. The SDK configuration requests reproducible builds. Rebuilding
from a different commit changes the embedded version.

### The minute belongs in the save

The battery trial first failed at EEPROM byte `0x0167`. The expected
value was zero and the export contained one. The same discrepancy appeared
at the finer schedule and at two cycles per instruction.

The [original save layout](../pokewalker/upstream/include/save.h) puts
`pokemonMinutes` at offset 16 of the record starting at `0x0156`.
[The native port](../pokewalker/port/eeprom.c) stores it big-endian.
[PokemonMinuteTick](../pokewalker/upstream/src/application/pw_rtc.c)
increments the counter even with the slot empty. The prediction overlooked
the first minute boundary. The corrected [expectation](src/save.rs)
requires one in both copies, with valid checksums. A regression test
rejects the old expectation even when both copies agree.

### Desktop can give up while flash is still programming

The [Desktop uploader](../crates/sw-host/src/usb.rs) splits 65,536 bytes
into sixteen 4,080-byte chunks and a final 256 bytes. The
[firmware](../main/usb/commands.c) stages the chunks in RAM. The last
request calls `save_finish_import` synchronously before it replies. During
recovery [publication](../main/save.c) can erase two 64 KiB blocks, write
the entire image and header, publish the marker and retire the raw import.
The two-second gap allowed **between** pages has no bearing on how long
the final command can take.

The old host allowed ten seconds for the first write and two for the last.
With the slow flash profile, the last request timed out. In a separate
diagnostic run the host kept listening without sending another request.
The completed SPI1 changes below were observed after the last request
at offset 65,280. There were no flash changes on the preceding pages.

| Time since last request | Completed changes | Flash |
| --- | ---: | --- |
| 1 s | 190 | busy |
| 2 s | 387 | busy |
| 3 s | 584 | busy |
| 4 s | 780 | busy |
| 5 s | 977 | busy |
| 5.27 s | 1,028 | success reply observed |

The same request returned success without retry. The exported image
matched ID 54321 and the escaped data before and after cold boot.
With the updated deadline, cap one also observed the reply at 5.27 s
and passed both export checks on the original trial image. A development
rebuild using the final runner and cap 64 repeated the table, reply
and export checks with the new policy. Its complete flash image before
injecting damage hashed to
`ce10f5b6d26e7d0fd35991c296cafc950d930217e04c7354f02bcbd17b83a606`.
Observations use 10 ms host polling. The first 16 replies each arrived by
30 ms in that diagnostic run.

The [independent SPI1 probe](https://github.com/lumirth/esp32sim/blob/e7dad98be13aad8c53db1b19e9c1c317e45575c5/esp32s3/tests/flash_log.rs)
checks write-enable, WIP, polling and publication a tick before and at
completion. All five flash tests passed separately. The fork's
[unrelated IDF workload](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-freeze.md#busy-time-throughput-and-missed-events)
also split 256 bytes into four programs. Here 1,024 such 64-byte programs
cover the 64 KiB image. The two header programs, marker and retirement
bring the count to 1,028. This trial started with erased bank space.

[Espressif table 5-11](https://www.espressif.com/sites/default/files/documentation/esp32-s3_datasheet_en.pdf)
lists 5 ms for page program and 3 s for 64 KiB erase at the slow end.
Charging every short program the full page cost gives 5.14 s for these
writes. Reusing two dirty blocks could add another 6 s under that model.
The [shared host policy](../crates/sw-host/src/protocol/wire.rs) now
allows 15 s for a write that completes the 65,536-byte image. This leaves
room for processing and polling. Actual partial-program costs and host
scheduling remain unknown.
Discovery, ordinary pages and the device's abandoned-transfer timeout
are unchanged. The host never retries the write automatically.

## Scope of the result

Eight of the nine reference cases passed on the first adapter.
The only reference failure was the minute expectation above. The USB
timeout appeared under a different flash assumption. Neither result
required changing the frozen model or the firmware.

| Assumption | Observations |
| --- | --- |
| Reference | Blank, Connect navigation, settings, interrupted USB, journal, recovery, motion and bank cuts passed. The corrected sleep case saved 65 s, with one timer and one GPIO wake. |
| Cap one and single-edge sleep | Same minute discrepancy before correction. After correction the battery case again saved 65 s, with one timer and one GPIO wake. Both schedules ended at 66,430 ms including boot and export, at millisecond reporting resolution. Motion and settings passed. |
| Two cycles per instruction | Connect navigation, settings, interrupted USB and motion passed. The first light poll for the paired game moved from 650 ms to 750 ms. The corrected sleep case finished at 66,590 ms with the same wakes and 65 s saved. |

Motion yielded zero steps at rest, then 24 steps and 25 saved seconds
under each of the three schedules. The test requires positive progress
and persistence. It does not use 24 as the correct answer for other runs.
No board configuration or unsupported FIFO/image diagnostic appeared
in the completed unmodified cases. The original checks on register
selection and exact read counts would tell us little about those outcomes.

[Fault checks](check-faults) passed both clean controls and caught all
four disposable firmware faults. Removing the power-save wait triggered
the BMI270 timing diagnostic. Zero duty left the enabled panel dark.
A one-bit image edit failed the Bosch profile check. Extending the
unfinished import by 60 s left Identify busy after reconnect. The last
case exercises application behavior. Sensor diagnostics alone cannot
predict what a physical sensor would do with a bad upload.

For reproduction use [sim/run](README.md) with the desired options. Run
`sim/run --slow-flash recovery` for completed flash changes at one-second
intervals. The first adapter used `--mode slow-flash` instead. Its
original timeout is preserved in Git. In this run, with competing jobs,
first-pass blank and Connect took 6.2 and 12.6 host seconds, respectively.
The bank case took 237 s including three cold restarts. Wall times under
varying load cannot establish speedups. Extra replays of Connect with
cap one and bank cuts with slow flash were stopped due to host load.
Neither is counted as a pass.

The test observes synthetic screen markers and saved data. It cannot
verify all animations, electrical USB behavior, optical reception, exact
silicon timing or real-world reliability. Connect here exercises the
temporary menu behavior only. Keep the independent K150 evidence separate.
