#pragma once
#include <stdbool.h>
#include <stdint.h>

// Shared bounds for acquisition and inference, in 240 MHz cycles.
// Period numerators use PHASE_DEN as their denominator.
enum {
    PHASE_SUPPORT = 1200,
    PHASE_PPM = 18000,
    PHASE_DEN = 480,
    PHASE_MIN = 1000000 - PHASE_PPM,
    PHASE_MAX = 1000000 + PHASE_PPM
};

// A bounded desktop question. One to three consecutive 8N1 characters.
// Gate centers are equally spaced in 240 MHz cycles. The first flash
// center lies in the first bit period. A negative count marks an erasure.
// Bit 0 of each mask refers to the first on-wire data bit, LSB first.
// period_ppm bounds relative bit duration error around 115200 baud.
// Each of the repeating modes has its own baseline and drop intervals.
typedef struct {
    uint32_t flash, blank;
    bool feasible;
} Possibilities;

Possibilities phase_read(const int *code, unsigned n, unsigned cadence, unsigned frames,
                         unsigned error, unsigned period_ppm, unsigned modes);

// Single complete frame with a measured quiet count. Set visible only
// when every possible flash must have at least one recorded drop.
Possibilities phase_frame(const int *code, unsigned n, unsigned cadence, int quiet, unsigned error,
                          bool visible);

// Number of consecutive gates sufficient for at least one unaffected
// reading per mode under the support and spacing bounds. Zero if unknown.
unsigned quiet_span(unsigned cadence, unsigned modes);
