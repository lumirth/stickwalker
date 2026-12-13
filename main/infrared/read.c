#include "radio.h"
#include <stdlib.h>

// Time relative to each 8N1 start bounds oscillator error to one
// character, whether this is the first byte or number 136.
// A 1.5-bank tolerance plus 2% drift over eight data bits must
// stay below half a bit. Scale by six to keep the arithmetic exact.
_Static_assert(9 * IR_PERIOD_MAX + 2 * 8 * 125 < 6250, "Shorten banks for 115200 baud");
// Budget the whole packet at 2% slow, followed by the silence
// needed to end it. Allow one APB clock for delay quantization.
_Static_assert((IR_RING - IR_HEAD) * (IR_TRACK_MIN - 3) >
                   PW_IR_CAPACITY * 10 * 2125 + IR_GAP,
               "Leave enough banks after the trigger for a full packet and gap");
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

// The trigger compares readings three banks apart on either side of a
// low. At the working cadence that is about half a slot. Even a split
// flash usually leaves the higher reading quiet. Take the lowest such
// reference over the settled train. Tracking holds quiet in [4,6].
// Allow the two shoulders to wander across that range. A depth of
// five still leaves at least three counts of contrast.
enum { FLANK = 8, LAG = 3 };

static unsigned quiet_floor(const uint16_t *ring, unsigned begin, unsigned end, bool *broad)
{
    unsigned floor = IR_READS;
    for (unsigned j = begin + LAG; j < end; ++j) {
        unsigned q = highs(ring, j);
        if (q < floor) {
            unsigned p = highs(ring, j - LAG);
            if (p < floor) floor = q > p ? q : p;
        }
        // A split flash samples both sides of the recharge gap.
        // Three counts on one side and four on the other give at
        // least five steps of total displacement before drift, even
        // after subtracting a rounding step on each side. In that
        // regime require a local contrast of two for every mark.
        if (q <= 4 && j + LAG < end) {
            unsigned p = highs(ring, j - 1);
            unsigned l = highs(ring, j - LAG), r = highs(ring, j + LAG);
            unsigned h = l < r ? l : r;
            if (h > 6) h = 6;
            unsigned sum = p + q;
            if (q + 3 <= h && p + 3 <= h && sum + 7 <= 2 * h) {
                *broad = true;
                return 0;
            }
            // A two-plus-three split still buys room to treat the
            // tracking band (4..6) and one step below the shoulders
            // as possible quiet. Keep the timing test for shallow pairs.
            if (q + 2 <= h && p + 2 <= h && sum + 5 <= 2 * h) {
                unsigned level = h > 4 ? 4 : h - 1;
                if (level < floor) floor = level;
            }
        }
        // An isolated deep mark settles the floor question. Keep
        // looking for a broad one before excluding shallow pairs.
        if (floor && j >= begin + FLANK && j + FLANK < end &&
            highs(ring, j - FLANK) >= q + 5 && highs(ring, j + FLANK) >= q + 5)
            floor = 0;
    }
    return floor;
}

// A change in background during our own send can leave the first
// few readings pinned at zero. Start after those corrections. Once
// we see a drop from four or more to two or less, protect it. A
// later correction might occur in the middle of the first character.
static unsigned settled_start(const uint16_t *ring, unsigned first)
{
    unsigned start = first > IR_HEAD ? first - IR_HEAD : 0;
    unsigned recent = 0xffff;
    // Protect the trigger, a full preceding bit (up to ten
    // banks at minimum period), and the reader's left flank.
    for (unsigned j = start; j + 2 * FLANK + 2 * LAG < first; ++j) {
        unsigned q = highs(ring, j);
        if (j >= start + FLANK && q < 3 && (recent & IR_EARLY)) break;
        recent = (recent << 4) | q;
        if (q >= 7 || !(recent & IR_EARLY)) start = j + 1;
    }
    return start;
}

// Before the first trigger we can also recognize a level punctuated
// exclusively by split flashes. A later change of background would
// otherwise erase entire leading characters. Stop before the trigger's
// own three samples on either side. The UART still checks every mark.
static unsigned leading_floor(const uint16_t *ring, unsigned begin, unsigned first, unsigned floor)
{
    if (!floor || first <= begin + 2 * LAG) return floor;
    unsigned high = highs(ring, begin);
    if (high <= floor) return floor;
    for (unsigned j = begin; j + 2 * LAG < first; ++j) {
        unsigned q = highs(ring, j);
        if (q == high) continue;
        if (q + 1 != high || highs(ring, j + 1) != q || highs(ring, j + 2) != high) return floor;
        j += 2;
    }
    return high;
}

static unsigned interval(const uint16_t *ring, unsigned i)
{
    return (ring[i & (IR_RING - 1)] - ring[(i - 1) & (IR_RING - 1)]) & IR_STAMP;
}

