#include "program.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static const Circuit diode = {3.3, 2, 1, .055};
static const Load floating = {0};
static const Load drive = {.bias = 3.3, .conductance = INFINITY};
static const Load pull = {.bias = 3.3, .conductance = 1000. / 45};

static void near(double actual, double expected) {
    if (fabs(actual - expected) <= 1e-8)
        return;
    fprintf(stderr, "got %.12g, expected %.12g\n", actual, expected);
    assert(false);
}

static void limits(void) {
    for (unsigned mv = 0; mv <= 3300; mv++) {
        double v = mv / 1000.;
        near(voltage(diode, (Node){.charge = charge(diode, v)}), v);
    }
    Circuit linear = {3.3, 13, 0, 1};
    near(charge(linear, 2.475) - charge(linear, .825), 21.45);
    Light empty = {0};
    // A blocked path must still leave the emitter with its own timing.
    Transmission tx =
        transmit(&empty, (Path){5, 0}, (Emitter){100000, 1.8, .2, .2, 1}, 3, (uint8_t[]){0xff}, 1);
    assert(!empty.count && "Keep local TX timing independent of the received light");
    near(tx.last_pulse_end, 5);
    near(tx.end, 103);
    // With asymmetric ramps both half-height width and pulse area
    // still equal 1.7 (peak is unity). Extinction moves independently.
    Light flash = {0};
    tx = transmit(&flash, (Path){10, 1}, (Emitter){100000, 1.7, .05, .1, .1}, 0, (uint8_t[]){0xff},
                  1);
    assert(flash.count == 3);
    near(flash.spans[1].start, .05);
    near(flash.spans[1].end, 1.675);
    near(tx.last_pulse_end, 1.775);
    double area = 0;
    for (unsigned i = 0; i < flash.count; i++) {
        Span s = flash.spans[i];
        area += (s.from + s.to) * (s.end - s.start) / 2;
    }
    near(area, 1.7);
    Node n = {0};
    advance(linear, &n, &empty, pull, .585); // One time constant
    assert(fabs(voltage(linear, n) - 3.3 * (1 - exp(-1))) < 4e-6);
    n.charge = charge(linear, 3);
    share(linear, &n, 13, 0);
    near(voltage(linear, n), 1.5);
    n = (Node){.charge = charge(diode, 2)};
    double q = n.charge;
    share(diode, &n, 4, .2);
    double sampled = voltage(diode, n);
    near(n.charge + 4 * sampled, q + .8);
    advance(diode, &n, &empty, (Load){.background = .05}, 10);
    near(n.charge + .5 + 4 * sampled, q + .8);

    // Discharge to zero, then recharge before the ramp ends.
    Light ramp = {0};
    illuminate(&ramp, (Span){0, 2, 4, 0});
    n = (Node){.charge = .5};
    advance(linear, &n, &ramp, (Load){.background = -2}, 2);
    assert(n.clipped);
    near(n.charge, 1);
}

static void trajectory(void) {
    Light light = {0};
    illuminate(&light, (Span){0, .4, 0, 160});
    illuminate(&light, (Span){.4, 1.6, 160, 160});
    illuminate(&light, (Span){1.6, 2, 160, 0});
    Node a = {.charge = charge(diode, 3.3)}, b = a;
    advance(diode, &a, &light, floating, 2);
    near(b.charge - a.charge, 14.08);
    for (unsigned i = 1; i <= 200; i++)
        advance(diode, &b, &light, floating, i * .01);
    near(a.charge, b.charge);
    Light rectangle = {0};
    illuminate(&rectangle, (Span){0, 1, 256, 256});
    Node equal = {.charge = charge(diode, 3.3)};
    advance(diode, &equal, &rectangle, floating, 2);
    near(a.charge, equal.charge);
    double need = charge(diode, 3.3) - charge(diode, .825);
    assert(fabs(need - 18.253) < .001 && fabs(voltage(diode, a) - 1.319) < .001);
    printf("Floating from 3.3 V to 0.825 V needs %.3f pC. At 14.08 pC, %.3f V.\n", need,
           voltage(diode, a));
    assert(voltage(diode, a) > .825 && voltage(diode, a) < 2.475);
    a = b = (Node){.charge = charge(diode, 3.3)};
    advance(diode, &a, &light, pull, 2);
    for (unsigned i = 1; i <= 2000; i++)
        advance(diode, &b, &light, pull, i * .001);
    assert(fabs(a.charge - b.charge) < 1e-5);
    assert(voltage(diode, a) > 2.475);
}

