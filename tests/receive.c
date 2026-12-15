// Supply observed words directly. Use a free-running UART clock, arbitrary
// pre-roll and a ring that has turned over several times. No optical model
// or application packet constants take part in these reader tests.
#include "infrared/radio.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static uint16_t words[IR_RING];
static uint8_t wire[PW_IR_CAPACITY];

static void put(unsigned index, unsigned period, unsigned q) {
    words[index % IR_RING] = (q << 12) | ((index * period) & IR_STAMP);
}

static void decode(unsigned period, double baud, unsigned start, unsigned count) {
    Receiver rx = {.period = period};
    uint8_t expected[PW_IR_CAPACITY];
    double bit = 240e6 / baud;
    unsigned end = start + (unsigned)ceil(count * 10 * bit / period) + 32;
    for (unsigned i = start - IR_HEAD; i < end; ++i)
        put(i, period, 5);
    for (unsigned i = 0; i < count; i++) {
        expected[i] = (start + i * 73) & 255;
        for (unsigned b = 0; b < 9; b++) {
            if (b && (expected[i] & (1 << (b - 1))))
                continue;
            unsigned j = start + (unsigned)round((10 * i + b) * bit / period);
            put(j, period, 2);
            if ((i + b) & 1)
                put(j + 1, period, 1);
        }
    }
    assert(ir_decode(&rx, words, start, end, wire) == (int)count);
    assert(!memcmp(wire, expected, count) &&
           "Recover the 8N1 data, including the first pulse across ring wrap");
    words[(start + 4) % IR_RING] += 110;
    assert(ir_decode(&rx, words, start, end, wire) == PW_IR_INVALID &&
           "Reject a discontinuous clock in the read window");
}

// In one train, tracking adjusts after four low readings in a row.
// The other has unusually high shoulders on its start. On both,
// the second data bit is represented by a dip of just one count.
static void settled(void) {
    Receiver rx = {.period = 300};
    for (unsigned q = 4; q <= 5; ++q) {
        for (unsigned i = 0; i < 120; ++i)
            put(i, rx.period, q);
        if (q == 4) {
            for (unsigned i = 1; i <= 4; ++i) {
                put(i, rx.period, 3);
                put(i + 8, rx.period, 3);
            }
        } else {
            put(57, rx.period, 6);
            put(73, rx.period, 6);
        }
        put(65, rx.period, 2);
        put(79, rx.period, q - 1);
        assert(ir_decode(&rx, words, 68, 120, wire) == 1 && wire[0] == 0xfd &&
               "Estimate quiet after settling and keep one-count data beside a deeper start");
    }
}

// A smooth pulse can span adjacent banks. Inserting a recovery in the
// middle takes away the evidence for a quiet count of five. A dip two
// counts deep still carries data on the same moving background.
static void quiet_between(void) {
    unsigned p = 387, m = IR_RING - 1;
    Receiver rx = {.period = p};
    for (unsigned i = m - 8 - IR_HEAD; i < m + 100; i++)
        put(i, p, 5);
    put(m - 11, p, 2);
    put(m - 6, p, 3);
    put(m, p, 4);
    put(m + 1, p, 4);
    put(m + 2, p, 4);
    assert(ir_decode(&rx, words, m - 8, m + 100, wire) == 1 && wire[0] == 0xfc &&
           "Keep a continuous shallow valley across three banks");
    put(m + 1, p, 5);
    assert(ir_decode(&rx, words, m - 8, m + 100, wire) == 1 && wire[0] == 0xfe &&
           "Use two valleys separated by one high to learn that quiet includes four");
}

// The light can move during our transmission. A read head centered
// on five can come back to an entirely clipped pin. A flash has
// a falling edge before the rise. Here we see only a rise.
static void arrival(void) {
    Receiver rx = {.period = 300};
    for (unsigned i = 0; i < 184; ++i)
        put(i, rx.period, i < 11 ? 0 : i < 23 ? 1 + (i - 11) / 3 : 4);
    put(81, rx.period, 0);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xff &&
           "Require a falling edge so a return from the rail cannot create an FF byte");
}

