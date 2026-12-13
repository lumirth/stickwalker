// A calculation independent of the voltage solver used on the compiled
// firmware. Compute the two crossings by integrating C(V) / I(V) over
// voltage. This study asks how similar neighboring header contacts need
// to be. No signal, transmitter or protocol is involved.
#include "../../main/infrared/diode.h"
#include "draw.h"
#include "receiver.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static double offset(unsigned i, unsigned dim) {
    return 2 * draw_unit(i, (Coordinate)(300 + dim)) - 1;
}

typedef struct {
    unsigned step;
    double delay;
} Clock;

// Release to first read is shared. Move each crossing independently
// within an APB tick. The compiled loop times itself over 64 readings.
static unsigned observed(Clock c, double us, double jitter) {
    double count = ceil((240 * us - c.delay + 1.5 * jitter) / c.step);
    return (unsigned)fmax(0, fmin(64, count)) * c.step;
}

// The weak pull has settled before reversing it. Its upper equilibrium
// under photocurrent D is Vdd - R_up D. The open test starts there too.
static Swing swing_at(Board b, Clock c, unsigned pin, double dc, uint8_t *bias) {
    const double low = b.threshold, high = low + b.physics.hysteresis;
    double rail = b.diode.supply;
    double top = fmin(rail, rail - b.pull_up_kohm * dc / 1000);
    double bottom = fmax(0, -b.pull_kohm * dc / 1000);
    if (top <= high) {
        *bias = DIODE_ACTIVE;
        return (Swing){0, 64 * c.step};
    }
    // Uniform midpoints in log(distance to the upper equilibrium)
    // resolve the last part of a rise even when the pull nearly stalls.
    double asymptote = rail - b.pull_up_kohm * dc / 1000;
    double span = log((asymptote - bottom) / (asymptote - high));
    double rise = 0, fall = 0, stored = 0;
    enum { N = 16 };
    for (int j = 0; j < N; j++) {
        double x = (j + .5) / N;
        double up = asymptote - (asymptote - bottom) * exp(-span * x);
        rise += capacitance(b, up);
        double v = low + (top - low) * x;
        double sink = 1000 * v / b.pull_kohm;
        if (b.physics.nonlinear_pull)
            sink *= 4.95 / (3.3 + v);
        double pf = capacitance(b, v);
        fall += pf / (sink + dc);
        stored += pf;
    }
    *bias = stored * (top - low) / N <= 12 * dc ? DIODE_DISCHARGED : DIODE_HELD;
    return (Swing){observed(c, (top - low) * fall / N, offset(pin, 0)),
                   observed(c, span * b.pull_up_kohm * rise / (1000 * N), offset(pin, 1))};
}

static Board neighbor(Board b, unsigned pin, double spread) {
    b.diode.fixed_pf = fmax(1.8, b.diode.fixed_pf + spread * .375 * offset(pin, 2));
    b.pull_kohm *= 1 + spread * .05 * offset(pin, 3);
    b.pull_up_kohm *= 1 + spread * .05 * offset(pin, 4);
    b.threshold += spread * .035 * offset(pin, 5);
    b.physics.hysteresis += spread * .025 * offset(pin, 6);
    b.diode.junction_scale = 0;
    return b;
}

void sockets(unsigned first, unsigned count) {
    static const double ua[] = {0, .75, 3, 12, 22, 30, 45};
    for (unsigned spread = 1; spread <= 3; spread++) {
        unsigned empty = 0, alarm = 0, timing_only = 0, installed = 0;
        int longest = -1000, shortest = 1000;
        for (unsigned i = first; i < first + count; i++) {
            Board b = assembly(i);
            b.diode.supply = 3.1 + .4 * draw_unit(i, DRAW_SUPPLY);
            b.threshold *= b.diode.supply / 3.3;
            b.physics.hysteresis = .08 + .26 * draw_unit(i, DRAW_HYSTERESIS);
            b.physics.figure5 = true;
            b.physics.smooth_cap = draw_unit(i, DRAW_CAP_SHAPE) < .5;
            b.physics.nonlinear_pull = draw_unit(i, DRAW_PULL_SHAPE) < .5;
            unsigned a = 3 * i, mid = a + 1, z = a + 2;
            Board left = neighbor(b, a, spread), right = neighbor(b, z, spread);
            for (unsigned step = 3; step <= 6; step += 3) {
                Clock clock = {step, 10 + 8 * offset(i, 8)};
                uint8_t unused;
                DiodeReading r = {0};
                r.g4 = swing_at(left, clock, a, .05 * offset(a, 7), &unused);
                r.g6 = swing_at(right, clock, z, .05 * offset(z, 7), &unused);
                int base = (swing(r.g4) + swing(r.g6)) / 2;
                Board tested = neighbor(b, mid, spread);
                double leakage = .05 * offset(mid, 7);
                r.g5 = swing_at(tested, clock, mid, leakage, &r.bias);
                assert(r.bias == DIODE_HELD &&
                       "A bare contact must retain charge during the open test");
                int excess = (int)swing(r.g5) - base;
                if (excess > longest)
                    longest = excess;
                empty += diode_state(&r) == DIODE_MISSING;
                tested.diode.junction_scale = .85 + .30 * draw_unit(i, DRAW_CAP_SCALE);
                for (unsigned j = 0; j < sizeof(ua) / sizeof(*ua); j++) {
                    r.g5 = swing_at(tested, clock, mid, leakage + ua[j], &r.bias);
                    if (r.bias == DIODE_HELD) {
                        excess = (int)swing(r.g5) - base;
                        if (excess < shortest)
                            shortest = excess;
                    }
                    alarm += diode_state(&r) != DIODE_READY;
                    if (r.bias == DIODE_DISCHARGED)
                        r.bias = DIODE_HELD;
                    timing_only += diode_state(&r) != DIODE_READY;
                    installed++;
                }
            }
        }
        printf("±%.3f pF, ±%u%% pulls, ±%u mV trip: empty %u/%u, false alerts %u/%u "
               "(%u without floating), excess ticks empty ≤%d seated ≥%d when held\n",
               spread * .375, spread * 5, spread * 35, empty, count * 2, alarm, installed,
               timing_only, longest, shortest);
        if (spread == 1) {
            assert(empty == count * 2 && "Show the missing diode across the matched contacts");
            assert(!alarm && "A seated diode must keep the margin clear in darkness and in light");
        }
    }
}