// Start the clamp after the common start pulse. Move release through the
// distinguishing pulse. The observation at 15 µs sees no later pulses.
static Node sample(const Light *light, double release) {
    Node n = {.charge = charge(diode, 3.3)};
    advance(diode, &n, light, floating, 4);
    advance(diode, &n, light, drive, release);
    advance(diode, &n, light, floating, 15);
    return n;
}

static void phase(void) {
    Light a = {0}, b = {0};
    Emitter tx = {115200, 1.6, .4, .4, 4};
    Path path = {5, 1};
    transmit(&a, path, tx, 0, (uint8_t[]){0x56}, 1);
    transmit(&b, path, tx, 0, (uint8_t[]){0x57}, 1);
    double onset = 1e6 / 115200;
    for (int i = -10; i <= 30; i++) {
        double t = onset + .1 * i;
        Node x = sample(&a, t), y = sample(&b, t);
        assert(!x.clipped && !y.clipped);
        double delta = y.charge - x.charge;
        if (i <= 0)
            near(delta, 14.08);
        else if (i < 20)
            assert(delta > 0 && delta < 14.08);
        else
            near(delta, 0);
        if (i == 10)
            near(delta, 7.04);
    }
    // Distinct voltages can still have identical comparator observations.
    double v = voltage(diode, sample(&a, onset));
    double dark = voltage(diode, sample(&b, onset));
    assert(v > .825 && v < 2.475 && dark > 2.475);
    assert((v > 1.0) == (dark > 1.0) && (v > 1.65) != (dark > 1.65));
    // A finite output resistance can leave a difference even when driven.
    // Use a secant through the table 3-4 high-drive point as a sensitivity
    // experiment. The instantaneous ohmic droop bounds the voltage deficit.
    Load finite = {.bias = 3.3, .conductance = 1e6 / 16.5};
    Node n = {.time = onset, .charge = charge(diode, 3.3)};
    advance(diode, &n, &a, finite, onset + 1);
    double droop = 3.3 - voltage(diode, n);
    assert(droop > 0 && droop <= 8.8 / finite.conductance + 1e-12);
    advance(diode, &n, &a, finite, onset + 2);
    assert(voltage(diode, n) < 3.3 && voltage(diode, n) > 3.3 - droop);
    // Increase exposure. Once the common start clips, a floating node
    // cannot retain any further discharge in this circuit approximation.
    tx.intensity = 8;
    a.count = b.count = 0;
    transmit(&a, path, tx, 0, (uint8_t[]){0x56}, 1);
    transmit(&b, path, tx, 0, (uint8_t[]){0x57}, 1);
    Node x = {.charge = charge(diode, 3.3)}, y = x;
    advance(diode, &x, &a, floating, 15);
    advance(diode, &y, &b, floating, 15);
    assert(x.clipped && y.clipped);
    near(x.charge, y.charge);
    assert(sample(&a, onset).charge < sample(&b, onset).charge);
}

// A 5.5 mW/sr source between the high-power minimum and typical.
// Change one approximation at a time and follow an isolated start pulse.
static double after(Circuit c, double width) {
    Light light = {0};
    Emitter tx = {115200, width, .4, .4, 5.5};
    transmit(&light, (Path){5, 1}, tx, 0, (uint8_t[]){0xff}, 1);
    Node n = {.charge = charge(c, c.supply)};
    advance(c, &n, &light, floating, 3);
    assert(!n.clipped);
    return voltage(c, n);
}

