#include "infrared/transmit.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void verify(const uint8_t *wire, unsigned bytes) {
    uint32_t train[IR_TX_PULSES];
    unsigned n = ir_pulses(train, wire, bytes);
    assert(n && n <= IR_TX_PULSES);
    unsigned ticks = 0, active = 0, pos = 0;
    for (unsigned i = 0; i <= bytes * 10; i++) {
        if (i % 10 == 9 || (i % 10 && (wire[i / 10] & (1 << (i % 10 - 1)))))
            continue;
        // Cross-multiply using the requested baud, independent of the recurrence.
        assert(llabs((long long)ticks * 115200 - (long long)i * IR_TX_CLOCK) <= 57600);
        if (i == bytes * 10)
            break;
        assert(pos < n);
        uint32_t word = train[pos++];
        assert((word & 0x80008000u) == 0x8000);
        unsigned high = word & 32767, low = word >> 16;
        assert(high >= 128 && high <= 132 && low);
        ticks += high + low;
        active += high;
    }
    assert(pos == n);
    assert(active * 20 <= ir_spacing_us(n) * 80 && ir_spacing_us(n) < 40000 &&
           "Keep sustained duty at 5% while leaving 57 ms in a partner's receive window");
}

int main(void) {
    uint8_t data[IR_TX_BYTES];
    assert(!ir_pulses(NULL, NULL, 0) && !ir_pulses(NULL, NULL, IR_TX_BYTES + 1));
    for (int i = 0; i < 256; ++i) {
        memset(data, i, sizeof(data));
        verify(data, 1);
        verify(data, sizeof(data));
    }
    for (int i = 0; i < IR_TX_BYTES; ++i) {
        data[i] = (i * 113) ^ 0x56;
        verify(data, i + 1);
    }
    puts("RMT pulse width, polarity, start, stop, duty and rounding verified for all bytes");
}
