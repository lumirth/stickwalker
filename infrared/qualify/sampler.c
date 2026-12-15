// Expand one pass through main/infrared/measure.S without running the core.
// Use this for phase and cost sweeps. sim/run executes the assembled loop.
#include "sampler.h"
#include <limits.h>

_Static_assert(IR_READS == PIN_READS, "Update the GPIO program for the new read count");

const Price price[TIMINGS] = {
    [APB] = {1, 9, 3, 5, SYNCHRONOUS},       [FAST] = {1, 1, 1, 1, IMMEDIATE},
    [SLOW] = {2, 2, 2, 2, IMMEDIATE},        [LONG_BUS] = {1, 12, 3, 5, SYNCHRONOUS},
    [BUSY] = {2, 12, 3, 5, SYNCHRONOUS},     [EARLY_STORE] = {1, 9, 3, 5, POSTED},
    [SHORT_BUS] = {1, 6, 3, 5, SYNCHRONOUS}, [GRID] = {1, 9, 3, 5, INDEPENDENT},
    [HEAVY] = {2, 9, 3, 5, INDEPENDENT},
};
const char *const timing[TIMINGS] = {"apb",    "ideal", "double", "long", "busy",
                                     "posted", "short", "grid",   "heavy"};

static uint64_t bus_edge(const Sampler *s, uint64_t tick) {
    unsigned phase = (tick + 3 - s->phase) % 3;
    if (s->price.bus == IMMEDIATE)
        return tick;
    if (s->price.bus == INDEPENDENT)
        return tick - phase;
    return tick + (3 - phase) % 3;
}

static void write_pin(Sampler *s, Program *p, unsigned i, unsigned load) {
    s->tick += s->price.write;
    uint64_t edge = bus_edge(s, s->tick);
    if (p) {
        if (!i)
            p->start = edge;
        p->block.t[i] = edge - p->start;
        p->block.pin[i] = load;
    } else if (!s->sample || load != s->pin_load) {
        // The float prologue clears both pulls. When they're already
        // open the store still costs time but creates no electrical
        // edge. Let the next program account for the entire interval.
        s->step(s->pin, edge, load);
    }
    if (s->price.bus == SYNCHRONOUS)
        s->tick = edge;
    s->pin_load = load;
}

// The first RSR.CCOUNT follows the output latch store. Both the
// deadline and the time in each record use this origin.
static uint64_t start(Sampler *s, Exposure e) {
    unsigned c = s->price.issue;
    if (!e.before) {
        s->tick += 11 * c;
        write_pin(s, NULL, 0, s->pin_load & 4); // clear both pulls once
        s->tick += c;
    } else {
        s->tick += 9 * c;
    }
    s->tick += s->price.write;
    if (s->price.bus == SYNCHRONOUS)
        s->tick = bus_edge(s, s->tick);
    uint64_t origin = s->tick;
    s->tick += 3 * c;
    return origin;
}

// Through the start of integration. After the recharge store the core
// folds eight GPIO reads, timestamps the result and tests the interval
// since the previous dip. The entry jump skips these sixteen instructions.
static void charge_pin(Sampler *s, Program *p, Exposure e, bool entry) {
    unsigned c = s->price.issue;
    write_pin(s, p, 0, 4 | s->pin_load);
    s->tick += entry ? s->price.branch : 16 * c;
    s->tick += s->price.write; // GPIO_ENABLE read
    if (s->price.bus == SYNCHRONOUS || s->price.bus == POSTED)
        s->tick = bus_edge(s, s->tick);
    s->tick += 2 * c; // epoch and rotation
    // Independent derivation of the alignment delay. Each additional
    // NOP advances by c modulo three. Here c is its own inverse.
    unsigned pad = 1 + (3 - c * (s->tick % 3) % 3) % 3;
    if (!e.before) {
        s->tick += (5 + pad) * c + s->price.loop;
        write_pin(s, p, 2, OPEN);
        if (p) {
            // The open program has just two edges. Express absent
            // writes as zero-length continuations at release.
            p->block.t[1] = p->block.t[3] = p->block.t[2];
            p->block.pin[1] = 4;
            p->block.pin[3] = p->block.pin[4] = OPEN;
            p->block.t[4] = p->block.t[2];
        }
        return;
    }
    s->tick += (7 + pad) * c + s->price.loop;
    write_pin(s, p, 1, e.start | 4);
    s->tick += 3 * c;
    write_pin(s, p, 2, e.start);
    s->tick += (1 + e.before) * c + s->price.loop;
    write_pin(s, p, 3, e.middle);
}

