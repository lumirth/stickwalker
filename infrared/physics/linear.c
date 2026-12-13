#include "voltage.h"
#include <math.h>

static double change(double t, double g, double cap, double current, double rate) {
    if (!g)
        return (current - .5 * rate * t) * t / cap;
    double a = -expm1(-t * g / cap);
    return (current * a - rate * (t - a * cap / g)) / g;
}

static void latch(ReferenceNode *v, Board b, double value) {
    if (value <= b.threshold)
        v->high = false;
    else if (value > b.threshold + b.physics.hysteresis)
        v->high = true;
}

// Fast independent foil: a lumped capacitance and a linear resistor.
// Exact segment solution for a linearly changing source absent clipping.
// Extend the near-rail slope through the entire reset in this foil.
void linear(ReferenceNode *v, Board b, const Light *input, Load load, double end) {
    double cap = b.diode.fixed_pf + 5;
    if (b.leakage.us && isfinite(load.conductance)) {
        double source = load.bias * load.conductance + b.leakage.ua;
        load.conductance += b.leakage.us;
        load.bias = source / load.conductance;
    }
    while (v->time < end) {
        while (v->span < input->count && input->spans[v->span].end <= v->time)
            v->span++;
        double stop = end, x = 0, rate = 0;
        if (v->span < input->count) {
            Span a = input->spans[v->span];
            if (v->time < a.start)
                stop = fmin(stop, a.start);
            else {
                stop = fmin(stop, a.end);
                rate = (a.to - a.from) / (a.end - a.start);
                x = a.from + (v->time - a.start) * rate;
            }
        }
        double dt = stop - v->time, g = load.conductance;
        double i = load.background + x * b.diode.sensitivity;
        rate *= b.diode.sensitivity;
        if (isinf(g)) {
            v->volts = load.bias;
        } else {
            double current = g * (load.bias - v->volts) - i;
            // A linear ramp can reverse the net current once. Solve
            // dV/dt = 0 before committing the state at the far end.
            if (rate * current > 0) {
                double t = current / rate;
                if (g)
                    t = cap / g * log1p(t * g / cap);
                if (t < dt)
                    latch(v, b, v->volts + change(t, g, cap, current, rate));
            }
            v->volts += change(dt, g, cap, current, rate);
        }
        if (v->volts < 0) {
            v->volts = 0;
            v->below_zero = true;
        }
        latch(v, b, v->volts);
        v->time = stop;
    }
}
