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
    } else {
        s->step(s->pin, edge, load);
    }
    if (s->price.bus == SYNCHRONOUS)
        s->tick = edge;
    s->pin_load = load;
}

// Through the start of integration. After the recharge store the core
// folds eight GPIO reads and timestamps the result. The entry jump skips
// these sixteen instructions. The initial GPIO_OUT store keeps G5 high.
static void charge_pin(Sampler *s, Program *p, Exposure e, bool entry) {
    unsigned c = s->price.issue;
    if (entry)
        s->tick += 10 * c + s->price.write;
    write_pin(s, p, 0, 4 | s->pin_load);
    s->tick += entry ? s->price.branch : 16 * c;
    s->tick += s->price.write; // GPIO_ENABLE read
    if (s->price.bus == SYNCHRONOUS || s->price.bus == POSTED)
        s->tick = bus_edge(s, s->tick);
    s->tick += 2 * c;
    // Independent derivation of the alignment delay. Each additional
    // NOP advances by c modulo three. Here c is its own inverse.
    unsigned pad = 1 + (3 - c * (s->tick % 3) % 3) % 3;
    s->tick += (7 + pad) * c + s->price.loop;
    write_pin(s, p, 1, e.start | 4);
    s->tick += 3 * c;
    write_pin(s, p, 2, e.start);
    s->tick += (1 + e.before) * c + s->price.loop;
    write_pin(s, p, 3, e.middle);
}

static uint16_t measure(Sampler *s, Exposure e, bool entry) {
    unsigned c = s->price.issue;
    Program block, *p = &block;
    charge_pin(s, p, e, entry);
    s->tick += (52 + e.during) * c + s->price.loop + s->price.branch;
    write_pin(s, p, 4, e.finish);
    s->tick += (1 + e.after) * c + s->price.loop;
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
    return (high << 12) | ((stamp + 15 * c) & IR_STAMP);
}

void ask(void *ctx, Exposure e, uint16_t words[IR_CAL]) {
    Sampler *s = ctx;
    ++s->calls;
    for (unsigned i = 0; i < IR_CAL; ++i)
        words[i] = measure(s, e, !i);
    charge_pin(s, NULL, e, false);
    s->tick += 48 * s->price.issue;
}

// The decision to stop depends only on counts and the core clock. A pulse
// sent while the receiver wasn't listening can change the next initial state.
int listen_radio(Sampler *s, const Receiver *r, unsigned wait_us, uint8_t wire[PW_IR_CAPACITY]) {
    unsigned first = INT_MAX, i = 0;
    uint64_t deadline = s->tick + 240ull * wait_us;
    Exposure gate = r->gate;
    int direction = ir_direction(gate);
    unsigned history = 0xffff;
    for (;;) {
        unsigned word = measure(s, gate, !i);
        unsigned q = word >> 12;
        history = ((history << 4) | q) & 0xffff;
        if (i >= 3 && !(history & IR_EARLY))
            gate.after -= direction;
        if (i >= 3 && q >= 7)
            gate.after += direction;
        if (gate.after > r->max_after)
            gate.after = r->max_after;
        if (gate.after < r->min_after)
            gate.after = r->min_after;
        s->ring[i & (IR_RING - 1)] = word;
        unsigned valley = (s->ring[(i - 3) & (IR_RING - 1)] >> 12) + IR_TRIGGER;
        if (i >= 6 && q >= valley && (s->ring[(i - 6) & (IR_RING - 1)] >> 12) >= valley) {
            if (first == INT_MAX)
                first = i;
            deadline = s->tick + IR_GAP;
        }
        if (i++ - first == IR_RING - IR_HEAD || s->tick >= deadline)
            break;
    }
    charge_pin(s, NULL, gate, false);
    s->tick += 46 * s->price.issue;
    s->trigger = first;
    s->words = i;
    return ir_decode(r, s->ring, first, i, wire);
}