// A shallow dip needs contrast at the same delay. A pair can
// also borrow the bit clock from other flashes on a flat stretch.
static bool shallow(const uint16_t *ring, unsigned start, unsigned i, unsigned end, unsigned q,
                    bool pair)
{
    int period = interval(ring, i + 1);
    if (period % 3 || period < IR_PERIOD_MIN / 2) return false;
    bool flat = pair;
    unsigned matches = 0;
    for (int step = -1; step <= 1; step += 2) {
        int last = 0;
        unsigned j = i + (step > 0 && pair);
        unsigned recent = 0xffff;
        int reach = 2 * FLANK * period;
        for (int dt = period; dt <= 11 * 6250 / 6; dt += period) {
            j += step;
            if (j <= start || j >= end - 1 || interval(ring, j + (step < 0)) != (unsigned)period) {
                // At least a bit and a half on each side.
                if (dt * 2 < 6250) flat = false;
                break;
            }
            // One shoulder suffices to establish the second count of
            // contrast. Limit how much drift it could include.
            unsigned x = highs(ring, j);
            // A seven before this dip or four lows after it
            // can create the contrast by moving the reads. The
            // bus can hide that move in the recorded intervals.
            if (step < 0 ? x >= 7 : !(recent & IR_EARLY)) reach = 0;
            recent = (recent << 4) | x;
            if (dt <= reach && x >= q + 2) return true;
            if (!flat && dt >= reach) break;
            if (x > q || !flat) continue;

            // Every other low on this stretch must fit a possible
            // flash. Count independent slots with a dip at least
            // two deep or two wide. Include the half bank between
            // the candidate's center and its edge.
            // Scale by six to keep the half bank exact. Allow two
            // thirds of a bank plus the same 2% as the byte clock.
            int offset = 6 * dt + 3 * period;
            int slot = (offset + 6250) / 12500;
            if (!slot || abs(offset - slot * 12500) > 4 * period + slot * 250) {
                flat = false;
                continue;
            }
            if (slot != last && (x < q || highs(ring, j + step) <= q)) {
                ++matches;
                last = slot;
            }
        }
    }
    return flat && matches >= 2;
}

int ir_decode(const Receiver *rx, const uint16_t ring[IR_RING], unsigned first, unsigned end,
              uint8_t wire[PW_IR_CAPACITY])
{
    if (first >= end) return 0;
    if (end - first >= IR_RING - IR_HEAD) return PW_IR_INVALID;
    unsigned i = settled_start(ring, first);
    const unsigned period = rx->period;
    if (period < IR_PERIOD_MIN || period > IR_PERIOD_MAX || end - i <= 2 * FLANK)
        return PW_IR_INVALID;
    // The first flank may still be moving off a rail on entry.
    bool broad = false;
    unsigned floor = quiet_floor(ring, i + FLANK, end, &broad);
    unsigned early = leading_floor(ring, i + FLANK, first, floor);
    // A seven or eight moves the read head toward a lower count.
    // On a high-contrast train, treating the resulting return to five
    // as another dip can bridge adjacent zeros. Use settled shoulders
    // up to six. Keep the full range for shallow contrasts.
    unsigned ceiling = floor ? 7 : 5;
    Train train = {.wire = wire, .tolerance = (3 * period + 1) / 2};
    int begin = -1, last = 0;
    // Eight counts per register. For q <= 6, x + (6 - q) has bit
    // three set exactly when x >= q + 2. Even x = 8 gives at most
    // fourteen, so no carry can cross a four-bit lane.
    const uint32_t ones = 0x11111111u;
    const unsigned start = i;
    bool second = false, invalid = false;
    uint32_t left = 0, right = 0;
    for (unsigned d = 0; d < FLANK; ++d) {
        left = (left << 4) | highs(ring, i + d);
        right = (right << 4) | highs(ring, i + FLANK + d);
    }
    // Keep t on the same clock as the records. Subtracting
    // the low bits of t recovers each delta, including through wrap.
    i += FLANK;
    int t = ring[(i - 1) & (IR_RING - 1)] & IR_STAMP;
    unsigned previous = (t - ring[(i - 2) & (IR_RING - 1)]) & IR_STAMP;
    unsigned low = IR_TRACK_MIN - 3, range = IR_PERIOD_MAX + 3 - low;
    for (; i + FLANK < end; i++) {
        unsigned word = ring[i & (IR_RING - 1)];
        unsigned dt = (word - t) & IR_STAMP;
        // Unsigned subtraction tests both ends of the interval. Also
        // reject a discontinuity even within the full tracking range.
        if (dt - low > range || abs((int)dt - (int)previous) > 96)
            return PW_IR_INVALID;
        previous = dt;
        t += dt;
        unsigned q = word >> 12;
        uint32_t before = left;
        left = (left << 4) | q;
        right = (right << 4) | highs(ring, i + FLANK);
        unsigned quiet = i + 2 * LAG < first ? early : floor;
        if (second) {
            second = false;
        } else if (q >= quiet) {
            if (q >= ceiling) continue;
            uint32_t bias = (6 - q) * ones;
            if (!((before + bias) & (ones << 3)) || !((right + bias) & (ones << 3))) {
                // Four lows in a row move the reads toward more
                // highs by at most one count. A jump of three back
                // up from a dip still leaves two counts of contrast.
                bool rebound = q < 4 && !(before & 0xccc) && (before & 0xccccc000u) &&
                               (right >> 28) >= q + 3;
                if (!rebound) {
                    unsigned next = right >> 28;
                    bool pair = next == q;
                    if (broad || q > 5 || (before & 15) <= q || next < q ||
                        (pair && ((right >> 24) & 15) <= q) ||
                        !shallow(ring, start, i, end, q, pair))
                        continue;
                    second = pair;
                }
            }
        }
        if (begin >= 0 && t - last > 960) {
            // A shallow hit cannot extend the sampler's deadline. While
            // looking back, discard the entire earlier burst at a full
            // gap, including any framing error in those weak hits.
            if (i <= first && t - last > IR_GAP) {
                train.n = 0;
                invalid = false;
            } else if (!invalid && !mark(&train, (begin + last) / 2)) {
                if (i > first) return PW_IR_INVALID;
                invalid = true;
            }
            begin = -1;
        }
        if (begin < 0) begin = t;
        last = t;
    }
    if (invalid || begin < 0 || !mark(&train, (begin + last) / 2)) return PW_IR_INVALID;
    return train.n;
}