// At the same depth a split and a single tell us different things.
// Only the split establishes a whole period of visible phases at
// depth four. One-count jitter preceded the split. On the weaker train it
// takes the entire second flash to produce the same one-count dip.
static void depth(void) {
    Receiver rx = {.period = 300};
    for (unsigned i = 0; i < 184; ++i)
        put(i, rx.period, 4);
    put(14, rx.period, 3);
    put(22, rx.period, 3);
    put(81, rx.period, 0);
    put(82, rx.period, 0);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xff &&
           "Use a wide deep flash to separate one-count quiet jitter from a real start");
    // A shallow shadow after the last character can also be a
    // single quiet transition. The earlier split tells us which.
    for (unsigned i = 0; i < 184; ++i)
        put(i, rx.period, i < 100 ? 6 : 5);
    put(81, rx.period, 3);
    put(82, rx.period, 2);
    put(172, rx.period, 4);
    put(173, rx.period, 4);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xff &&
           "Use the depth relative to the shoulders to exclude a late one-count wobble");
    // A two-plus-three split allows one step of quiet drift.
    // A two-count drop in the next slot still carries a data bit.
    for (unsigned i = 0; i < 184; ++i)
        put(i, rx.period, 6);
    put(81, rx.period, 4);
    put(82, rx.period, 3);
    put(89, rx.period, 4);
    put(108, rx.period, 5);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xfe &&
           "Allow one count of drift after a two-plus-three split while keeping two-count data");
    for (unsigned i = 110; i < 184; ++i)
        put(i, rx.period, 5);
    put(165, rx.period, 4);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xfe &&
           "Allow quiet to cross the tracking range without inventing a final FF");
    for (unsigned i = 0; i < 184; ++i)
        put(i, rx.period, 4);
    put(81, rx.period, 0);
    put(88, rx.period, 3);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xfe &&
           "An isolated zero at depth four still allows a one-count data flash");
    put(95, rx.period, 0);
    assert(ir_decode(&rx, words, 84, 184, wire) == 1 && wire[0] == 0xfd &&
           "After repeated depth four, require more than one isolated step even on the clock");

    // At 309 cycles a slot is 6.74 banks. The lows at 80 and 81
    // borrow the clock from the other marks. The nearer edge at
    // 93 lies 0.98 bank from its slot, the center only 0.48.
    rx.period = 309;
    for (unsigned i = 0; i < 184; ++i)
        put(i, rx.period, 4);
    put(60, rx.period, 0);
    put(67, rx.period, 0);
    put(80, rx.period, 3);
    put(81, rx.period, 3);
    put(93, rx.period, 3);
    put(94, rx.period, 2);
    assert(ir_decode(&rx, words, 63, 184, wire) == 1 && wire[0] == 0xea &&
           "Locate an uneven split by the shared center when its deeper bank is on time");
}

// Two bright flashes, nine banks apart. A high of seven shifts the
// read head. The intervening five is quiet on the adjusted trajectory.
static void adjacent(void) {
    Receiver rx = {.period = 234};
    for (unsigned i = 0; i < 100; ++i)
        put(i, rx.period, 6);
    unsigned pattern[] = {1, 0, 0, 2, 6, 6, 7, 5, 6, 1, 0, 0, 2, 7};
    for (unsigned i = 0; i < sizeof(pattern) / sizeof(pattern[0]); ++i)
        put(40 + i, rx.period, pattern[i]);
    assert(ir_decode(&rx, words, 43, 100, wire) == 1 && wire[0] == 0xfe &&
           "Keep adjacent bright flashes separate across a tracking correction");

    // The second shoulder follows a correction. Each three has
    // five on both sides, yet the deeper minima are a whole bit apart.
    rx.period = 393;
    for (unsigned i = 0; i < 100; ++i)
        put(i, rx.period, 5);
    unsigned shoulder[] = {5, 4, 4, 4, 4, 0, 0, 4, 3, 3, 0, 0, 5, 4, 5};
    for (unsigned i = 0; i < sizeof(shoulder) / sizeof(*shoulder); ++i)
        put(31 + i, rx.period, shoulder[i]);
    put(15, rx.period, 0);
    put(16, rx.period, 0);
    assert(ir_decode(&rx, words, 18, 100, wire) == 1 && wire[0] == 0xe7 &&
           "Keep the two adjacent deep minima separate through an uneven recovery");
}