static void sensitivity(void) {
    Circuit extra = diode, fixed = {3.3, 13, 0, .055}, weaker = diode;
    extra.fixed_pf += 2;
    weaker.sensitivity = .050;
    assert(after(diode, 1.5) > .825);
    assert(after(diode, 1.6) < .825);
    assert(after(weaker, 1.6) > .825);
    assert(after(extra, 1.8) > .825);
    assert(after(fixed, 1.8) > .825);
}

// Independent sensitivity calculation after reaching zero bias. Solve
// C*dV/dt = Is*(exp(-V/u)-1)-I with z=exp(V/u) and fixed 13 pF.
// No S3 clamp, pad leakage, or stored minority-carrier charge.
static double forward(double v, double dt, double light, double u, double saturation) {
    double total = saturation + light;
    double steady = saturation / total;
    return u * log(steady + (exp(v / u) - steady) * exp(-total * dt / (13 * u)));
}

static void recovery(void) {
    double excess_time = 1.6 - charge(diode, 3.3) / 17.6;
    assert(excess_time > 0);
    for (int n = 1; n <= 2; n++) {
        double u = n * .0257;
        // Open circuit 410 mV at 850 nm. Assume 50 µA short-circuit
        // current there by borrowing the typical at 870 nm.
        double is = 50 / expm1(.410 / u);
        near(forward(0, 100, 50, u, is), -.410);
        double end = forward(0, excess_time, 17.6, u, is);
        double next = forward(end, 1e6 / 115200 - 1.6, 0, u, is);
        assert(end > -.090 && end < -.089 && next > end && next < 0);
        assert(fabs(next - (n == 1 ? -.0893 : -.0597)) < .0001);
    }
}

// Compare all phases of drive, integration, crossing and clipping against
// a fixed 20 ps midpoint solution. Light ramps cross electrical actions.
static void whole_session_solver(void) {
    double worst = 0;
    for (unsigned k = 0; k < 8; k++) {
        Board b = specimen(k % 4);
        if (k >= 4) {
            b.diode.supply = k < 6 ? 3.1 : 3.5;
            pad_leakage(&b, k % 2 ? .05 : -.05);
            b.strength = k % 2 ? .5 : 1.5;
        }
        b.physics.step = .00002;
        ReferenceNode slow = {0}, fast = {0};
        static const unsigned pins[] = {5, 1, 0, 1, 1, 1, 1, 4, 0, 0, 2, 3, 0, 0};
        static const double dt[] = {.24, .173, .86, .05, .004, .004, .004,
                                    .17, .2,   .2,  .95, .07,  .38,  .77};
        for (unsigned j = 0; j < 10; ++j) {
            Light l = {0};
            slow.span = fast.span = 0;
            double start = slow.time + .059 * j;
            b.background = j * 2.95;
            double flux = (double[]){0, 9, 18, 36, 144, 576, 1200, 1600, 220, 2000}[j];
            illuminate(&l, (Span){start, start + .05, 0, flux});
            illuminate(&l, (Span){start + .05, start + 1.68, flux, flux});
            illuminate(&l, (Span){start + 1.68, start + 1.78, flux, 0});
            for (unsigned i = 0; i < sizeof(pins) / sizeof(*pins); i++) {
                double stop = slow.time + dt[i];
                Load action = pad_load(b, pins[i]);
                evolve(&slow, b, &l, action, stop);
                propagate(&fast, b, &l, action, stop);
                double diff = fabs(fast.volts - slow.volts);
                if (diff > worst)
                    worst = diff;
                assert(fast.high == slow.high);
            }
        }
    }
    printf("maximum difference at pad boundaries %.3f mV\n", 1000 * worst);
    assert(worst < .00025 && "Reduce the voltage or RC step in propagate()");
}

