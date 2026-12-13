#include "draw.h"
#include "receiver.h"
#include <assert.h>
#include <string.h>

Timing schedule_for(const char *name) {
    Timing c = APB;
    while (c < TIMINGS && strcmp(name, timing[c]))
        c++;
    assert(c < TIMINGS && "Select a timing from qualify/sampler.c");
    return c;
}

// Random access to the same draw even when the run is subdivided. Mix
// the high dimensions separately. A radical inverse with a large prime
// can otherwise turn all the knobs together for a hundred trials.
static uint32_t mix(unsigned id, Coordinate column) {
    uint32_t x = id + 0x9e3779b9u * column;
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    return x;
}

double draw_unit(unsigned id, Coordinate column) {
    return mix(id, column) / 4294967296.;
}

// A Halton sequence. Reuse each dimension for the same physical
// parameter. Consecutive indices cover the range on every axis.
double radical(unsigned n, unsigned p) {
    double result = 0, scale = 1.;
    while (n) {
        scale /= p;
        result += (n % p) * scale;
        n /= p;
    }
    return result;
}

Board assembly(unsigned i) {
    Board b = specimen(0);
    b.diode.fixed_pf = 2 + 4 * radical(i, 2);
    b.pull_kohm = 32 + 26 * radical(i, 3);
    b.pull_up_kohm = 32 + 26 * radical(i, 5);
    b.threshold = 1.15 + .74 * radical(i, 7);
    b.physics.hysteresis = .2;
    b.diode.sensitivity = .03 + .03 * radical(i, 11);
    return b;
}

// The lowest digits of an assembly number choose its capacitance
// and pull-down. Keep role, start order and the second device off
// those digits. The two players still share one physical room.
unsigned partner_index(unsigned i) {
    unsigned other = mix(i, DRAW_PARTNER);
    return other == i ? other ^ 1u : other;
}

bool right_first(unsigned i) { return draw_unit(i, DRAW_ROLE) < .5; }

unsigned field_job(unsigned i) { return (unsigned)(draw_unit(i, DRAW_ROLE) * 3); }

void check_draws(void) {
    unsigned pairings = 0, jobs = 0;
    for (unsigned i = 1; i <= 256; ++i) {
        Board a = assembly(i), b = assembly(partner_index(i));
        unsigned pair = 2 * (a.diode.fixed_pf >= 4) + (b.diode.fixed_pf >= 4);
        pairings |= 1u << (2 * pair + right_first(i));
        unsigned third = (unsigned)((a.pull_kohm - 32) * 3 / 26);
        jobs |= 1u << (3 * third + field_job(i));
    }
    assert(pairings == 0xff &&
           "Exercise all four capacitance pairings in both start orders");
    assert(jobs == 0x1ff && "Exercise every role in every third of the pull-down range");
}
