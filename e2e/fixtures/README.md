# Fixtures

Where each file came from. None holds a ROM, a save, a trainer identity or game bytes beyond the packet bytes named here.

## GPIO5 captures

Readings of a physical StickS3's photodiode pin, copied into RAM by the firmware and sent over USB only after acquisition stopped, with no debugger attached. `ir_verify` replays them through the decoder (`e2e/src/bin/ir_verify/captures.rs`).

Two record layouts, little-endian, cycles at 240 MHz:

- **8 bytes:** `u32 end_cycle, u16 duration, u8 flags, u8 sample_gap_cycles`.
- **12 bytes:** the same, then `u16 signal_duration, u16 floating_cycles`. `signal_duration` is the light estimate of the sampler then in use: the duration less the floating time, plus the floating loop's nominal length.

| File | Recorded | Readings | Layout | What the line held |
|---|---|---|---|---|
| `gpio5-quiet.bin` | 2026-11-14 | 8,192 (14.1 ms) | 8 bytes | The end of a failed HGSS receive turn; no packet. The ring was rotated at its timestamp discontinuity. |
| `gpio5-split-pulse.bin` | 2026-11-14 | 119 | 8 bytes | Two bytes of an HGSS packet, `67 59`, copied at the first framing error. |
| `gpio5-timed-quiet.bin` | 2026-11-14 | 8,192 | 12 bytes | No peer. |
| `gpio5-timed-bus-load.bin` | 2026-11-14 | 8,192 | 12 bytes | No peer; core 0 reading and writing SRAM throughout. |
| `gpio5-post-transfer-quiet.bin` | 2026-11-15 | 8,192 (22.2 ms) | 12 bytes | The quiet line after a failed HGSS transfer. |
| `gpio5-ds-close-range.bin` | 2026-11-20 | 320 | 16-byte header, then 12 bytes | A DS almost touching the Stick, copied at the first damaged byte. The packet begins `fa 01`. |
| `gpio5-stick-peer.bin` | 2026-11-20 | 240 | 16-byte header, then 12 bytes | One Stick receiving another's handshake reply, `fa 02 f0 91 f3 c0 a4`. |

The 16-byte header is four `u32` values of the decoder of the day's state at the copy; the replay does not read them.

## Desktop migration

- `public-raw.bin.zlib` and `public-littlefs.bin.zlib`: checkpoints and journal edits written by the public Stickwalker storage code at `3e6634d` and `0e767b3`, the LittleFS payloads placed in a real LittleFS image. Each has its own expected EEPROM.
- `current.bin.zlib` and `current-expected.eeprom.zlib`: written by the current storage code in `e2e/storage.c`.
- `empty-littlefs.bin.zlib`: an empty filesystem from littlefs-python with the public partition's geometry (4,096-byte blocks, 384 blocks), as a factory or foreign image.
- `public-nvs.bin.zlib`: the 20 KiB Arduino NVS partition from a physical flash capture on 2026-11-14, with superseded control entries and the final display preference.
- `public-littlefs-pair.bin.zlib`: a synthetic LittleFS 2.1 volume from littlefs-python 0.19 with two PWE1 checkpoints, sequences 7 and 8, each carrying its sequence at EEPROM offset `0x100`.
