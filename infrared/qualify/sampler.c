// Expand one pass through main/infrared/measure.S without running the core.
// Use this for phase and cost sweeps. sim/run executes the assembled loop.
#include "sampler.h"
#include <limits.h>

const Price price[TIMINGS] = {
    [APB] = {1, 9, 3, SYNCHRONOUS},       [FAST] = {1, 1, 1, IMMEDIATE},
    [SLOW] = {2, 2, 2, IMMEDIATE},        [LONG_BUS] = {1, 12, 3, SYNCHRONOUS},
    [BUSY] = {2, 12, 4, SYNCHRONOUS},     [EARLY_STORE] = {1, 9, 3, POSTED},
    [SHORT_BUS] = {1, 6, 3, SYNCHRONOUS},
};
const char *const timing[TIMINGS] = {"apb", "ideal", "double", "long", "busy", "posted", "short"};

static void write_pin(Sampler *s, unsigned load) {
    uint64_t edge = s->tick + s->price.write;
    if (s->price.bus != IMMEDIATE)
        edge += (3 - edge % 3) % 3;
    s->step(s->pin, edge, load);
    s->tick = s->price.bus == SYNCHRONOUS ? edge : s->tick + s->price.write;
    s->pin_load = load;
}

// Through the start of the integration interval. On entry there's a
// dummy predecessor instead of the 16 instructions that pack the reads.
static void charge_pin(Sampler *s, Exposure e, bool entry) {
    unsigned c = s->price.issue;
    write_pin(s, 4 | s->pin_load);
    s->tick += (entry ? 2 * c + s->price.branch : 18 * c);
    // Read back the enable register. The result cannot arrive on the CPU
    // before crossing the APB bridge, including after a posted store.
    s->tick += s->price.write;
    if (s->price.bus != IMMEDIATE)
        s->tick += (3 - s->tick % 3) % 3;
    write_pin(s, e.start | 4);
    s->tick += 3 * c;
    write_pin(s, e.start);
    s->tick += (2 + e.before) * c;
    write_pin(s, e.middle);
}

static uint16_t measure(Sampler *s, Exposure e, bool entry) {
    unsigned c = s->price.issue;
    charge_pin(s, e, entry);
    s->tick += (52 + e.during) * c;
    write_pin(s, e.finish);
    s->tick += (3 + e.after) * c + s->price.branch;
    unsigned high = 0;
    for (unsigned i = 0; i < IR_READS; ++i) {
        high += s->step(s->pin, s->tick, e.finish);
        s->tick += i + 1 < IR_READS ? e.stride * c : c;
    }
    // RSR.CCOUNT executes after the last aperture, recharge store and
    // reduction. The low bits alone are stored in each word.
    return (high << 12) | ((s->tick + s->price.write + 15 * c) & IR_STAMP);
}

void ask(void *ctx, Exposure e, uint16_t words[IR_CAL]) {
    Sampler *s = ctx;
    ++s->calls;
    for (unsigned i = 0; i < IR_CAL; ++i)
        words[i] = measure(s, e, !i);
    charge_pin(s, e, false);
    s->tick += 48 * s->price.issue;
}

// The decision to stop depends only on counts and the core clock. A pulse
// sent while the receiver wasn't listening can change the next initial state.
int listen_radio(Sampler *s, const Receiver *r, unsigned wait_us, uint8_t wire[PW_IR_CAPACITY]) {
    unsigned first = INT_MAX, i = 0;
    uint64_t deadline = s->tick + 240ull * wait_us;
    Exposure gate = r->gate;
    int direction = ir_direction(gate);
    int limit = gate.after + IR_RETARD;
    int floor = gate.after > IR_ADVANCE ? gate.after - IR_ADVANCE : 1;
    unsigned history = 0xffff;
    for (;;) {
        unsigned word = measure(s, gate, !i);
        unsigned q = word >> 12;
        history = ((history << 4) | q) & 0xffff;
        if (i >= 3 && !(history & IR_EARLY))
            gate.after -= direction;
        if (i >= 3 && q >= 7)
            gate.after += direction;
        if (gate.after > limit)
            gate.after = limit;
        if (gate.after < floor)
            gate.after = floor;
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
    charge_pin(s, gate, false);
    s->tick += 46 * s->price.issue;
    s->trigger = first;
    s->words = i;
    return ir_decode(r, s->ring, first, i, wire);
}
