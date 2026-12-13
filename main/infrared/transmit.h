#pragma once
#include <stdint.h>

// 8N1 at 115200 baud on the S3's 80 MHz APB clock. The carrier is off.
enum {
    IR_TX_BYTES = 136,
    IR_TX_PULSES = 9 * IR_TX_BYTES,
    IR_TX_CLOCK = 80000000,
};

// Each word is an RMT symbol with one high interval followed by silence.
// A burst always starts high. The last symbol includes the final stop.
unsigned ir_pulses(uint32_t symbols[IR_TX_PULSES], const uint8_t *wire, unsigned count);

// Earliest start of another train in µs relative to this one's start.
unsigned ir_spacing_us(unsigned pulses);