static void shallow(void) {
    const unsigned start = IR_RING;
    const unsigned end = start + 100;
    Receiver rx = {.period = 300};
    for (unsigned i = start - IR_HEAD; i < end; ++i)
        put(i, 300, 5);
    put(start, 300, 3);
    put(start + 4, 300, 0);
    assert(ir_decode(&rx, words, start, end, wire) == PW_IR_INVALID &&
           "Reject a flash between slots instead of publishing a guessed bit");
    put(start + 4, 300, 5);
    put(start + 7, 300, 4);
    put(start + 8, 300, 4);
    assert(ir_decode(&rx, words, start, end, wire) == 1 && wire[0] == 0xfe);
    put(start + 46, 300, 4);
    assert(ir_decode(&rx, words, start, end, wire) == PW_IR_INVALID &&
           "Reject a shallow off-clock mark instead of erasing a plausible data flash");
    put(start + 46, 300, 5);
    put(start + 7, 300, 5);
    put(start + 8, 300, 5);
    put(start + 21, 300, 4);
    assert(ir_decode(&rx, words, start, end, wire) == 1 && wire[0] == 0xfb &&
           "Keep a shallow flash on a stable plateau");
    put(start - 15, 300, 4);
    put(start - 12, 300, 4);
    assert(ir_decode(&rx, words, start, end, wire) == 1 && wire[0] == 0xff &&
           "Recognize one-count variation even when no four consecutive readings are low");
    assert(ir_decode(&rx, words, INT32_MAX, end, wire) == 0);
    assert(ir_decode(&rx, words, start, start + IR_RING - IR_HEAD, wire) == PW_IR_INVALID);
}

// The rising edge of the trigger can arrive several characters into
// a weak reply. A run of isolated starters all split between two banks
// can be too shallow to trigger while still giving a complete byte clock.
static void prefix(void) {
    const unsigned start = IR_RING - 9, period = 300;
    const unsigned deep = start + 347; // five character times
    Receiver rx = {.period = period};
    for (unsigned i = start - IR_HEAD; i < deep + 100; ++i)
        put(i, period, 5);
    for (int i = 0; i < 5; ++i) {
        unsigned mark = start + (i * 625 + 4) / 9;
        put(mark, period, 4);
        put(mark + 1, period, 4);
    }
    put(deep, period, 3);
    assert(ir_decode(&rx, words, deep + 3, deep + 100, wire) == 6 &&
           "Look back far enough to recover the quiet leading characters");
    for (int i = 0; i < 6; ++i)
        assert(wire[i] == 0xff);
    // A quiet count near the correction point can temporarily dip
    // one step on either side of a split mark.
    put(deep + 4, period, 3);
    put(deep + 5, period, 3);
    put(deep + 6, period, 3);
    put(deep + 7, period, 2);
    put(deep + 8, period, 2);
    put(deep + 9, period, 6);
    put(deep + 10, period, 6);
    assert(ir_decode(&rx, words, deep + 3, deep + 100, wire) == 6 && wire[5] == 0xfe &&
           "Recover a split mark when the tracking loop moves during a flash");
}

