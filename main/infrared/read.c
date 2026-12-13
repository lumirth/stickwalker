#include "radio.h"

// Time relative to each 8N1 start bounds oscillator error to one
// character, whether this is the first byte or number 136.
typedef struct {
    uint8_t *wire;
    int start, tolerance;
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
    // The two ends can round in opposite directions by half a bank
    // each. An extra bank on just one flash shifts its center another
    // half. Add two percent clock mismatch per slot.
    int allowance = 3 * train->tolerance + slot * 125;
    if (error > allowance || error < -allowance) return false;
    train->wire[train->n - 1] &= ~(1 << (slot - 1));
    train->slot = slot;
    return true;
}

static unsigned highs(const uint16_t *ring, unsigned i) { return ring[i & (IR_RING - 1)] >> 12; }

int ir_decode(const Receiver *rx, const uint16_t ring[IR_RING], unsigned first, unsigned end,
              uint8_t wire[PW_IR_CAPACITY])
{
    if (first >= end) return 0;
    if (end - first >= IR_RING - IR_HEAD) return PW_IR_INVALID;
    unsigned i = first > IR_HEAD ? first - IR_HEAD : 0;
    // A flash split across two gates can leave a one-count pair.
    // Require two equal lows bounded by higher neighbors. An isolated
    // wobble to that level, or strong contrast elsewhere in this train,
    // disqualifies this explanation.
    // Reach across a split flash even when tracking has just moved
    // the quiet count by one. Six banks are about one bit time.
    const unsigned offset = 6;
    unsigned singles = 0;
    for (unsigned j = i + 1; j + 1 < end; ++j) {
        unsigned q = highs(ring, j);
        if (highs(ring, j - 1) == q + 1 && highs(ring, j + 1) == q + 1) singles |= 1u << q;
        if (j >= i + offset && j + offset < end && highs(ring, j - offset) >= q + 4 &&
            highs(ring, j + offset) >= q + 4) {
            singles = ~0u;
            break;
        }
    }
    Train train = {.wire = wire, .tolerance = (3 * rx->period + 1) / 2};
    int t = 0, begin = -1, last = 0;
    for (i += offset; i + offset < end; i++) {
        unsigned dt = (ring[i & (IR_RING - 1)] - ring[(i - 1) & (IR_RING - 1)]) & IR_STAMP;
        if (dt < rx->period / 2 || dt > rx->period + 96) return PW_IR_INVALID;
        t += dt;
        unsigned q = highs(ring, i);
        // A full flash plus one exposure occupies less than four
        // nominal gates. Take the local high on *each* side, so a ramp
        // in background alone is insufficient to make a pulse.
        unsigned a = 0, b = 0;
        for (unsigned j = 1; j <= offset; ++j) {
            unsigned prev = highs(ring, i - j), next = highs(ring, i + j);
            a = prev > a ? prev : a;
            b = next > b ? next : b;
        }
        if (a <= q || b <= q) continue;
        if (a == q + 1 || b == q + 1) {
            if ((singles & (1u << q)) || highs(ring, i - 1) <= q || highs(ring, i + 1) != q ||
                highs(ring, i + 2) <= q)
                continue;
        }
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
