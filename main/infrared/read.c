#include "radio.h"

// Time relative to each 8N1 start bounds oscillator error to one
// character, whether this is the first byte or number 136.
typedef struct {
    uint8_t *wire;
    int start;
    unsigned n, slot;
} Train;

static bool mark(Train *train, int when)
{
    int dt = when - train->start;
    if (!train->n || dt >= 19600) {
        if (train->n == PW_IR_CAPACITY) return false;
        train->wire[train->n++] = 0xff;
        train->slot = 0;
        train->start = when;
        return true;
    }
    int slot = (3 * dt + 3125) / 6250;
    if (slot <= (int)train->slot || slot > 8) return false;
    int error = 3 * dt - slot * 6250;
    // Allow one gate of centroid motion and two percent clock mismatch.
    int allowance = 3 * 480 + slot * 125;
    if (error > allowance || error < -allowance) return false;
    train->wire[train->n - 1] &= ~(1 << (slot - 1));
    train->slot = slot;
    return true;
}

static unsigned highs(const uint16_t *ring, unsigned i)
{
    return ring[i & (IR_RING - 1)] >> 12;
}

int ir_decode(const Receiver *rx, const uint16_t ring[IR_RING], unsigned first, unsigned end,
              uint8_t wire[PW_IR_CAPACITY])
{
    if (first >= end) return 0;
    if (end - first >= IR_RING - IR_HEAD) return PW_IR_INVALID;
    unsigned i = first > IR_HEAD ? first - IR_HEAD : 0;
    unsigned offset = (1042 + rx->period / 2) / rx->period;
    Train train = {.wire = wire};
    int t = 0, begin = -1, last = 0;
    for (i += offset; i + offset < end; i++) {
        unsigned dt = (ring[i & (IR_RING - 1)] - ring[(i - 1) & (IR_RING - 1)]) & IR_STAMP;
        if (dt < rx->period / 2 || dt > rx->period + 96) return PW_IR_INVALID;
        t += dt;
        unsigned q = highs(ring, i) + rx->spread;
        if (highs(ring, i - offset) <= q || highs(ring, i + offset) <= q) continue;
        if (begin >= 0 && t - last > 960) {
            if (!mark(&train, (begin + last) / 2)) return PW_IR_INVALID;
            begin = -1;
        }
        if (begin < 0) begin = t;
        last = t;
    }
    if (begin < 0 || !mark(&train, (begin + last) / 2)) return PW_IR_INVALID;
    return train.n;
}