// A one-count crossing before a long silence could be real light or
// ordinary background variation. The burst ending rule separates
// either one from the actual reply.
static void separated(void) {
    const unsigned start = IR_RING + 19, period = 300;
    Receiver rx = {.period = period};
    for (unsigned j = start - IR_HEAD; j < start + 560; ++j)
        put(j, period, 5);
    // 1.25 µs per bank. No character bridges 300 µs of quiet.
    put(start - 240, period, 4);
    put(start, period, 3);
    put(start + 7, period, 3);
    assert(ir_decode(&rx, words, start + 3, start + 100, wire) == 1 && wire[0] == 0xfe &&
           "Ignore isolated jitter a whole packet gap before the trigger");

    // Nine banks between dips fit no data slot. Move this malformed
    // prefix within 150 µs and it can belong to the same reply.
    put(start - 249, period, 4);
    assert(ir_decode(&rx, words, start + 3, start + 100, wire) == 1 && wire[0] == 0xfe &&
           "Discard framing errors along with the hits before a complete packet gap");
    put(start - 249, period, 5);
    put(start - 240, period, 5);
    // A one-count crossing 100 µs after the final flash falls
    // between the continuous character clock and a second write.
    put(start + 87, period, 4);
    assert(ir_decode(&rx, words, start + 3, start + 331, wire) == 1 && wire[0] == 0xfe &&
           "Do not append an unsupported FF after the last character deadline");
    put(start + 87, period, 5);
    put(start + 210, period, 4);
    assert(ir_decode(&rx, words, start + 3, start + 331, wire) == 1 && wire[0] == 0xfe &&
           "Isolated jitter in the closing silence cannot extend a packet");
    put(start + 210, period, 3);
    assert(ir_decode(&rx, words, start + 3, start + 540, wire) == 2 &&
           wire[0] == 0xfe && wire[1] == 0xff &&
           "Preserve a second triggered transmission inside the same listen");
    put(start - 129, period, 4);
    put(start - 120, period, 4);
    assert(ir_decode(&rx, words, start + 3, start + 100, wire) == PW_IR_INVALID &&
           "Keep the error when the malformed prefix belongs to the same reply");
}

// Every point on a flat bottom is at most eight samples from each
// shoulder only in their intersection. A width of fifteen leaves one
// such point, a width of sixteen leaves none. Check all count pairs
// directly, including carries into neighboring lanes and through wrap.
static void shoulders(void) {
    const unsigned start = IR_RING - 5;
    Receiver rx = {.period = 300};
    for (unsigned q = 0; q <= IR_READS; ++q)
        for (unsigned high = q; high <= IR_READS; ++high)
            for (unsigned width = 1; width <= 17; ++width) {
                for (unsigned i = start - IR_HEAD; i < start + 64; ++i)
                    put(i, 300, i >= start && i < start + width ? q : high);
                int got = ir_decode(&rx, words, start, start + 64, wire);
                bool dip = (high >= q + 2 && width <= 15) || (high == q + 1 && width <= 3);
                assert((dip ? got == 1 && wire[0] == 0xff : got == PW_IR_INVALID) &&
                       "Check the eight-lane shoulder test and the three-bank quiet estimate");
            }
}

static void drift(void) {
    // Retard the reads by one two-cycle instruction per bank, then
    // hold the new timing. The accumulated change can exceed 96.
    const unsigned start = 100, length = 210;
    unsigned stamp = 0;
    Receiver rx = {.period = 300};
    for (unsigned i = 0; i < length; ++i) {
        stamp += 300 + (i < 60 ? i * 2 : 120);
        unsigned q = i == start || i == start + 10 ? 1 : 5;
        words[i] = (q << 12) | (stamp & IR_STAMP);
    }
    assert(ir_decode(&rx, words, start + 3, length, wire) == 1 && wire[0] == 0xfd &&
           "Follow incremental tracking through the full adjustment range");
    words[start + 5] += 110;
    assert(ir_decode(&rx, words, start + 3, length, wire) == PW_IR_INVALID &&
           "Reject a single stall even after settling at a new cadence");
}

// A shallow single needs two counts of contrast somewhere. The bus can
// absorb a delay change while the sampler keeps the same timestamps.
static void moving_reference(void) {
    const unsigned m = IR_RING - 1;
    Receiver rx = {.period = 297};
    for (unsigned i = m - IR_HEAD - 18; i < m + 140; ++i)
        put(i, 297, 5);
    put(m + 90, 297, 4);
    put(m + 93, 297, 4);
    put(m - 7, 297, 3);
    put(m, 297, 4);
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xff &&
           "A single count of jitter on the bit clock needs independent contrast");
    put(m + 14, 297, 6);
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xfe &&
           "Look beyond the closest readings for the second count of contrast");
    put(m + 14, 297, 5);
    put(m - 13, 297, 7);
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xff &&
           "A seven steers the following readings down even on an unchanged bus clock");
}

