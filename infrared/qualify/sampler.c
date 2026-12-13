// Expand one pass through main/infrared/measure.S without running the core.
// Use this for phase and cost sweeps. sim/run executes the assembled loop.
#include "sampler.h"
#include <limits.h>
#include <string.h>

static uint64_t write_pin(Sampler *s, unsigned load) {
    uint64_t edge = s->tick + s->price.write;
    if (s->price.bus != IMMEDIATE)
        edge += (3 - edge % 3) % 3;
    s->step(s->pin, edge, load);
    s->tick = s->price.bus == SYNCHRONOUS ? edge : s->tick + s->price.write;
    return edge;
}

static uint16_t measure(Sampler *s, Exposure e) {
    unsigned c = s->price.issue;
    write_pin(s, 4);
    s->tick += 18 * c;
    write_pin(s, e.start | 4);
    s->tick += 3 * c;
    write_pin(s, e.start);
    s->tick += (2 + e.before) * c;
    write_pin(s, e.middle);
    s->tick += (34 + e.during) * c;
    write_pin(s, e.finish);
    s->tick += (3 + e.after) * c + s->price.branch;
    unsigned high = 0;
    uint64_t start = s->tick;
    for (unsigned i = 0; i < IR_READS; ++i) {
        high += s->step(s->pin, s->tick, e.finish);
        s->tick += c;
    }
    return (high << 12) | (start & IR_STAMP);
}

void ask(void *ctx, Exposure e, uint16_t words[IR_CAL]) {
    Sampler *s = ctx;
    ++s->calls;
    for (unsigned i = 0; i < IR_CAL; ++i)
        words[i] = measure(s, e);
}

// The decision to stop depends only on counts and the core clock. A pulse
// sent while the receiver wasn't listening can change the next initial state.
int listen_radio(Sampler *s, Receiver *r, unsigned wait_us, uint8_t wire[PW_IR_CAPACITY]) {
    unsigned first = INT_MAX, i = 0;
    uint64_t deadline = s->tick + 240ull * wait_us;
    for (;;) {
        unsigned word = measure(s, r->gate);
        s->ring[i & (IR_RING - 1)] = word;
        if (i >= 3 && (s->ring[(i - 3) & (IR_RING - 1)] >> 12) > (word >> 12) + r->spread) {
            if (first == INT_MAX)
                first = i;
            deadline = s->tick + IR_GAP;
        }
        if (i++ - first == IR_RING - IR_HEAD || s->tick >= deadline)
            break;
    }
    s->trigger = first;
    s->words = i;
    return ir_decode(r, s->ring, first, i, wire);
}
