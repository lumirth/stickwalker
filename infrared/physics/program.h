#pragma once
#include "pad.h"

// An open-loop GPIO program can be issued as a unit. The pin still sees
// each write at its own clock edge. Each read occupies one bit of the answer.
enum { PIN_READS = 8, PIN_WRITES = 5 };
typedef struct {
    unsigned t[PIN_WRITES + 1]; // write times and first read from the first store
    unsigned pin[PIN_WRITES];
    unsigned stride;
} Block;

typedef struct {
    uint64_t start;
    Block block;
} Program;

static inline uint64_t last_read(const Program *p) {
    return p->start + p->block.t[PIN_WRITES] + (PIN_READS - 1) * p->block.stride;
}

// One immutable circuit and disturbance law per table. The switching
// phase, seed and optical pole belong to the pad. read_pin may defer
// the final voltage and latch. Resolve before inspecting, copying or
// advancing this pad by any means other than another read_pin call.
typedef struct Responses Responses;
Responses *responses(const Pad *, double rate);
void resolve(Responses *, Pad *);
unsigned read_pin(Responses *, Pad *, const Light *, const Program *);
