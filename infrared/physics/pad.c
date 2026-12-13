#include "pad.h"
#include <assert.h>
#include <math.h>

static double displacement(Disturbance *d) {
    if (d->trip_mv == 0)
        return 0;
    assert(d->seed && "Choose a nonzero switching noise seed");
    d->seed ^= d->seed << 13;
    d->seed ^= d->seed >> 17;
    d->seed ^= d->seed << 5;
    return .001 * d->trip_mv * (d->seed / 2147483648. - 1.);
}

bool pad_load_at(Pad *p, unsigned load) {
    if (load & 4) {
        if (!(p->load & 4))
            p->offset = displacement(&p->environment);
    } else if ((p->load & 4) && p->environment.release_fc) {
        // First order in the small switching charge at the rail.
        double c = p->model == LUMPED ? p->board.diode.fixed_pf + 5
                                      : capacitance(p->board, p->state.volts);
        p->state.volts -= .001 * p->environment.release_fc / c;
    }
    p->load = load;
    return p->state.high;
}

void pad_until(Pad *p, const Light *input, double end) {
    assert(p->state.time <= end);
    Board b = p->board;
    b.threshold += p->offset;
    Load l = pad_load(b, p->load);
    Disturbance d = p->environment;
    while (p->state.time < end) {
        double stop = end;
        if (d.ripple_ua) {
            // Use the interval average of the sinusoid. Subdivide long
            // intervals so the changing drive is resolved within a period.
            double w = d.hz * (6.283185307179586 / 1e6);
            assert(w > 0);
            stop = fmin(stop, p->state.time + .25 / w);
            double a = .5 * w * (stop - p->state.time);
            double average = sin(w * p->state.time + a + d.phase) * (sin(a) / a);
            l.background = b.background + d.ripple_ua * average;
        }
        if (p->model == LUMPED)
            linear(&p->state, b, input, l, stop);
        else
            propagate(&p->state, b, input, l, stop);
    }
}