// A 50 nA leak across 3.3 V is a 66 MΩ shunt. From the opposite
// rail it moves a 10 pF node by 1 - exp(-1) of the span in 660 µs.
static void floating_pin(void) {
    for (int sign = -1; sign <= 1; sign += 2) {
        Board b = specimen(0);
        b.diode.fixed_pf = 10;
        b.diode.junction_scale = 0;
        pad_leakage(&b, sign * .05);
        ReferenceNode s = {.volts = sign > 0 ? 0 : 3.3}, foil = s;
        Light dark = {0};
        propagate(&s, b, &dark, pad_load(b, 0), 660);
        b.diode.fixed_pf = 5; // plus the constant 5 pF junction
        linear(&foil, b, &dark, pad_load(b, 0), 660);
        double exact = 3.3 * (sign > 0 ? 1 - exp(-1) : exp(-1));
        assert(fabs(s.volts - exact) < 1e-6 && fabs(foil.volts - exact) < 1e-12 &&
               "Use the physical pad leakage on a floating G5, in both polarities");
        b.drive_conductance = INFINITY;
        Load rail = pad_load(b, 5);
        propagate(&s, b, &dark, rail, 661);
        linear(&foil, b, &dark, rail, 661);
        assert(s.volts == b.diode.supply && foil.volts == b.diode.supply &&
               "An ideal recharge dominates every finite pull");
    }
}

// At the same steady current, release-to-trip time divided by time
// per volt at the crossing equals Q_to_trip / C_at_trip. Sweep the
// assembly coordinates with both C(V) laws. The result sets the scale
// for measuring slope with a clock alone.
static void free_discharge(void) {
    double lo = INFINITY, hi = 0;
    for (unsigned group = 0; group < 16; ++group) {
        Board b = specimen(0);
        b.physics.smooth_cap = group & 1;
        b.diode.fixed_pf = group & 2 ? 6 : 2;
        b.diode.junction_scale = group & 4 ? 1.15 : .85;
        b.diode.supply = group & 8 ? 3.5 : 3.1;
        for (int i = 0; i <= 74; ++i) {
            double trip = b.diode.supply * (1.15 + .01 * i) / 3.3;
            double dv = (b.diode.supply - trip) / 256;
            double q = 0;
            for (int step = 0; step < 256; ++step)
                q += dv * capacitance(b, trip + (step + .5) * dv);
            double scale = q / capacitance(b, trip);
            lo = fmin(lo, scale);
            hi = fmax(hi, scale);
        }
    }
    printf("Free discharge Q/C at trip %.3f–%.3f V, %.2f–%.2f mV per 1/256 of the time\n", lo, hi,
           lo * 1000 / 256, hi * 1000 / 256);
    assert(lo >= 1.2 && hi <= 2.1 &&
           "Recalculate spacing from free discharge across the new capacitance or trip range");
}

// A 10 pF node sees a 50 kΩ pull-up and a linear fade from 55 µA
// to zero in 240 ns. Its 500 ns time constant puts the minimum of
// V(t) = .55 + (2.75/.24)(t − .5) + (1.07 + 2.75 × .5/.24) exp(−2t)
// at 1.531 V. Both endpoints are above the falling threshold.
static void threshold_memory(void) {
    Board b = specimen(0);
    b.diode = (Circuit){3.3, 10, 0, .055};
    b.pull_up_kohm = 50;
    b.threshold = 1.55;
    b.physics.hysteresis = .3;
    b.physics.step = .00002;
    Light fade = {0};
    illuminate(&fade, (Span){0, .24, 1000, 0});
    ReferenceNode slow = {.volts = 1.62, .high = true}, fast = slow, foil = slow;
    Load up = pad_load(b, 2);
    evolve(&slow, b, &fade, up, .24);
    propagate(&fast, b, &fade, up, .24);
    b.diode.fixed_pf = 5; // plus 5 pF in the constant-capacitance model
    linear(&foil, b, &fade, up, .24);
    near(foil.volts, 1.778044745);
    assert(fabs(slow.volts - foil.volts) < 1e-6 && fabs(fast.volts - foil.volts) < 1e-6);
    assert(!slow.high && !fast.high && !foil.high &&
           "Remember a Schmitt crossing inside a light ramp even after the voltage turns back");
}

