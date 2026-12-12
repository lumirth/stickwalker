#pragma once
#include <stdbool.h>
#include <stdint.h>

// A bounded desktop question. One to three consecutive 8N1 characters.
// Gate centers are equally spaced in 240 MHz cycles. The first flash
// center lies in the first bit period. A negative count marks an erasure.
// Bit 0 of each mask refers to the first on-wire data bit, LSB first.
// period_ppm bounds relative bit duration error around 115200 baud.
typedef struct {
    uint32_t flash, blank;
    bool feasible;
} Possibilities;

Possibilities phase_read(const int *code, unsigned n, unsigned cadence, unsigned frames,
                         unsigned error, unsigned period_ppm);
