# Save storage

The game and Desktop exchange a 64 KiB EEPROM image. The Stick keeps that image
in RAM and publishes changes to the `walker2` flash partition. An ordinary USB
export contains the EEPROM alone. The flash layout below also includes runtime
state. It is shared by [firmware](../main/save.c) and the [offline reader](../crates/sw-host/src/save/journal.rs).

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

## Connect while the game owns the save

An exchange starts from a clean checkpoint. A first pairing can change almost
every EEPROM page. The S3 [memory SPI driver](https://github.com/espressif/esp-idf/blob/fcae32885b0296b32044cb99ecbdc50d98dddb83/components/spi_flash/memspi_host_driver.c)
limits an individual program to 64 bytes. At [0.8 ms per program](hardware/esp32s3.md#flash-and-execution)
a full 64 KiB takes at least 819 ms. Both peers expect a reply within about
100 ms.

Connect reserves erased journal space before probing. During a turn the
game writes the working image as usual. Between turns the journal packs
changed byte ranges by page, encoding zero fills in four bytes. It writes
up to 384 bytes at a time. A 128-byte page and four-byte span header
would take three programs if written alone. Keeping the trailing bytes
for the next batch aligns subsequent writes to 64 bytes, saving roughly
one program per literal page. Spans may repeat an address. Replay applies them
in order, so an inventory clear can supersede earlier staging writes.

The first write puts the record magic on flash. Its length stays erased
(0xffffffff), making an interrupted transfer a torn tail. Publication
reads the payload back, verifies the running checksum and installs the new
runtime and record CRC. Programming the length last makes the entire change
visible. The game reads the complete header back before acknowledging the
transfer. Even if the driver timed out just as the length landed, that
answer agrees with what the next boot will see.

Cancellation reloads the prior game. Once the LCD shows the result,
the Stick uses idle time to prepare a clean bank for the next attempt.
Between checks for buttons and USB it writes at most one 256-byte page
or erases one sector. The copy starts at the end of the EEPROM so the
frequently updated step and clock records come last. An update to an
already copied page discards the unfinished copy. A new request can
finish an intact copy synchronously. Power loss at any point leaves the
old bank readable.