// A single lamp cycle can take quiet from four to three and back.
// The missed bit in each of these characters splits evenly across the
// recharge. Compare both sources of evidence across the ring seam.
static void split_flash(void) {
    const unsigned m = IR_RING - 1;
    Receiver rx = {.period = 297};
    for (unsigned i = m - IR_HEAD - 18; i < m + 140; ++i)
        put(i, 297, 4);
    put(m + 90, 297, 3);
    put(m + 93, 297, 3); // the quiet floor over the whole train is three
    put(m - 7, 297, 2);  // start
    put(m, 297, 3);
    put(m + 1, 297, 3);
    put(m + 14, 297, 5); // higher level on just one side
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xfe &&
           "Look for a second count of displacement before the next change of delay");
    put(m - 7, 297, 4);
    put(m - 21, 297, 0);
    put(m - 29, 297, 5);
    put(m - 13, 297, 5);
    assert(ir_decode(&rx, words, m - 18, m + 140, wire) == 1 && wire[0] == 0xfb &&
           "A large displacement in just one bank still allows a shallow pair");
    put(m - 20, 297, 0);
    assert(ir_decode(&rx, words, m - 18, m + 140, wire) == 1 && wire[0] == 0xff &&
           "Skip the shallow pair test after a broad, deep flash");
    put(m - 29, 297, 4);
    put(m - 21, 297, 4);
    put(m - 20, 297, 4);
    put(m - 13, 297, 4);
    put(m - 7, 297, 2);
    // The same apparent depth across a tracking shift carries less
    // evidence. A one-tick displacement changes both adjacent intervals.
    words[(m + 10) % IR_RING]++;
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xff &&
           "Compare distant shoulders only while the read timing stays fixed");
    put(m + 10, 297, 4);
    put(m + 14, 297, 4);
    put(m - 6, 297, 2); // two independent split references
    put(m + 7, 297, 3);
    put(m + 8, 297, 2);
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xfc &&
           "Check the quiet readings between neighboring split flashes on the same bit clock");
    put(m + 18, 297, 3); // between bit times
    assert(ir_decode(&rx, words, m - 4, m + 140, wire) == 1 && wire[0] == 0xfd &&
           "A dip in a required quiet interval defeats a flat background estimate");

    // The centers are 11.5, then 12.5 banks apart. Both gaps fit
    // two slots at the fast end of the clock range. The shorter
    // falls just outside a one-percent allowance.
    rx.period = 339;
    for (unsigned i = m - IR_HEAD - 18; i < m + 140; ++i)
        put(i, 339, 4);
    put(m + 90, 339, 3);
    put(m + 93, 339, 3);
    put(m - 11, 339, 2);
    put(m, 339, 3);
    put(m + 1, 339, 3);
    put(m + 13, 339, 2);
    assert(ir_decode(&rx, words, m - 8, m + 140, wire) == 1 && wire[0] == 0xf5 &&
           "Allow the same two percent clock range for split flashes and whole characters");
}

