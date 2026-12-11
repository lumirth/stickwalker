# Save storage

The game and Desktop exchange a 64 KiB EEPROM image. The Stick keeps that image
in RAM and publishes changes to the `walker2` flash partition. An ordinary USB
export contains the EEPROM alone. The flash layout below also includes runtime
state. It is shared by [firmware](../main/save.c) and the [offline reader](../crates/sw-host/src/save.rs).

## SWK6 layout

All offsets are relative to the partition. Multibyte journal fields are little
endian. The EEPROM bytes retain their original formats.

| Offset | Size | Contents |
| --- | --- | --- |
| 0 | 64 KiB | Initial import or erased bytes. Publication retires this copy by zeroing its first word. |
| 0x10000 | 896 KiB | Bank A |
| 0xf0000 | 896 KiB | Bank B |

A bank starts with a 72-byte header. It holds a 32-bit generation, the 56-byte
`PwRuntimeState`, CRC32 of those fields followed by the EEPROM, and the four
bytes `SWK6` written last. The EEPROM starts at bank offset 0x1000. Log records
start at 0x11000.

A record has a 72-byte header containing the four bytes `SWR6`, a 32-bit payload
length, runtime state and CRC32 of the preceding header fields and payload.
Each span has a 16-bit EEPROM offset and 16-bit length. Bit 15 denotes zero
fill. Other spans carry the literal bytes after their length.

## Recovery

Use the highest generation with a valid checkpoint. Replay complete records in
order. A torn tail ends the log and the next save publishes to the other bank.
A read error stops recovery and leaves flash alone. Only a successful read
can establish that a checkpoint or record is corrupt. A warm reset may also
restore a newer RTC checkpoint if its CRC, generation and log position match.

An import borrows the working image after the game checkpoints. Cancellation
reloads the committed image before play resumes. A recovery import preserves
the newest readable bank until its replacement is published. The game handles
pending walk markers inside the EEPROM separately at [boot](architecture.md#saves-and-usb).

Run `python3 tests/firmware.py` to check recovery and Desktop decoding.
