// Independent voltage-domain reference. No charge lookup, inversion, span
// cursor or integrator from node.c. Split light and action boundaries, then
// use explicit midpoint in volts and delayed irradiance.
#include "voltage.h"
#include <assert.h>
#include <math.h>
#include <stddef.h>

double capacitance(Board b, double v) {
    double fixed = b.diode.fixed_pf;
    double scale = b.diode.junction_scale;
    if (v < 0)
        return fixed + 11 * scale + b.physics.extra_forward_pf;
    if (b.physics.smooth_cap)
        return fixed + scale * 11 / sqrt(1 + v / .70);
    // Same visual picks through 3.3 V as the charge calculation.
    static const double visual[][2] = {{0, 11},  {.1, 10.4}, {.2, 9.5},  {.5, 7.9},
                                       {1, 6.5}, {2, 5.2},   {3.3, 4.45}};
    static const double digitized[][2] = {
#include "fig5.inc"
    };
    const double (*points)[2] = b.physics.figure5 ? digitized : visual;
    unsigned count = (b.physics.figure5 ? sizeof(digitized) : sizeof(visual)) / sizeof(*points);
    for (unsigned i = 1; i < count; i++) {
        if (v > points[i][0])
            continue;
        double f = (v - points[i - 1][0]) / (points[i][0] - points[i - 1][0]);
        return fixed + scale * ((1 - f) * points[i - 1][1] + f * points[i][1]);
    }
    return fixed + scale * points[count - 1][1];
}

static double slope(Board b, Load load, double v, double flux) {
    double current = load.conductance * (load.bias - v);
    if (load.limit_ua && current > load.limit_ua)
        current = load.limit_ua;
    if (b.physics.nonlinear_pull && load.bias == 0)
        current *= (1 + 1.65 / 3.3) / (1 + fmax(0, v) / 3.3);
    if (b.physics.forward && v < 0)
        current += 50 / expm1(.410 / .0514) * expm1(-v / .0514);
    double gain = b.physics.bias_gain ? .050 + .001 * fmax(0, v) : b.diode.sensitivity;
    if (b.physics.gain_scale)
        gain *= b.physics.gain_scale;
    return (current - load.background - flux * gain) / capacitance(b, v);
}

void evolve(ReferenceNode *s, Board b, const Light *l, Load load, double end) {
    Physics p = b.physics;
    assert(p.step > 0 && p.step <= .001 && end >= s->time);
    // Resolve even the shortest high-drive RC near the rail. C(V)
    // decreases monotonically in reverse bias for both curves.
    double step = p.step;
    if (isfinite(load.conductance) && load.conductance > 500)
        step = fmin(step, capacitance(b, b.diode.supply) / (8 * load.conductance));
    while (s->time < end) {
        while (s->span < l->count && l->spans[s->span].end <= s->time)
            s->span++;
        const Span *r = s->span < l->count ? &l->spans[s->span] : NULL;
        double until = fmin(end, s->time + step);
        double x = 0, rate = 0;
        if (r && s->time < r->start)
            until = fmin(until, r->start);
        else if (r) {
            until = fmin(until, r->end);
            rate = (r->to - r->from) / (r->end - r->start);
            x = r->from + rate * (s->time - r->start);
        }
        double dt = until - s->time;
        assert(dt > 0);
        double mid = x + .5 * dt * rate;
        double before = p.tail_us ? s->flux : x;
        double half = p.tail_us ? before + .5 * dt * (x - before) / p.tail_us : mid;
        if (p.tail_us)
            s->flux += dt * (mid - half) / p.tail_us;
        if (isinf(load.conductance))
            s->volts = load.bias;
        else {
            double v = s->volts;
            double vh = v + .5 * dt * slope(b, load, v, before);
            s->volts = v + dt * slope(b, load, vh, half);
        }
        if (s->volts < 0) {
            s->below_zero = true;
            if (!p.forward)
                s->volts = 0;
        }
        assert(isfinite(s->volts) && s->volts > -.6 && s->volts <= 3.300001);
        if (s->volts <= b.threshold)
            s->high = false;
        else if (s->volts > b.threshold + p.hysteresis)
            s->high = true;
        s->time = until;
    }
}
