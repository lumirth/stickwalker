#pragma once
#include <stdint.h>

// A single release phase on the 80 MHz bus for every measurement.
// measure.S multiplies elapsed cycles by a rotation, takes bits 31:30
// of the low word and waits that many extra NOPs. Rotating by 2/3
// of a turn gives 0,2,1 for one-cycle NOPs, 1/3 gives 0,1,2 for two.
// Round up. Before 2^29 cycles, error < 2^29 × 2/3 units, just under
// 1/12 of a turn. Even a 2/3 phase stays below the 3/4 boundary.
enum { IR_NOP_TEST = 72 };

static inline uint32_t ir_rotation(uint32_t elapsed)
{
    return elapsed < IR_NOP_TEST * 3 / 2 ? 0xaaaaaaabu : 0x55555556u;
}

// CCOUNT wraps every 17.90 s. Rebase by a multiple of three between
// calls, preserving the phase across wrap. One listen takes ≤160 ms.
static inline uint32_t ir_epoch(uint32_t epoch, uint32_t now)
{
    return now - (now - epoch) % 3;
}
