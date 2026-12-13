#include "radio.h"

// Time relative to each 8N1 start bounds oscillator error to one
// character, whether this is the first byte or number 136.
typedef struct {
    uint8_t *wire;
    int start, last, tolerance;
    unsigned n, slot;
} Train;

static bool mark(Train *train, int when)
{
    int dt = when - train->start;
    // The next start must leave time for a stop bit after the last zero.
    // The peer can pause between characters, so there is no upper bound.
    if (!train->n || 3 * (dt + train->tolerance) >= 10 * (6250 - 125)) {
        int gap = when - train->last;
        if (train->n && 3 * (gap + train->tolerance) < (10 - (int)train->slot) * (6250 - 125))
            return false;
        if (train->n == PW_IR_CAPACITY) return false;
        train->wire[train->n++] = 0xff;
        train->slot = 0;
        train->start = train->last = when;
        return true;
    }
    int slot = (3 * dt + 3125) / 6250;
    if (slot <= (int)train->slot || slot > 8) return false;
    int error = 3 * dt - slot * 6250;
    // The two ends can round in opposite directions by half a bank
    // each. An extra bank on just one flash shifts its center another
    // half. Add two percent clock mismatch per slot.
    int allowance = 3 * train->tolerance + slot * 125;
    if (error > allowance || error < -allowance) return false;
    train->wire[train->n - 1] &= ~(1 << (slot - 1));
    train->slot = slot;
    train->last = when;
    return true;
}

static unsigned highs(const uint16_t *ring, unsigned i) { return ring[i & (IR_RING - 1)] >> 12; }

int ir_decode(const Receiver *rx, const uint16_t ring[IR_RING], unsigned first, unsigned end,
              uint8_t wire[PW_IR_CAPACITY])
{
    if (first >= end) return 0;
    if (end - first >= IR_RING - IR_HEAD) return PW_IR_INVALID;
    unsigned i = first > IR_HEAD ? first - IR_HEAD : 0;
    const unsigned offset = 6;
    if (end - i <= 2 * offset) return PW_IR_INVALID;
    // A flash fits in fewer than four banks at the intended cadence.
    // Where quiet repeats, even a one-count dip can therefore be light.
    // The weakest four-bank maximum is the most conservative common
    // reference. Deep excursions justify using just the local flanks.
    unsigned floor = IR_READS;
    for (unsigned j = i + 4; j + 1 < end; ++j) {
        unsigned q = highs(ring, j);
        if (q < floor && highs(ring, j - 1) < floor &&
            highs(ring, j - 2) < floor && highs(ring, j - 3) < floor) {
            floor = q;
            for (unsigned k = 1; k <= 3; k++) {
                unsigned v = highs(ring, j - k);
                if (v > floor) floor = v;
            }
        }
        if (j >= i + offset && j + offset < end && highs(ring, j - offset) >= q + 4 &&
            highs(ring, j + offset) >= q + 4) {
            floor = 0;
            break;
        }
    }
    Train train = {.wire = wire, .tolerance = (3 * rx->period + 1) / 2};
    int t = 0, begin = -1, last = 0;
    // Two sliding windows, one on each side of the candidate. Pack six
    // counts into five-bit lanes. To test x >= q+2 add 14-q to x and
    // look for bit four. Counts are 0..8 so carries stay inside a lane.
    // The two unused high bits never contribute to the result.
    const uint32_t ones = 0x02108421u;
    uint32_t left = 0, right = 0;
    for (unsigned d = 0; d < offset; ++d) {
        left = (left << 5) | highs(ring, i + d);
        right = (right << 5) | highs(ring, i + offset + d);
    }
    for (i += offset; i + offset < end; i++) {
        right = (right << 5) | highs(ring, i + offset);
        unsigned dt = (ring[i & (IR_RING - 1)] - ring[(i - 1) & (IR_RING - 1)]) & IR_STAMP;
        if (dt < rx->period / 2 || dt > rx->period + 96) return PW_IR_INVALID;
        t += dt;
        unsigned q = highs(ring, i);
        uint32_t bias = (14 - q) * ones;
        bool fall = (left + bias) & (ones << 4);
        bool rise = (right + bias) & (ones << 4);
        left = (left << 5) | q;
        // In a train with drift, measure depth from both sides. A
        // change in one direction alone supplies no local contrast.
        if (q >= floor && (!fall || !rise)) continue;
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
