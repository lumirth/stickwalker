"""Build the native game and the firmware storage code against the same IDF ABI."""
from pathlib import Path
import os
import subprocess
import sys

root = Path(__file__).resolve().parents[1]


def idf(headers):
    (headers / 'fake_idf.h').write_text('''#pragma once
#include <stddef.h>
#include <stdint.h>
#define EXT_RAM_BSS_ATTR
#define RTC_NOINIT_ATTR
#define ESP_OK 0
#define ESP_RST_POWERON 1
#define ESP_PARTITION_TYPE_DATA 1
typedef struct { char version[32]; uint8_t app_elf_sha256[32]; } esp_app_desc_t;
const esp_app_desc_t *esp_app_get_description(void);
void esp_efuse_mac_get_default(uint8_t *);
typedef struct { int unused; } esp_partition_t;
const esp_partition_t *esp_partition_find_first(int, int, const char *);
int esp_partition_read(const esp_partition_t *, size_t, void *, size_t);
int esp_partition_write(const esp_partition_t *, size_t, const void *, size_t);
int esp_partition_erase_range(const esp_partition_t *, size_t, size_t);
int esp_reset_reason(void);
uint32_t esp_rom_crc32_le(uint32_t, const void *, size_t);
''')
    for name in ('esp_attr.h', 'esp_partition.h', 'esp_rom_crc.h', 'esp_system.h', 'esp_app_desc.h', 'esp_mac.h'):
        (headers / name).write_text('#include "fake_idf.h"\n')


def game(tree, flags):
    idf(tree)
    native = tree / "compiled"
    subprocess.run([sys.executable, "pokewalker/port.py", "prepare", native], cwd=root, check=True)
    cc = [
        os.environ.get("CC", "cc"), "-std=c11", "-fPIC", "-fvisibility=hidden",
        "-ffunction-sections", "-fdata-sections", *flags, "-I", str(tree), "-Ipokewalker/include",
    ]
    storage = tree / "save.o"
    subprocess.run([*cc, "-Imain", "-c", "main/save.c", "-o", storage], cwd=root, check=True)
    original = (root / "pokewalker/game.txt").read_text().splitlines()
    port = root / "pokewalker/port"
    link = (["-dynamiclib", "-Wl,-dead_strip"] if sys.platform == "darwin" else
            ["-shared", "-Wl,--gc-sections"])
    subprocess.run([
        *cc, "-fpack-struct=2", "-fno-strict-aliasing", "-fwrapv", "-Wno-pointer-to-int-cast",
        "-Wno-int-to-pointer-cast", "-Wno-unknown-pragmas", "-Ipokewalker/port/include",
        "-I", native / "include", "-I", port,
        *(native / path for path in original), *sorted(port.rglob("*.c")),
        "tests/game.c", storage, "-lz", *link, "-o", tree / "game.so",
    ], cwd=root, check=True)
