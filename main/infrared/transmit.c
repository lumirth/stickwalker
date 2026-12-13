#include "transmit.h"

enum { HIGH_TICKS = 130 }; // 1.625 µs, within 2.6 ns of 3/16 bit

unsigned ir_spacing_us(unsigned pulses)
{
    // Allow one complete burst. Over repeated bursts budget 5% on time.
    return (pulses * HIGH_TICKS * 20 + 79) / 80;
}

unsigned ir_pulses(uint32_t symbols[IR_TX_PULSES], const uint8_t *wire, unsigned count)
{
    if (!count || count > IR_TX_BYTES) return 0;
    unsigned start = 0, n = 0;
    // Round absolute bit boundaries. There are exactly 6250 ticks in nine
    // bit times. Even the last stop stays within half a tick of the clock.
    for (unsigned i = 0; i < count; ++i) {
        unsigned bits = wire[i] << 1;
        for (unsigned b = 0; b < 9; ++b, bits >>= 1) {
            if (bits & 1) continue;
            unsigned edge = ((10 * i + b) * 6250 + 4) / 9;
            if (edge) symbols[n++] = 0x8000 | HIGH_TICKS | ((edge - start - HIGH_TICKS) << 16);
            start = edge;
        }
    }
    unsigned stop = (count * 62500 + 4) / 9;
    symbols[n++] = 0x8000 | HIGH_TICKS | ((stop - start - HIGH_TICKS) << 16);
    return n;
}