// Compare separate branch currents with the same pin described by
// its equivalent bias and conductance. The weak pulls remain connected
// while the high driver is supplying its full 5 mA.
static void divider(void) {
    Board b = specimen(0);
    b.diode = (Circuit){3.3, 10, 0, .055};
    b.pull_up_kohm = 40;
    b.pull_kohm = 50;
    b.physics.step = .00002;
    Light dark = {0};
    Load both = pad_load(b, 3);
    near(both.conductance, 45);
    near(both.bias, 3.3 * 25 / 45);
    ReferenceNode slow = {.volts = 3.3}, fast = slow;
    b.physics.nonlinear_pull = true;
    evolve(&slow, b, &dark, both, 8);
    propagate(&fast, b, &dark, both, 8);
    // 25(3.3 − V) = 20 V × 4.95/(3.3 + V).
    double balance = (sqrt(99 * 99 + 4 * 25 * 272.25) - 99) / 50;
    assert(fabs(slow.volts - balance) < 1e-8 && fabs(fast.volts - balance) < 1e-8 &&
           "Apply the voltage dependence to the lower branch with both pulls on");

    slow = fast = (ReferenceNode){0};
    b.physics.nonlinear_pull = false;
    Load driven = pad_load(b, 7);
    evolve(&slow, b, &dark, driven, .004);
    propagate(&fast, b, &dark, driven, .004);
    Node q = {0};
    advance(b.diode, &q, &dark, driven, .004);
    // The voltage stays below the 2.64 V knee for this entire step.
    double exact = (5000 + 25 * 3.3) / 45 * -expm1(-.004 * 45 / 10);
    assert(fabs(slow.volts - exact) < 1e-7 && fabs(fast.volts - exact) < 1e-7 &&
           fabs(voltage(b.diode, q) - exact) < 1e-7 &&
           "Apply the current limit to the output driver independently of the two pulls");
}

// Two memories with very different time constants. Keep the light history
// through strong recharge. The linear case has an exact solution: convolve
// the ramp and the remaining carrier exponential with the electrical RC.
static void driven_memory(void) {
    Board b = specimen(0);
    b.diode.fixed_pf = 10;
    b.diode.junction_scale = 0;
    b.physics.tail_us = .040;
    b.background = 25;
    const double t = .12, tau = b.physics.tail_us, rate = 5000;
    Light ramp = {0};
    illuminate(&ramp, (Span){0, t, 0, rate * t});
    Load driver = pad_load(b, 4);
    double rc = b.diode.fixed_pf / driver.conductance;
    double lag = exp(-t / tau), response = exp(-t / rc);
    for (int old = 0; old <= 2000; old += 2000) {
        ReferenceNode s = {.volts = b.diode.supply, .flux = old};
        propagate(&s, b, &ramp, driver, t);
        double tail = old + rate * tau;
        double light =
            rate * (t - (rc + tau) * (1 - response)) + tail * tau / (tau - rc) * (lag - response);
        double drop = b.background * (1 - response) + b.diode.sensitivity * light;
        near(s.volts, b.diode.supply - drop / driver.conductance);
        near(s.flux, rate * (t - tau) + tail * lag);
        assert(s.high && "Charge through the rising threshold while the source changes");
    }
}

