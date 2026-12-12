// Fixed-grid observability test. The observer compares pairs of full
// readings. No predicted command or source phase enters a receiver.
#include "peer.h"
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { PHASES = 16, CASES = 256 * PHASES, SAMPLES = 160 };
typedef struct {
    uint16_t code[SAMPLES];
    unsigned byte, phase;
} History;

static int compare(const void *x, const void *y) {
    const History *a = x, *b = y;
    return memcmp(a->code, b->code, sizeof(a->code));
}

// Choose a reproducible witness even when the platform sort is unstable.
static int order(const void *x, const void *y) {
    const History *a = x, *b = y;
    int c = compare(x, y);
    if (c)
        return c;
    if (a->byte != b->byte)
        return (int)a->byte - (int)b->byte;
    return (int)a->phase - (int)b->phase;
}

// Count histories that another byte can produce at any sampled phase.
// A second placement of the same byte does not constitute a collision.
static unsigned unique(History *table) {
    unsigned kept = 0;
    qsort(table, CASES, sizeof(*table), order);
    for (unsigned i = 0; i < CASES;) {
        unsigned j = i + 1;
        bool ok = true;
        while (j < CASES && !compare(table + i, table + j)) {
            ok &= table[i].byte == table[j].byte;
            j++;
        }
        if (ok)
            kept += j - i;
        i = j;
    }
    return kept;
}

// If max |x_i-y_i| <= 2, errors of one code on each history can
// produce exactly the same vector. Test every competing wire byte.
static unsigned separated(const History *table) {
    unsigned kept = 0;
    for (unsigned i = 0; i < CASES; i++) {
        const History *a = table + i;
        bool distinct = true;
        for (unsigned j = 0; j < CASES && distinct; j++) {
            const History *b = table + j;
            if (b->byte == a->byte)
                continue;
            distinct = false;
            for (unsigned k = 0; k < SAMPLES; k++) {
                if (abs((int)a->code[k] - (int)b->code[k]) > 2) {
                    distinct = true;
                    break;
                }
            }
        }
        kept += distinct;
    }
    return kept;
}

static void record(Capture *c, SamplingTrial b, Instrument kind, double cm, double at,
                   uint8_t byte) {
    Light l = {0};
    transmit(&l, (Path){cm, 1}, koi6002ae.tx, at, &byte, 1);
    acquire(c, &l, b, kind, FIXED, 194);
    assert(c->count <= SAMPLES && "Extend storage through the last possible stop");
}

// With ideal recharge and no tail, light outside this gate cannot affect
// its code. At most two adjacent data slots overlap. Four alternating
// patterns cover every combination, including a pulse across a reset.
static unsigned histories(History *table, SamplingTrial b, Instrument kind, double cm) {
    const Emitter tx = koi6002ae.tx;
    const double bit = 1e6 / tx.baud, width = tx.width + .5 * (tx.rise + tx.fall);
    const double period = kind == VOLTAGE ? b.conversion : b.window + b.reset;
    assert(isinf(b.board.drive_conductance) && !b.board.physics.step && b.window + width < 2 * bit);
    unsigned count = 0;
    for (unsigned phase = 0; phase < PHASES; phase++) {
        const double start = 76 + period * phase / PHASES;
        Capture samples[4];
        for (unsigned i = 0; i < 4; i++) {
            record(samples + i, b, kind, cm, start, i * 0x55);
            if (!count)
                count = samples[i].count;
            assert(count == samples[i].count);
        }
        for (unsigned k = 0; k < count; k++) {
            const double from = samples[0].gates[k].release;
            unsigned mask = 0;
            for (unsigned j = 0; j < 8; j++) {
                double onset = start + (j + 1) * bit;
                if (onset + width >= from && onset <= from + b.window)
                    mask |= 1u << j;
            }
            for (unsigned byte = 0; byte < 256; byte++) {
                unsigned index = !!(byte & mask & 0x55) + 2 * !!(byte & mask & 0xaa);
                Gate g = samples[index].gates[k];
                assert(!g.missing && g.code >= 0 && g.code <= UINT16_MAX);
                History *h = table + byte * PHASES + phase;
                h->byte = byte;
                h->phase = phase;
                h->code[k] = g.code;
            }
        }
        // Check a different byte at every phase, or all for a slow audit.
        unsigned one = (phase * 37 + 3) % 256;
        for (unsigned i = 0; i < 256; i++) {
            if (i != one && !getenv("G5_VERIFY_ALL"))
                continue;
            Capture direct;
            record(&direct, b, kind, cm, start, i);
            for (unsigned k = 0; k < count; k++)
                assert(direct.gates[k].code == table[i * PHASES + phase].code[k] &&
                       "Recheck the two-slot overlap and ideal recharge assumptions");
        }
    }
    return count;
}

static void examine(const char *name, Instrument kind, double window, double cm) {
    SamplingTrial b = ideal;
    b.window = window;
    if (kind == VOLTAGE)
        b.conversion = fmax(b.conversion, window + b.reset);
    History *table = calloc(CASES, sizeof(*table));
    assert(table);
    unsigned count = histories(table, b, kind, cm);
    unsigned raw = unique(table), strong = separated(table);
    assert(strong <= raw);
    if (raw < CASES) {
        for (unsigned k = 1; k < CASES; k++)
            if (!compare(table + k, table + k - 1) && table[k].byte != table[k - 1].byte) {
                printf("  alias %02x@%02u/%02x@%02u  ", table[k - 1].byte, table[k - 1].phase,
                       table[k].byte, table[k].phase);
                break;
            }
    } else
        printf("                     ");
    for (unsigned i = 0; i < CASES; i++) {
        uint16_t dark = table[i].code[0];
        for (unsigned j = 0; j < count; j++)
            table[i].code[j] = table[i].code[j] < dark;
    }
    unsigned binary = unique(table);
    assert(binary <= raw && "Reducing a code cannot separate identical inputs");
    if (kind == LEVEL || kind == BALANCED)
        assert(binary == raw && "Check the one-bit controls");
    if (kind == VOLTAGE && window > 9)
        assert(raw > binary && strong > 0 &&
               "Keep the multilevel voltage evidence before thresholding");
    if (kind == BALANCED)
        assert(raw == CASES && "Check phase and recharge before attributing ambiguity to the node");
    printf("%-14s %2.0f cm %4u %4u %2u\n", name, cm, binary, raw, strong);
    free(table);
}

void margins(void) {
    puts("Wire histories unique /4096 (binary, full); all >2 codes apart /4096");
    for (unsigned cm = 5; cm <= 10; cm += 5) {
        examine("level", LEVEL, 3.75, cm);
        examine("edge", EDGE, 3.75, cm);
        examine("sweep", SWEEP, 3.75, cm);
        examine("sweep fast", SWEEP, 1., cm);
        examine("balanced", BALANCED, 2.5, cm);
        examine("voltage", VOLTAGE, 3.75, cm);
        examine("voltage long", VOLTAGE, 9.75, cm);
        examine("voltage 12 us", VOLTAGE, 11.75, cm);
    }
}
