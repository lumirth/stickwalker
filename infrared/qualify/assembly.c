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