// A kink in C(V) must not turn somebody else's clock tick into a GPIO
// edge. Deposit exactly the charge between 2.1 and 1.69 V, straddling
// two segments of the digitized plot. Move the comparator by 100 nV
// each way and cut the same physical interval in several places.
static void open_boundaries(void) {
    Board b = specimen(0);
    b.diode.fixed_pf = 3.2;
    b.diode.junction_scale = .92;
    double area =
        .1 * capacitance(b, 2.05) + .2 * capacitance(b, 1.90) + .11 * capacitance(b, 1.745);
    Light gap = {0};
    b.background = area / .61;
    for (int sign = -1; sign <= 1; sign += 2) {
        b.threshold = 1.69 + sign * .0000001;
        for (unsigned cut = 0; cut < 61; ++cut) {
            ReferenceNode s = {.volts = 2.1, .high = true};
            propagate(&s, b, &gap, pad_load(b, 0), cut * .01);
            propagate(&s, b, &gap, pad_load(b, 0), .61);
            near(s.volts, 1.69);
            assert(s.high == (sign < 0) && "Conserve charge across plot knots and clock edges");
        }
    }

    // Integrate the whole carrier response to a triangular pulse. Light
    // still in the optical pole at release has yet to reach the node.
    Light pulse = {0};
    illuminate(&pulse, (Span){0, .45, 0, 120});
    illuminate(&pulse, (Span){.45, .9, 120, 0});
    b.physics.tail_us = .04;
    double flux = 120 / .45 * .04 * pow(-expm1(-.45 / .04), 2);
    b.background = (area - b.diode.sensitivity * (54 - .04 * flux)) / .9;
    ReferenceNode s = {.volts = 2.1};
    propagate(&s, b, &pulse, pad_load(b, 0), .9);
    near(s.volts, 1.69);
    near(s.flux, flux);
}

// Compute V at an interior read without a comparator. Put the trip
// point on either side. A cached count or a rounded microvolt would
// turn two distinct observations into one.
static void marginal_read(void) {
    const Program p = {
        .block = {.t = {0, 45, 60, 105, 256, 270}, .pin = {4, 5, 1, 0, 0}, .stride = 2}};
    Pad x = {.board = specimen(0)};
    x.board.background = 1;
    for (unsigned mode = 0; mode < 5; ++mode) {
        Light light = {0};
        if (mode) {
            x.environment = (Disturbance){.ripple_ua = .8,
                                          .hz = 120,
                                          .phase = mode & 1 ? .5 : -.5};
            // Light starts on the rail and spans both the downward
            // pull and the open pin. The last carriers arrive after
            // the pulse. Compare the two signs of a lamp displacement.
            x.board.physics.tail_us = mode > 2 ? .04 : 0;
            illuminate(&light, (Span){.16, .27, 0, 62});
            illuminate(&light, (Span){.27, .71, 62, 0});
        }
        Pad ref = x;
        for (unsigned i = 0; i < PIN_WRITES; ++i) {
            pad_until(&ref, &light, p.block.t[i] / 240.);
            pad_load_at(&ref, p.block.pin[i]);
        }
        for (unsigned j = 0; j < PIN_READS; ++j) {
            pad_until(&ref, &light, (270 + 2 * j) / 240.);
            for (int sign = -1; sign <= 1; sign += 2) {
                Pad y = x;
                y.board.threshold = ref.state.volts + sign * 1e-7;
                Responses *table = responses(&y, 240);
                unsigned bits = read_pin(table, &y, &light, &p);
                assert(bits == (1u << (j + (sign < 0))) - 1 &&
                       "Recompute a comparator inside the margin, including light left at release");
                free(table);
            }
        }
    }
}

