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

static void advance_level(Pad *p, const Light *input, double end) {
    Board b = p->board;
    b.threshold = pad_trip(p);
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

void pad_until(Pad *p, const Light *input, double end) {
    assert(p->state.time <= end);
    const Coupling *c = &p->environment.coupling;
    if (c->period_us) {
        assert(c->first_us >= 0 && c->width_us > 0 && c->width_us < c->period_us);
        double t;
        while ((t = pad_next_edge(p)) <= end) {
            assert(t >= p->state.time && "Retain the edge cursor with the circuit");
            advance_level(p, input, t);
            ++p->edges;
            double pc = (p->edges & 1 ? .001 : -.001) * c->edge_fc;
            ReferenceNode *s = &p->state;
            if (pc) {
                s->volts = p->model == LUMPED ? s->volts + pc / (p->board.diode.fixed_pf + 5)
                                              : charged_voltage(p->board, s->volts, pc);
                if (s->volts < 0) {
                    s->below_zero = true;
                    if (p->model == LUMPED || !p->board.physics.forward)
                        s->volts = 0;
                }
            }
            // A read coincident with an edge sees the new charge and
            // threshold. A later read may still see the latched change.
            double trip = pad_trip(p);
            if (s->volts <= trip)
                s->high = false;
            else if (s->volts > trip + p->board.physics.hysteresis)
                s->high = true;
        }
    }
    advance_level(p, input, end);
}
