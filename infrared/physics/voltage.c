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
    // Figure 5 is uniformly spaced between 1 and 3 volts.
    unsigned first = 1;
    if (b.physics.figure5) {
        if (v > 3)
            first = 23;
        else if (v > 1)
            first = 13 + (unsigned)(5 * (v - 1));
        else if (v > .3)
            first = 6 + (unsigned)(10 * (v - .3));
    }
    for (unsigned i = first; i < count; i++) {
        if (v > points[i][0])
            continue;
        double f = (v - points[i - 1][0]) / (points[i][0] - points[i - 1][0]);
        return fixed + scale * ((1 - f) * points[i - 1][1] + f * points[i][1]);
    }
    return fixed + scale * points[count - 1][1];
}

// For rail and ground conductances U and D, G = U + D and the
// unloaded voltage is Vdd U/G. Identify the branch whose resistance
// varies with voltage even with both pulls and the driver connected.
static double lower_branch(Board b, Load l) {
    return l.conductance * (1 - l.bias / b.diode.supply);
}

static double sensitivity_at(const Board *b, double v) {
    double gain = b->physics.bias_gain ? .050 + .001 * fmax(0, v) : b->diode.sensitivity;
    return b->physics.gain_scale ? gain * b->physics.gain_scale : gain;
}

static double slope(const Board *b, Load load, double v, double flux) {
    double current = load.conductance * (load.bias - v);
    double drop = b->diode.supply - v;
    if (load.limit_ua && drop > DRIVER_KNEE)
        current -= load.limit_ua * (drop / DRIVER_KNEE - 1);
    if (b->physics.nonlinear_pull && load.bias < b->diode.supply)
        current -= lower_branch(*b, load) * v * (4.95 / (3.3 + fmax(0, v)) - 1);
    current += b->leakage.ua - v * b->leakage.us;
    if (b->physics.forward && v < 0)
        current += 50 / expm1(.410 / .0514) * expm1(-v / .0514);
    return (current - load.background - flux * sensitivity_at(b, v)) / capacitance(*b, v);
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
            double vh = v + .5 * dt * slope(&b, load, v, before);
            s->volts = v + dt * slope(&b, load, vh, half);
        }
        if (s->volts < 0) {
            s->below_zero = true;
            if (!p.forward)
                s->volts = 0;
        }
        assert(isfinite(s->volts) && s->volts > -.6 && s->volts <= b.diode.supply + .01);
        if (s->volts <= b.threshold)
            s->high = false;
        else if (s->volts > b.threshold + p.hysteresis)
            s->high = true;
        s->time = until;
    }
}

// Across zero, extra stored charge changes dV/dt discontinuously. Integrate
// a scaled negative voltage so a step straddling zero conserves that charge.
static double gradient(const Board *b, Load l, double u, double scale, double flux) {
    return u < 0 ? slope(b, l, u / scale, flux) * scale : slope(b, l, u, flux);
}