static void coupling(void) {
    Board b = specimen(0);
    b.physics.figure5 = false;
    for (unsigned mv = 0; mv <= 3300; mv += 11) {
        double v = mv / 1000.;
        double q = charge(b.diode, v) - charge(b.diode, 1.684);
        near(charged_voltage(b, 1.684, q), v);
        near(charged_voltage(b, v, -q), 1.684);
    }
    // Cross zero into the large forward capacitance and back. Equal
    // opposing edges cancel on a floating pin in darkness.
    for (unsigned mode = 0; mode < 3; ++mode) {
        b.physics.figure5 = mode == 1;
        b.physics.smooth_cap = mode == 2;
        double low = charged_voltage(b, .01, -.33);
        assert(low < 0);
        near(charged_voltage(b, low, .33), .01);
    }
    Light dark = {0};
    for (unsigned k = 0; k < 2; ++k) {
        // A 10 pF capacitor starts 9 mV clear. Isolate a 100 fC
        // impulse and a 10 mV reference step, respectively. Both can
        // flip the latch. Only the impulse changes the stored charge.
        Pad x = {.board = specimen(0),
                 .state = {.volts = 1.659, .high = true},
                 .environment.coupling = {.first_us = 1, .period_us = 10, .width_us = 3,
                                          .edge_fc = k ? 0 : -100, .level_mv = k ? 10 : 0}};
        x.board.diode.fixed_pf = 10;
        x.board.diode.junction_scale = 0;
        pad_until(&x, &dark, nextafter(1., 0));
        assert(x.state.high);
        pad_until(&x, &dark, 1.);
        pad_until(&x, &dark, 1.);
        near(x.state.volts, k ? 1.659 : 1.649);
        assert(!x.state.high && x.edges == 1 && "Apply an edge exactly once, including at a read");
        pad_until(&x, &dark, 1004.);
        near(x.state.volts, 1.659);
        assert(!x.state.high && x.edges == 202 && "Carry Schmitt history through equal opposing edges");
        pad_load_at(&x, 4);
        pad_until(&x, &dark, 1012.);
        pad_load_at(&x, 0);
        pad_until(&x, &dark, 1014.);
        assert(x.state.high);
        near(x.state.volts, k ? 3.3 : 3.31);
    }
}

// Give a second pad just the individual writes and reads. Carry light
// through gaps between programs, invalidate a deferred value with a short
// recharge and ask for the final analog state, even on identical reads.
static void apertures(void) {
    Light light = {0};
    for (unsigned j = 0; j < 90; j += 5) {
        double t = (315 * j + 295) / 240.;
        double peak = (j % 3 == 0) ? 1500 : 31;
        illuminate(&light, (Span){t, t + .03, 0, peak});
        illuminate(&light, (Span){t + .03, t + 1.55, peak, peak});
        illuminate(&light, (Span){t + 1.55, t + 1.60, peak, 0});
    }
    for (unsigned k = 0; k < 16; ++k) {
        Pad x = {.board = specimen(0),
                 .environment = {.trip_mv = 2, .seed = 53, .release_fc = -17}};
        x.board.background = 1;
        x.board.physics.tail_us = k & 1 ? .04 : 0;
        x.board.physics.smooth_cap = k & 2;
        if (k & 4) {
            x.environment.ripple_ua = .8;
            x.environment.hz = 120;
        }
        if (k & 8)
            x.environment.coupling = (Coupling){(270 + k) / 240., 7.911, 3.78, 165, -11};
        Responses *table = responses(&x, 240);
        Pad y = x;
        for (unsigned i = 0; i < 96; ++i) {
            Program p = {
                .start = 315 * i,
                .block = {.t = {0, 45, 60, 79, 256, 270}, .pin = {4, 5, 1, 0, 0}, .stride = 2}};
            if (i % 7 == 5)
                p.block.t[1] = 1;
            for (unsigned j = 0; j < PIN_WRITES; j++) {
                pad_until(&y, &light, (p.start + p.block.t[j]) / 240.);
                pad_load_at(&y, p.block.pin[j]);
            }
            unsigned mask = 0;
            for (unsigned j = 0; j < PIN_READS; j++) {
                pad_until(&y, &light, (p.start + 270 + 2 * j) / 240.);
                mask |= (unsigned)y.state.high << j;
            }
            assert(read_pin(table, &x, &light, &p) == mask &&
                   "Preserve every latch observation across a change in stimulus");
            near(x.state.flux, y.state.flux);
            assert(x.environment.seed == y.environment.seed && x.offset == y.offset);
            if (i % 4 == 3) {
                resolve(table, &x);
                near(x.state.volts, y.state.volts);
                assert(x.edges == y.edges && x.load == y.load && x.state.high == y.state.high &&
                       x.state.time == y.state.time);
            }
        }
        free(table);
    }
}

void check_circuit(void) {
    coupling();
    marginal_read();
    apertures();
    open_boundaries();
    driven_memory();
    divider();
    threshold_memory();
    free_discharge();
    floating_pin();
    whole_session_solver();
    recovery();
    sensitivity();
    limits();
    trajectory();
    phase();
}