// At 297 cycles per bank seven banks are within five cycles of a
// bit. Force a tracking correction at three different parts of a
// character. The quiet floor over these stretches is three.
static void following_quiet(void) {
    const unsigned m = IR_RING - 2, period = 297;
    Receiver rx = {.period = period};
    for (unsigned i = m - IR_HEAD; i < m + 110; ++i)
        put(i, period, 4);
    put(m, period, 2);
    put(m + 7, period, 2);
    for (int i = 11; i < 15; i++) put(m + i, period, 3);
    put(m + 35, period, 1);
    assert(ir_decode(&rx, words, m + 38, m + 110, wire) == 1 && wire[0] == 0xee &&
           "Retain an early dip from four to two across a correction before the trigger");

    for (unsigned i = m; i < m + 110; ++i)
        put(i, period, i < m + 22 ? 4 : 6);
    put(m, period, 2);
    for (int i = 16; i < 22; i++) put(m + i, period, 3);
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xfb &&
           "A three-count rise takes more than one step of tracking");
    for (int i = 22; i < 30; i++) put(m + i, period, 5);
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xff &&
           "One count of motion and one of rounding can explain a two-count rise");

    put(m + 21, period, 4);
    put(m + 24, period, 6);
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xfb &&
           "The first four ends the correction and buys four readings to see a rebound");

    for (unsigned i = m; i < m + 110; ++i)
        put(i, period, 4);
    put(m, period, 2);
    put(m + 7, period, 3);
    put(m + 8, period, 3);
    put(m + 21, period, 2);
    put(m + 90, period, 3);
    put(m + 93, period, 3);
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xfa &&
           "Both single and split flashes can establish the clock of an adjacent pair");
    put(m + 60, period, 3);
    put(m + 63, period, 3);
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xfb &&
           "A similar dip halfway between the last data slot and stop contradicts flat quiet");

    // The tracker has just reached quiet. Only five samples of it
    // precede the first flash, which was too shallow to trigger.
    for (unsigned i = m - 16; i < m + 110; ++i)
        put(i, period, i < m - 5 ? 3 : 4);
    put(m - 5, period, 5);
    put(m, period, 3);
    put(m + 1, period, 3);
    put(m + 7, period, 2);
    put(m + 14, period, 2);
    assert(ir_decode(&rx, words, m + 10, m + 110, wire) == 1 && wire[0] == 0xfc &&
           "Keep a whole bit before the triggering dip, including its left flank");
}

// With unit spacing an advance adds one high to an interior count.
// Compare otherwise identical words when the adjustment was clipped,
// when it actually took place and when the reads were wider apart.
static void correction(void) {
    const unsigned m = IR_RING - 20, period = 297;
    Receiver rx = {.period = period, .gate.stride = 1};
    for (unsigned i = m - IR_HEAD; i < m + 110; ++i)
        put(i, period, i < m + 22 ? 4 : 5);
    put(m, period, 2);
    for (int i = 16; i < 21; i++) put(m + i, period, 3);
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xff &&
           "Respect a two-count recovery when the requested move could have been clipped");
    for (int i = 20; i < 110; ++i) {
        unsigned index = (m + i) % IR_RING;
        unsigned time = (m + i) * period - (i == 20 ? 2 : 4);
        words[index] = (words[index] & 0xf000) | (time & IR_STAMP);
    }
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xfb &&
           "Three highs immediately after advancing mean two at the old delay");
    rx.gate.stride = 2;
    assert(ir_decode(&rx, words, m + 3, m + 110, wire) == 1 && wire[0] == 0xff &&
           "A half-read step need not change the count");
}

// A lone four before a pair can be a quiet reading. Even if the
// device starts transmitting on the very same grid a few bits later,
// that coincidence cannot promote the pair to a start of its own.
static void early_jitter(void) {
    const unsigned m = IR_RING - 40, p = 297;
    Receiver rx = {.period = p};
    for (unsigned i = m - IR_HEAD; i < m + 150; ++i)
        put(i, p, 5);
    put(m, p, 4);
    put(m + 1, p, 4);
    put(m + 28, p, 2);
    put(m + 35, p, 2);
    put(m + 100, p, 4);
    put(m + 103, p, 4);
    assert(ir_decode(&rx, words, m + 31, m + 150, wire) == 1 && wire[0] == 0xe7 &&
           "Keep a leading split when the earlier readings are quiet");
    put(m - 7, p, 4);
    assert(ir_decode(&rx, words, m + 31, m + 150, wire) == 1 && wire[0] == 0xfe &&
           "Do not borrow a later bit clock through earlier one-count jitter");
}