// For a linear light ramp the carrier response is a linear ramp plus one
// exponential. Evaluate it exactly at the RK stages, including in the dark.
static void interval(ReferenceNode *s, Board b, Load l, double x, double rate, double left) {
    const double tau = b.physics.tail_us;
    double transient = tau ? s->flux - x + rate * tau : 0;
    double baseline = x - rate * tau;
    if (fabs(transient) < 1e-12)
        transient = 0;
    double zero = b.diode.fixed_pf + 11 * b.diode.junction_scale;
    double scale = 1 + b.physics.extra_forward_pf / zero;
    double u = s->volts < 0 ? s->volts * scale : s->volts;
    if (isinf(l.conductance)) {
        s->volts = l.bias;
        if (tau)
            s->flux = baseline + rate * left + transient * exp(-left / tau);
        return;
    }
    // Current-limited recharge in changing light. Bound the time to reach
    // the driver's linear region even at peak illumination. Once there,
    // differences in starting charge shrink by e^-24 in the last 24 RCs.
    // Preserve the carrier tail through the skipped interval.
    if (l.limit_ua && (rate || transient)) {
        double rail = b.diode.supply, knee = rail - DRIVER_KNEE;
        double peak = fmax(x, x + rate * left);
        if (tau)
            peak = fmax(peak, s->flux);
        double sink = (1.5 * lower_branch(b, l) + b.leakage.us) * rail;
        double available =
            l.limit_ua - l.background - sensitivity_at(&b, rail) * peak - sink;
        double retain = 24 * capacitance(b, knee) * DRIVER_KNEE / l.limit_ua;
        if (available > 0 && b.threshold + b.physics.hysteresis < knee &&
            left > retain + zero * fmax(0, knee - u) / available) {
            double skip = left - retain;
            baseline += rate * skip;
            if (tau)
                transient *= exp(-skip / tau);
            s->below_zero |= u < 0;
            u = rail;
            left = retain;
        }
    }
    // A hard pull to the rail settles much faster than a bank lasts.
    // For constant illumination, bound the time spent current-limited,
    // then allow 24 time constants of the largest reverse capacitance.
    if (l.conductance > 500 && !rate && !transient && !b.physics.bias_gain) {
        double light = l.background + sensitivity_at(&b, l.bias) * baseline;
        double g = l.conductance + b.leakage.us;
        double source = l.bias * l.conductance + b.leakage.ua - light;
        double equilibrium = source / g;
        double lower = lower_branch(b, l);
        if (source > 0 && lower && b.physics.nonlinear_pull) {
            // Solve source = g V + D × 4.95 V/(3.3 + V). Dropping the
            // lower leg from the rate bound is conservative.
            g -= lower;
            double k = 3.3 * g + 4.95 * lower - source;
            equilibrium = (6.6 * source) / (k + sqrt(k * k + 13.2 * g * source));
        }
        double available = g * equilibrium;
        if (l.limit_ua) {
            double sink = (1.5 * lower + b.leakage.us) * b.diode.supply;
            available = fmin(available, l.limit_ua - light - sink);
        }
        double charge = zero * (fmax(0, -u) + b.diode.supply);
        // A switch between two pull settings often occurs on the rail.
        // If the entire trajectory stays beyond the current-limit knee,
        // it contracts at least as fast as a linear RC at its lowest bias.
        double low = fmin(s->volts, equilibrium);
        bool linear = low >= 0 && (!l.limit_ua || b.diode.supply - low <= DRIVER_KNEE);
        if (available > 0 && left > (linear ? 24 * capacitance(b, low) / g
                                            : charge / available + 24 * zero / g)) {
            s->volts = equilibrium;
            if (tau)
                s->flux = baseline;
            return;
        }
    }
    double g = l.conductance + b.leakage.us;
    double rc = g ? capacitance(b, b.diode.supply) / g : INFINITY;
    while (left > 0) {
        double k1 = gradient(&b, l, u, scale, baseline + transient);
        if (fabs(k1) < 1e-10 && !rate && fabs(transient) < 1e-10)
            break;
        if (!b.physics.forward && u == 0 && k1 < 0 && !rate && !transient)
            break;
        // Limit change in volts and the fraction of the fastest electrical RC.
        // Forward current has a 51 mV scale, so also bound that time constant.
        double h = fmin(left, rc * .2);
        if (fabs(k1) * h > .12)
            h = .12 / fabs(k1);
        if (u < 0) {
            double source = 50 / expm1(.410 / .0514) * exp(-u / (scale * .0514));
            h = fmin(h, .2 * .0514 * scale * zero / source);
        }
        if (fabs(transient) > 1e-5)
            h = fmin(h, tau * .5);
        if (rate)
            h = fmin(h, .0125);
        assert(h > 0);
        double decay = transient ? exp(-.5 * h / tau) : 0;
        double mid = baseline + rate * .5 * h + transient * decay;
        baseline += rate * h;
        transient *= decay * decay;
        double k2 = gradient(&b, l, u + .5 * h * k1, scale, mid);
        double k3 = gradient(&b, l, u + .5 * h * k2, scale, mid);
        double k4 = gradient(&b, l, u + h * k3, scale, baseline + transient);
        u += h * (k1 + 2 * (k2 + k3) + k4) / 6;
        if (u < 0) {
            s->below_zero = true;
            if (!b.physics.forward)
                u = 0;
        }
        // A ramp or a decaying carrier tail can reverse the current
        // between pin actions. Keep the latch through the reversal.
        if (u <= b.threshold)
            s->high = false;
        else if (u > b.threshold + b.physics.hysteresis)
            s->high = true;
        left -= h;
    }
    if (tau)
        s->flux = baseline + transient;
    s->volts = u < 0 ? u / scale : u;
    assert(isfinite(s->volts));
}

void propagate(ReferenceNode *s, Board b, const Light *l, Load load, double end) {
    assert(end >= s->time);
    Ray ray = {l, s->span}, dark = {0};
    while (s->time < end) {
        double to = fmin(boundary(&ray, s->time), end);
        Span a = incident(&ray, &dark, s->time, to);
        interval(s, b, load, a.from, (a.to - a.from) / (to - s->time), to - s->time);
        if (s->volts <= b.threshold)
            s->high = false;
        else if (s->volts > b.threshold + b.physics.hysteresis)
            s->high = true;
        s->time = to;
    }
    s->span = ray.next;
}
