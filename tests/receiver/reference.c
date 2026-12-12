// Independent voltage-domain reference. No charge lookup, inversion, span
// cursor or integrator from node.c. Split light and action boundaries, then
// use explicit midpoint in volts and delayed irradiance.
#include "world.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

static double capacitance(Board b, double v) {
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

// For a passive pull, dt = -R C(V) dV/V. Integrate numerically in V,
// independently of either time stepper, after a known isolated exposure.
static double crossing(Board b, double removed) {
    const double dv = .00001;
    double v = 3.3;
    while (removed > 0) {
        double c = capacitance(b, v - .5 * dv);
        v -= fmin(removed / c, dv);
        removed -= c * dv;
    }
    double us = 0;
    while (v > b.threshold) {
        double step = fmin(dv, v - b.threshold), mid = v - .5 * step;
        us += step * b.pull_kohm * .001 * capacitance(b, mid) / mid;
        v -= step;
    }
    return us;
}

static double recover_high(Board b) {
    Light l = {0};
    illuminate(&l, (Span){0, 1.7, 576, 576});
    ReferenceNode n = {.volts = 3.3, .high = true};
    evolve(&n, b, &l, (Load){0}, 1.7);
    assert(n.below_zero && !n.high);
    for (unsigned i = 1; i <= 1000; i++) {
        evolve(&n, b, &l, (Load){0, 3.3, 500, 0}, 1.7 + i * .0001);
        if (n.high)
            return i * .1;
    }
    assert(false && "Model a longer recharge before sampling this pin");
    return 0;
}

// Move half a pulse into the pull. The two paths no longer have a
// common discharge current while falling through the shared voltage range.
static double overlap(Board b) {
    Light l = {0};
    illuminate(&l, (Span){1.15, 2.85, 36, 36});
    b.physics.step = .0001;
    ReferenceNode n = {.volts = 3.3, .high = true};
    evolve(&n, b, &l, (Load){0}, 2);
    for (unsigned i = 1; i <= 5000; i++) {
        evolve(&n, b, &l, (Load){.conductance = 1000. / 45}, 2 + i * .0001);
        if (!n.high)
            return i * .0001;
    }
    assert(false && "Extend the pull through the falling edge");
    return 0;
}

// Test two different questions. How quickly can a depleted node recover?
// How much voltage is left across a driven pin supplying a standing load?
static void recharge_scale(void) {
    Board b = reference;
    b.diode.fixed_pf = 4;
    b.physics = (Physics){.step = .001, .figure5 = true, .forward = true, .extra_forward_pf = 40};
    Light dark = {0};
    double q = 0;
    for (int i = 0; i < 3300; i++)
        q += .001 * capacitance(b, (i + .5) * .001);
    assert(fabs(q - 32.980725) < 1e-6 && "Integrate Fig. 5 and include fixed capacitance once");
    printf("G5 to 3.3 V: %.4f pC, %.3f mA average in 125 ns\n", q, q / 125);
    puts("reset_override_uS background_uA droop_mV history_mV (1.403 vs 3.3 V start)");
    for (int j = 0; j < 3; j++) {
        double us = (double[]){0, 500, 250}[j];
        for (int k = 0; k < 3; k++) {
            double bg = (double[]){.3, 22.05, 45}[k];
            Load l = drive_high(bg, 3.3, us);
            ReferenceNode low = {.volts = 1.403}, high = {.volts = 3.3, .high = true},
                          storage = {.volts = -.41};
            evolve(&low, b, &dark, l, .125);
            evolve(&high, b, &dark, l, .125);
            evolve(&storage, b, &dark, l, .125);
            if (!us) {
                double equilibrium = 3.3 - bg * .000132;
                assert(fabs(storage.volts - equilibrium) < 1e-9 &&
                       fabs(low.volts - equilibrium) < 1e-9 &&
                       "Check both stored charge and the steady drop at 132 ohms");
            } else
                assert(high.volts - low.volts > .0001 && "Keep weak recharge as a history control");
            printf("%g %.2f %.5f %.5f\n", us, bg, (3.3 - low.volts) * 1000,
                   (high.volts - low.volts) * 1000);
        }
    }
    // Independent charge-domain RK4 and voltage midpoint on the same
    // coarse C(V), including the current limit and knee, well before settling.
    b.physics.figure5 = false;
    Load l = drive_high(22.05, 3.3, 0);
    Node n = {0};
    ReferenceNode v = {0};
    for (int i = 1; i <= 80; i++) {
        double t = i * .00025;
        advance(b.diode, &n, &dark, l, t);
        evolve(&v, b, &dark, l, t);
        assert(fabs(voltage(b.diode, n) - v.volts) < .002 &&
               "Resolve the current-limited ramp and RC knee in both integrators");
        if (i == 8)
            assert(fabs(n.charge - 9.9559) < 1e-5 &&
                   "Limit code 0 to 5 mA during initial recharge");
    }
}

void verify_physics(void) {
    recharge_scale();
    Board b = reference;
    Light light = {0};
    b.physics.step = .0001;
    double clamp = recover_high(b);
    b.physics.forward = true;
    b.physics.extra_forward_pf = 40;
    double delayed = recover_high(b);
    assert(delayed > clamp);
    printf("Recharge past 1.65 V after saturation: %.1f ns clamped, %.1f ns with storage\n", clamp,
           delayed);
    b.physics = (Physics){0};
    double dark = crossing(b, 0), lit = crossing(b, 36 * .055 * 1.7);
    printf("Dark %.3f ns, isolated pulse %.3f ns, charge %.3f pC\n", 1000 * dark, 1000 * lit,
           charge(b.diode, 3.3));
    b.physics.figure5 = true;
    double d = crossing(b, 0), l = crossing(b, 36 * .055 * 1.7);
    printf("Figure 5 dark %.3f ns, lit %.3f ns. Separation %.3f vs %.3f ns.\n", 1000 * d, 1000 * l,
           1000 * (d - l), 1000 * (dark - lit));
    assert(fabs((d - l) - (dark - lit)) < .001 && fabs(d - dark) > .005 &&
           "Recheck absolute timing and light-induced shift separately");
    double pull = floor(dark / b.tick) * b.tick;
    printf("At %.1f ns pull, dark margins %.3f ns and %.3f ns (figure 5)\n", pull * 1000,
           (dark - pull) * 1000, (d - pull) * 1000);
    assert(d > pull && d - pull < .001 && dark - pull > .005 &&
           "Recalculate quiet margin at the last high tick for each curve");
    double shift = d - overlap(b);
    b.threshold = 1.2;
    double other = crossing(b, 0) - overlap(b);
    printf("Overlapping pulse shifts %.2f ns at 1.65 V and %.2f ns at 1.20 V\n", shift * 1000,
           other * 1000);
    assert(fabs(shift - other) > .001 && "Integrate the photocurrent during the pull too");
    assert(fabs(crossing(b, 0) - crossing(b, 36 * .055 * 1.7) - (d - l)) < 1e-7 &&
           "The common portion below the illuminated starting voltage must cancel");
    b = reference;
    // Compare voltages through light, pull and recharge at two step sizes.
    for (unsigned half = 1; half <= 2; half++) {
        b.physics.step = .001 / half;
        for (int pulse = 0; pulse <= 1; pulse++) {
            light.count = 0;
            if (pulse)
                illuminate(&light, (Span){0, 1.7, 36, 36});
            Node q = {.charge = charge(b.diode, 3.3)};
            ReferenceNode v = {.volts = 3.3, .high = true};
            Load pull = {.conductance = 1000. / 45};
            double at = 2 + (pulse ? lit : dark);
            const double times[] = {1.7, 2, at, 2.4, 2.45, 2.65};
            for (unsigned i = 0; i < 6; i++) {
                Load load = i < 2 ? (Load){0} : i < 4 ? pull : (Load){0, 3.3, 500, 0};
                advance(b.diode, &q, &light, load, times[i]);
                evolve(&v, b, &light, load, times[i]);
                assert(fabs(v.volts - voltage(b.diode, q)) < .001 &&
                       "Check voltage and charge through integration, pull and recharge");
                if (i == 2)
                    assert(fabs(v.volts - b.threshold) < .0001 &&
                           "Check crossing against the independent integral of C(V)/V");
            }
        }
    }
}
