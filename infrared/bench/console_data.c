#include "console_data.h"
#include <string.h>

static void tiles(uint8_t *dst, unsigned n, uint32_t seed) {
    for (unsigned i = 0; i < n; i++) {
        seed ^= seed << 13;
        seed ^= seed >> 17;
        seed ^= seed << 5;
        switch ((i / 128) % 5) {
        case 0:
            dst[i] = seed;
            break;
        case 1:
            dst[i] = 0;
            break;
        case 2:
            dst[i] = (i & 15) ? 0xff : seed;
            break;
        default:
            dst[i] = (i & 63) < 32 ? i : seed;
            break;
        }
    }
}

void console_data(HgssJob *j, uint32_t seed, bool packed) {
    *j = (HgssJob){.mode = DS_SEND, .compressed = packed};
    uint8_t *t = j->trainer;
    // A fresh overlay clears its work area before 7CC8 sets the two
    // compatibility words and version fields. Use both cartridge versions.
    t[0] = t[4] = 1;
    t[8] = t[10] = (seed & 1) ? 7 : 8;
    tiles(t + 12, 4, seed);
    t[72] = 0x23;
    t[73] = 1;
    t[74] = t[75] = 0xff;
    memcpy(t + 96, "\x12\x34\x56\x78", 4);
    tiles(j->resources, sizeof(j->resources) - 544, seed + 1);
    tiles(j->course + 192, sizeof(j->course) - 192, seed + 2);
    j->course[0] = 25;
    j->course[12] = 12;
    j->course[16] = 0x34;
    j->course[17] = 1;
    j->course[18] = j->course[19] = 0xff;
    j->course[38] = 70;
    j->course[40] = 0x30;
    j->course[41] = 1;
    j->course[42] = j->course[43] = 0xff;
    for (unsigned i = 0; i < 10; i++) {
        j->course[140 + 2 * i] = 100 + i;
        j->course[180 + i] = 100;
    }
    // The record starts with the same compatibility and version. 6004
    // fills its identity from the walker just before the last five writes.
    j->record[0] = 1;
    j->record[4] = t[8];
    tiles(j->record + 48, sizeof(j->record) - 48, seed + 3);
}
