# Desktop migration fixtures

- `public-raw.bin.zlib` and `public-littlefs.bin.zlib`: checkpoints and journal edits written by the public Stickwalker storage code at `3e6634d` and `0e767b3`, the LittleFS payloads placed in a real LittleFS image. Each has its own expected EEPROM.
- `current.bin.zlib` and `current-expected.eeprom.zlib`: written by the current storage code in `tests/storage.c`.
- `empty-littlefs.bin.zlib`: an empty filesystem from littlefs-python with the public partition's geometry (4,096-byte blocks, 384 blocks), as a factory or foreign image.
- `public-nvs.bin.zlib`: the 20 KiB Arduino NVS partition from a physical flash capture on 2026-11-14, with superseded control entries and the final display preference.
- `public-littlefs-pair.bin.zlib`: a synthetic LittleFS 2.1 volume from littlefs-python 0.19 with two PWE1 checkpoints, sequences 7 and 8, each carrying its sequence at EEPROM offset `0x100`.
