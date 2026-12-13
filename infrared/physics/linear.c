#include "voltage.h"
#include <math.h>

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
        if (!g)
            v->volts -= dt * (i + rate * dt * .5) / cap;
        else {
            double a = -expm1(-dt * g / cap);
            v->volts += a * (load.bias - v->volts - i / g) - rate / g * (dt - cap * a / g);
        }
        if (v->volts < 0) {
            v->volts = 0;
            v->below_zero = true;
        }
        if (v->volts <= b.threshold)
            v->high = false;
        else if (v->volts > b.threshold + b.physics.hysteresis)
            v->high = true;
        v->time = stop;
    }
}