typedef struct {
    unsigned count, elapsed;
} Sample;

static uint16_t record(Sample bank) {
    return (bank.count << 12) | (bank.elapsed & IR_STAMP);
}

static Sample measure(Sampler *s, Exposure e, bool entry, uint64_t origin) {
    unsigned c = s->price.issue;
    Program block, *p = &block;
    charge_pin(s, p, e, entry);
    if (!e.before) {
        s->tick += (49 + e.after) * c + s->price.loop + s->price.branch;
    } else {
        s->tick += (52 + e.during) * c + s->price.loop + s->price.branch;
        write_pin(s, p, 4, e.finish);
        s->tick += (1 + e.after) * c + s->price.loop;
    }
    unsigned high = 0;
    p->block.t[PIN_WRITES] = s->tick - p->start;
    p->block.stride = e.stride * c;
    if (s->sample) {
        high = __builtin_popcount(s->sample(s->pin, p));
    } else {
        for (unsigned i = 0; i < PIN_WRITES; ++i)
            s->step(s->pin, p->start + p->block.t[i], p->block.pin[i]);
        for (unsigned i = 0; i < IR_READS; ++i)
            high += s->step(s->pin, s->tick + i * p->block.stride, e.finish);
    }
    s->tick = last_read(p) + c;
    // RSR.CCOUNT executes after the last aperture, recharge store and
    // reduction. The low bits alone are stored in each word.
    uint64_t stamp = s->tick + s->price.write;
    if (s->price.bus == SYNCHRONOUS)
        stamp = bus_edge(s, stamp);
    return (Sample){high, stamp + 8 * c - origin};
}

void ask(void *ctx, Exposure e, uint16_t words[IR_CAL]) {
    Sampler *s = ctx;
    ++s->calls;
    uint64_t origin = start(s, e);
    for (unsigned i = 0; i < IR_CAL; ++i)
        words[i] = record(measure(s, e, !i, origin));
    charge_pin(s, NULL, e, false);
    s->tick += 49 * s->price.issue + 2 * s->price.branch; // count exit and RETW
}

// The decision to stop depends only on counts and the core clock. A pulse
// sent while the receiver wasn't listening can change the next initial state.
int listen_radio(Sampler *s, const Receiver *r, unsigned wait_us, uint8_t wire[PW_IR_CAPACITY]) {
    unsigned first = INT_MAX, i = 0;
    unsigned previous_dip = -65536u;
    unsigned deadline = 240 * wait_us;
    Exposure gate = r->gate;
    uint64_t origin = start(s, gate);
    int direction = ir_direction(gate);
    unsigned history = 0xffff;
    for (;;) {
        Sample bank = measure(s, gate, !i, origin);
        unsigned q = bank.count;
        history = ((history << 4) | q) & 0xffff;
        if (i >= 3 && !(history & IR_EARLY))
            gate.after -= direction;
        if (i >= 3 && q >= 7)
            gate.after += direction;
        if (gate.after > r->max_after)
            gate.after = r->max_after;
        if (gate.after < r->min_after)
            gate.after = r->min_after;
        s->ring[i & (IR_RING - 1)] = record(bank);
        unsigned valley = (s->ring[(i - 3) & (IR_RING - 1)] >> 12) + IR_TRIGGER;
        if (i >= 6 && q >= valley && (s->ring[(i - 6) & (IR_RING - 1)] >> 12) >= valley) {
            unsigned separation = bank.elapsed - previous_dip;
            previous_dip = bank.elapsed;
            if (separation >= IR_DIP_MIN && separation <= IR_DIP_MAX) {
                if (first == INT_MAX)
                    first = i;
                deadline = bank.elapsed + IR_GAP;
            }
        }
        if (i++ - first == IR_RING - IR_HEAD || bank.elapsed >= deadline)
            break;
    }
    charge_pin(s, NULL, gate, false);
    // The storage limit branches one instruction before the deadline.
    bool full = i - 1 - first == IR_RING - IR_HEAD;
    s->tick += (47 - full) * s->price.issue + 2 * s->price.branch;
    s->trigger = first;
    s->words = i;
    return ir_decode(r, s->ring, first, i, wire);
}
