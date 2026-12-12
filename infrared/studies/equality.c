// Same digital decision under two exposures. No charge solver used here.
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

// Begin fully charged. Extend the exposure, then time the same weak
// pull every time. Keep identical steady light on during readout.
static bool low(Board b, unsigned ticks, unsigned pull, double pulse) {
    double end = ticks / 240., read = end + pull / 240.;
    const double bg = 12;
    Light l = {.count = 3,
               .spans = {{0, .1, bg, bg}, {.1, 1.8, bg + pulse, bg + pulse}, {1.8, read, bg, bg}}};
    ReferenceNode n = {.volts = b.diode.supply, .high = true};
    evolve(&n, b, &l, (Load){.background = b.background}, end);
    evolve(&n, b, &l, (Load){b.background, 0, 1000 / b.pull_kohm, 0}, read);
    return !n.high;
}

static unsigned transition(Board b, unsigned pull, double pulse) {
    unsigned lo = 480, hi = 1680;
    assert(!low(b, lo, pull, pulse) && low(b, hi, pull, pulse));
    while (hi - lo > 1) {
        unsigned mid = (lo + hi) / 2;
        if (low(b, mid, pull, pulse))
            hi = mid;
        else
            lo = mid;
    }
    return hi;
}

static void reciprocity(Board b) {
    unsigned pull = 1;
    while (pull < 240 && !low(b, 1440, pull, 0))
        pull++;
    unsigned a = transition(b, pull, 0), c = transition(b, pull, 18);
    printf("dose match: pull %u, exposures %u/%u, excess %.4f us\n", pull, a, c, (a - c) / 240.);
    if (!b.background)
        assert(abs((int)a - (int)c - 612) <= 1 &&
               "Match optical dose with common bias dependence and no additive current");
}

// For an inverted open-drain experiment, grant instantaneous drive low
// and a perfect edge timer. Hold the level through the crossing.
static double rising(Board b, double power) {
    Light l = {.count = 1, .spans = {{0, 2, power, power}}};
    ReferenceNode n = {0};
    while (!n.high && n.time < 2)
        evolve(&n, b, &l, (Load){0, 3.3, 1000 / b.pull_kohm, 0}, n.time + .00025);
    return n.high ? n.time : INFINITY;
}

void equality(void) {
    Board b = ideal.board;
    b.physics = (Physics){.step = .001, .figure5 = true};
    double base = rising(b, 0);
    for (double power = 9; power <= 576; power *= 2) {
        double dt = rising(b, power) - base;
        printf("rise %3.0f: %7.2f ns later, %.1f%% of timer phases distinguish from dark\n", power,
               dt * 1000, 100 * fmin(1, dt / .0125));
    }
    reciprocity(b);
    b.physics.nonlinear_pull = b.physics.bias_gain = b.physics.smooth_cap = true;
    b.pull_kohm = 37;
    b.threshold = 1.4;
    b.diode.fixed_pf = 4;
    reciprocity(b);
    b.background = .3;
    reciprocity(b);
}