// A genuine split and two stray lows can occupy the same slot.
// Use the closing quiet only while its baseline belongs to the data.
static void closing_quiet(void) {
    const unsigned m = IR_RING - 5, p = 297, end = m + 18 + IR_GAP / p + 1;
    Receiver rx = {.period = p};
    for (unsigned i = m - IR_HEAD; i < end; ++i)
        put(i, p, 5);
    put(m - 120, p, 4);
    put(m - 117, p, 4); // a four can be quiet
    put(m, p, 2);
    put(m + 7, p, 4);
    put(m + 8, p, 4);
    put(m + 14, p, 2);
    assert(ir_decode(&rx, words, m + 3, end, wire) == 1 && wire[0] == 0xfc &&
           "A split on the clock is plausible against a steady background");
    put(end - 37, p, 4);
    put(end - 161, p, 4);
    assert(ir_decode(&rx, words, m + 3, end, wire) == 1 && wire[0] == 0xfd &&
           "Check isolated dips in the closing gap before accepting a one-count pair");
    for (unsigned j = m - 228; j < m - 215; ++j)
        put(j, p, 4);
    assert(ir_decode(&rx, words, m + 3, end, wire) == 1 && wire[0] == 0xfc &&
           "A change of baseline defeats the inference even at constant cadence");
}

// The first flash also tests what we can conclude from its depth.
// An unsplit depth of five still permits a 6-5-5-6 on the bit clock.
// With the same two lows off the clock the reader must stay quiet.
static void bright_split(void) {
    const unsigned m = IR_RING - 11, p = 381;
    Receiver rx = {.period = p, .gate.stride = 1};
    for (unsigned i = m - IR_HEAD; i < m + 100; ++i)
        put(i, p, 6);
    put(m, p, 1);
    put(m + 5, p, 5);
    put(m + 6, p, 5);
    put(m + 11, p, 2);
    assert(ir_decode(&rx, words, m + 3, m + 100, wire) == 1 && wire[0] == 0xfc &&
           "Keep a shallow split between two aligned flashes on a high plateau");
    put(m + 5, p, 6);
    put(m + 6, p, 6);
    put(m + 8, p, 5);
    put(m + 9, p, 5);
    assert(ir_decode(&rx, words, m + 3, m + 100, wire) == 1 && wire[0] == 0xfd &&
           "Reject the same shallow pair halfway between slots");
}

// Bright pulses normally give two counts of local contrast. As the
// read head advances twice, even a strong split can leave six threes.
// In a fixed phase of the peripheral bus, only actual movements take
// the period off its three-cycle grid.
static void advancing_split(void) {
    const unsigned m = IR_RING - 17, p = 222;
    Receiver rx = {.period = p, .gate.stride = 1};
    for (unsigned i = m - IR_HEAD; i < m + 155; ++i)
        put(i, p, i < m + 20 ? 4 : 5);
    put(m, p, 0);
    put(m + 1, p, 1);
    for (int i = 14; i < 20; ++i) put(m + i, p, 3);
    assert(ir_decode(&rx, words, m + 3, m + 155, wire) == 1 && wire[0] == 0xff &&
           "Without a measured advance allow one count of drift on each side");
    unsigned t = p * (m + 17);
    for (int i = 18; i < 155; ++i) {
        unsigned j = (m + i) % IR_RING;
        t += i < 20 ? 221 : 219;
        words[j] = (words[j] & 0xf000) | (t & IR_STAMP);
    }
    assert(ir_decode(&rx, words, m + 3, m + 155, wire) == 1 && wire[0] == 0xfd &&
           "Count a late recovery after two observed one-read advances");
}

// Earlier flashes saturate two banks. A change of light later in the
// message lifts both halves of a split start above zero. Each side
// rounds separately, even when they collect the same charge.
static void split_after_saturation(void) {
    const unsigned m = IR_RING - 3, p = 297;
    Receiver rx = {.period = p};
    for (unsigned i = m - IR_HEAD; i < m + 250; ++i)
        put(i, p, i < m + 100 ? 5 : 6);
    put(m, p, 0);
    put(m + 1, p, 0);
    put(m + 70, p, 0);
    put(m + 71, p, 0);
    put(m + 147, p, 0);
    for (unsigned a = 1; a <= 3; ++a)
        for (unsigned b = 1; a + b <= 4; ++b) {
            put(m + 140, p, a);
            put(m + 141, p, b);
            assert(ir_decode(&rx, words, m + 73, m + 250, wire) == 3 &&
                   wire[0] == 0xff && wire[1] == 0xff && wire[2] == 0xfe &&
                   "Keep both halves of a deep split after saturation even when counts differ");
        }
}

