#pragma once
#include <stdint.h>

// US overlay 112 stand-in for a first registration attempt. One call per
// SPI range. Time is OS_GetTick. Output is zero, one or two command-2 writes.
typedef struct {
    enum { LISTEN, PENDING, LINKED, REGISTERED, TIMED_OUT } state;
    uint32_t token;
    uint64_t last;
    unsigned errors;
    uint32_t steps;
    unsigned writes;
    uint8_t wire[2][8];
} Hgss;

void read_range(Hgss *ds, uint64_t tick, unsigned count, const uint8_t *wire);
