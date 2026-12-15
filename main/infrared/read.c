#include "radio.h"
#include <stdlib.h>

// Time relative to each 8N1 start bounds oscillator error to one
// character, whether this is the first byte or number 136.
// A 1.5-bank tolerance plus 2% drift over eight data bits must
// stay below half a bit. Scale by six to keep the arithmetic exact.
_Static_assert(9 * IR_PERIOD_MAX + 2 * 8 * 125 < 6250, "Shorten banks for 115200 baud");
// Budget the whole packet at 2% slow, followed by the silence
// needed to end it. Allow one APB clock for delay quantization.
_Static_assert((IR_RING - IR_HEAD) * (IR_PERIOD_MIN - 3) >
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
enum { FLANK = 8, LAG = 3, CHARACTER_GAP = 200 * 240 };

// If a flash can cross before the first read in two consecutive
// banks, the interval of phases giving zero highs spans a full bank.
// Ask for two such flashes. At the lowest tracked quiet (four),
// a split with at most four highs in total has lost at least four.
// If neither side saturates, use contrast throughout. The split can
// be uneven and a changing background can shift the landing.
static unsigned saturation_limit(const uint16_t *ring, unsigned begin, unsigned end)
{
    unsigned runs = 0, doubles = 0;
    for (unsigned j = begin + 1; j + 2 < end; ++j) {
        unsigned q = highs(ring, j);
        if (!q) {
            if (!highs(ring, j - 1)) continue;
            ++runs;
            if (!highs(ring, j + 1)) ++doubles;
        } else if (q < 4) {
            unsigned next = highs(ring, j + 1);
            if (next && q + next <= 4 && highs(ring, j - 1) >= q &&
                highs(ring, j + 2) >= next) return 0;
        }
    }
    // With phases spread across a bank the fraction doubled estimates
    // the surplus width. Keep one count of slack below a third of a
    // bank. Treat this as a choice of contrast, never as a baud estimate.
    if (doubles < 2) return 0;
    return 3 * doubles >= runs ? 1 : 2;
}

// A change in background can lift a saturated flash to one high.
// Look two banks out for the local quiet level. If a neighbor also
// dipped, the pair lost at least five highs together (5 4 1 5).
// An isolated 5 1 5 has no such support. Keep only the deeper bank.
static bool split_one(uint32_t left, uint32_t right)
{
    unsigned a = (left >> 4) & 15, b = (right >> 24) & 15;
    unsigned quiet = a < b ? a : b;
    unsigned previous = left & 15, next = right >> 28;
    return quiet >= 5 && previous && next && (previous < quiet || next < quiet);
}

static unsigned quiet_floor(const uint16_t *ring, unsigned begin, unsigned end, bool *broad)
{
    unsigned floor = IR_READS;
    bool deep = false;
    for (unsigned j = begin + LAG; j < end; ++j) {
        unsigned q = highs(ring, j);
        if (q < floor) {
            unsigned p = highs(ring, j - LAG);
            if (p < floor) floor = q > p ? q : p;
            // A valley, a recovery, then a second valley in three
            // banks. Two flashes need a whole bit. A single smooth
            // flash would also depress the bank in between. At least
            // the shallower of these dips is plausible quiet.
            if (q < floor) {
                unsigned other = highs(ring, j - 2);
                unsigned mid = highs(ring, j - 1);
                if (other < floor && mid > q && mid > other)
                    floor = q > other ? q : other;
            }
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
            // Two dips of four give comparable evidence. Keep a
            // lone one-count mark when only the start was deep.
            bool repeat = deep && q + 4 <= h;
            if (q + 4 <= h) deep = true;
            if (repeat || (q + 2 <= h && p + 2 <= h && sum + 5 <= 2 * h)) {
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
    // The confirming dip may be a whole character after the first.
    // Recover its predecessor from the ring, leaving the sampler free
    // to track just its time. Trim a clipped entry up to that point.
    unsigned onset = first;
    const unsigned lookback = IR_DIP_MAX / (IR_PERIOD_MIN - 3) + 1;
    for (unsigned j = first; j > 2 * LAG && first - j < lookback;) {
        --j;
        unsigned q = highs(ring, j - LAG) + IR_TRIGGER;
        if (highs(ring, j) >= q && highs(ring, j - 2 * LAG) >= q) {
            onset = j;
            break;
        }
    }
    for (unsigned j = start; j + 2 * FLANK + 2 * LAG < onset; ++j) {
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

// Keep full-contrast traffic even across long gaps. In particular
// two independent sends can meet in one buffer. Only scan for an
// additional trigger when a late dip might be a separate burst.
static bool triggered(const uint16_t *ring, unsigned i, unsigned end)
{
    for (; i + LAG < end; ++i) {
        unsigned threshold = highs(ring, i) + IR_TRIGGER;
        if (highs(ring, i - LAG) >= threshold && highs(ring, i + LAG) >= threshold)
            return true;
    }
    return false;
}

// Two isolated drops of one in the closing gap can also happen
// side by side on the bit clock. Transfer that evidence only across
// a fixed cadence with the same quiet level in every bit.
static unsigned quiet_dip(const uint16_t *ring, unsigned start, unsigned end)
{
    unsigned period = interval(ring, end - 1);
    if (period < IR_PERIOD_MIN - 3 || period > IR_PERIOD_MAX + 3 || period % 3)
        return IR_READS;
    // Leave both shoulders of the last trigger out of the comparison.
    unsigned span = IR_GAP / period - 2 * LAG;
    if (end - start <= span + 1) return IR_READS;
    unsigned top = highs(ring, end - 1);
    unsigned other = highs(ring, end - 2);
    if (other > top) top = other;
    if (top < 4 || top > 6) return IR_READS;

    unsigned dips = 0, away = 0;
    for (unsigned j = end - 1; j > start; --j) {
        unsigned q = highs(ring, j);
        if (q > top || interval(ring, j) != period) return IR_READS;
        away = q == top ? 0 : away + 1;
        if (j >= end - span) {
            if (away > 1 || q + 1 < top) return IR_READS;
            dips += away;
        } else if (dips < 2 || 3 * period * away > 6250) {
            return IR_READS;
        }
    }
    return top - 1;
}

// A shallow dip needs contrast at the same delay. A pair can
// also borrow the bit clock from other flashes on a flat stretch.
static bool shallow(const uint16_t *ring, unsigned start, unsigned i, unsigned end, unsigned q,
                    bool pair, bool leading)
{
    int period = interval(ring, i + 1);
    if (period % 3 || period < IR_PERIOD_MIN / 2) return false;
    bool flat = pair;
    unsigned matches = 0;
    for (int step = -1; step <= 1; step += 2) {
        int last = 0;
        unsigned j = i + (step > 0 && pair);
        unsigned recent = 0xffff;
        int reach = 4 * FLANK * period;
        // Include the neighboring starts even on a run of FFs.
        // Two lows can fall on the clock by accident. Look for the
        // same level between slots, where light cannot explain it.
        for (int dt = period; dt <= 21 * 6250 / 6; dt += period) {
            j += step;
            if (j <= start || j >= end - 1 || interval(ring, j + (step < 0)) != (unsigned)period) {
                // Require quiet out to the midpoint of the adjacent
                // slot on each side. Two confirming flashes can both
                // come later if tracking just moved the reads.
                if (6 * dt - 3 * period < 6250) flat = false;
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
            // Before the first trigger a lone dip in the preceding
            // quiet is evidence of jitter even if the sender happens
            // to arrive on that clock. Once on air it can be data.
            bool jitter = leading && step < 0 && x == q &&
                          highs(ring, j - 1) > q && highs(ring, j + 1) > q;
            int error = offset - slot * 12500;
            int allowance = 4 * period + slot * 250;
            if (jitter || !slot || abs(error) > allowance) {
                // The edge of a neighboring split can be a half
                // bank farther away than its center. Require the
                // deeper reading on the side toward the slot.
                int toward = error > 0 ? -step : step;
                if (x == q && abs(error) <= allowance + 3 * period &&
                    highs(ring, j + toward) < q)
                    continue;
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

// Four lows in a row can move the reads by one instruction per bank.
// A flash during the adjustment can show up as a late recovery.
static bool recovery(const Receiver *rx, const uint16_t *ring, unsigned i, uint32_t before,
                     uint32_t right, unsigned q, uint32_t bias, bool broad)
{
    if (!(before & 0xccccccccu)) return false; // still climbing off a rail
    if (q < 4 && !(before & 0xccc) && (right >> 28) >= q + 3)
        return true; // even allowing one count for the adjustment
    if (before & IR_EARLY) return false;
    // At four or higher the next four banks cannot move toward
    // more highs. A rise of two anywhere there is enough.
    if (q >= 4) return (right + bias) & 0x88880000u;

    // Did we actually move? At unit stride a three after an advance
    // would have been a two at the old delay. Compare to the last
    // quiet count before those four lows. Require a visible change
    // of cadence in the right direction on the first correction.
    if (rx->gate.stride != 1) return false;
    // On the second correction even a bright split can hold the
    // count down. Both intervals must show motion off the APB grid.
    if (!(before & 0xccccc) && (right >> 28) >= q + 2 &&
        interval(ring, i) % 3 && interval(ring, i - 1) % 3) return true;
    unsigned old = (before >> 16) & 15;
    if (broad || old < 4 || old >= 7) return false;
    int change = (int)interval(ring, i - 1) - (int)interval(ring, i);
    int shift = change * ir_direction(rx->gate);
    return shift == 1 || shift == 2;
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
    unsigned strong = saturation_limit(ring, i + FLANK, end - FLANK);
    bool broad = strong;
    unsigned floor = strong ? strong : quiet_floor(ring, i + FLANK, end, &broad);
    unsigned noise = broad ? IR_READS : quiet_dip(ring, i, end);
    unsigned early = strong ? floor : leading_floor(ring, i + FLANK, first, floor);
    // A seven or eight moves the read head toward a lower count.
    // A broad flash has enough contrast to exclude the return to
    // five. An isolated deep flash can still split into 6-5-5-6.
    unsigned ceiling = strong ? floor : broad ? 5 : floor ? 7 : 6;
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
    unsigned low = IR_PERIOD_MIN - 3, range = IR_PERIOD_MAX + 3 - low;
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
        bool leading = i + 2 * LAG < first;
        unsigned quiet = leading ? early : floor;
        if (second) {
            second = false;
        } else if (q >= quiet) {
            if (q >= ceiling && (q != 1 || !split_one(before, right))) continue;
            uint32_t bias = (6 - q) * ones;
            if (!((before + bias) & (ones << 3)) || !((right + bias) & (ones << 3))) {
                if (!recovery(rx, ring, i, before, right, q, bias, broad)) {
                    unsigned next = right >> 28;
                    bool pair = next == q;
                    if (broad || q == noise || q > 5 || (before & 15) <= q || next < q ||
                        (pair && ((right >> 24) & 15) <= q) ||
                        !shallow(ring, start, i, end, q, pair, leading))
                        continue;
                    second = pair;
                }
            }
        }
        // In a strong train keep the local bottoms. Two banks to
        // either side is under half a bit even at maximum cadence.
        // A sloping shoulder can otherwise join two adjacent zeros.
        if (broad && q >= 2) {
            unsigned cut = q - 1;
            if ((before & 15) < cut || ((before >> 4) & 15) < cut ||
                (right >> 28) < cut || ((right >> 24) & 15) < cut)
                continue;
        }
        if (begin >= 0 && t - last > 960) {
            // Every character starts with light. Even 100 µs
            // between cartridge writes plus one slow character
            // leaves room for rounding within 200 µs. Separate
            // weak activity outside the triggered burst at either end.
            bool separate = t - last > CHARACTER_GAP;
            if (separate && i <= first) {
                train.n = 0;
                invalid = false;
            } else if (i > first && t - last > IR_DIP_MAX && !triggered(ring, i, end)) {
                // Even a run of FF supplies a start every 87 µs. An
                // isolated shallow dip later than that needs another
                // trigger to join the train across an inter-write gap.
                break;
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