// A whole train can saturate at one baseline, then lose a full count
// of depth as the background changes. Distinguish an isolated electrical
// dip from a flash that also moved a neighboring measurement.
static void lifted_flash(void) {
    const unsigned m = IR_RING - 141, p = 297;
    Receiver rx = {.period = p};
    for (unsigned level = 5; level <= 6; ++level) {
        for (unsigned i = m - IR_HEAD; i < m + 230; ++i)
            put(i, p, i < m + 100 ? 4 : level);
        for (unsigned j = m; j <= m + 70; j += 70) {
            put(j, p, 0);
            put(j + 1, p, 0);
        }
        unsigned start = m + 140;
        put(start, p, 0);
        put(start + 7, p, 1);
        assert(ir_decode(&rx, words, m + 73, m + 230, wire) == 3 && wire[2] == 0xff &&
               "Keep rejecting an isolated excursion under repeated saturation");
        for (int direction = -1; direction <= 1; direction += 2) {
            put(start + 7 + direction, p, 4);
            assert(ir_decode(&rx, words, m + 73, m + 230, wire) == 3 && wire[2] == 0xfe &&
                   "Use both sides of a split flash after the background shifts");
            put(start + 7 + direction, p, level);
        }
    }
}

static void isolated_start(void) {
    const unsigned m = IR_RING - 1, p = 297;
    Receiver rx = {.period = p};
    for (unsigned i = m - IR_HEAD - 70; i < m + 240; ++i)
        put(i, p, 4);
    put(m - 70, p, 2);
    put(m, p, 3);
    put(m + 1, p, 3);
    put(m + 70, p, 2);
    put(m + 150, p, 3);
    put(m + 153, p, 3);
    assert(ir_decode(&rx, words, m - 67, m + 240, wire) == 3 &&
           wire[0] == 0xff && wire[1] == 0xff && wire[2] == 0xff &&
           "Use starts ten slots away to recognize a split start surrounded by darkness");
}

static void confirmation(void) {
    const unsigned m = IR_RING - 4, p = 297;
    Receiver rx = {.period = p};
    for (unsigned j = m - IR_HEAD; j < m + 240; ++j)
        put(j, p, 5);
    put(m - 2, p, 7); // a last landing correction
    put(m, p, 0);
    put(m + 70, p, 0);
    assert(ir_decode(&rx, words, m + 73, m + 240, wire) == 2 &&
           wire[0] == 0xff && wire[1] == 0xff &&
           "Retain the first start when the next character confirms it");

    put(m + 1, p, 0);
    put(m + 7, p, 0);
    put(m + 8, p, 0);
    put(m + 18, p, 1); // one isolated excursion between bit positions
    assert(ir_decode(&rx, words, m + 10, m + 240, wire) == 2 &&
           wire[0] == 0xfe && wire[1] == 0xff &&
           "Use the observed depth to reject an isolated shallower excursion");

    put(m + 18, p, 5);
    put(m + 14, p, 1);
    put(m + 15, p, 1);
    assert(ir_decode(&rx, words, m + 10, m + 240, wire) == 2 &&
           wire[0] == 0xfc && wire[1] == 0xff &&
           "Keep the shallower split when depth changes during a message");
}

int main(void) {
    following_quiet();
    correction();
    early_jitter();
    closing_quiet();
    bright_split();
    advancing_split();
    split_after_saturation();
    lifted_flash();
    isolated_start();
    confirmation();
    moving_reference();
    split_flash();
    drift();
    shoulders();
    for (int i = 0; i < 256; ++i)
        decode(303, 115200, 12 * IR_RING - 100 + i, 1);
    for (unsigned period = IR_PERIOD_MIN; period <= IR_PERIOD_MAX; period += 3) {
        decode(period, 113250, 2 * IR_RING - 4, 136);
        decode(period, 117150, 4 * IR_RING + 15, 136);
    }
    arrival();
    settled();
    quiet_between();
    adjacent();
    depth();
    shallow();
    prefix();
    separated();
    puts("Read all bytes, drift, shallow contrasts, ring wrap and timing errors");
}
