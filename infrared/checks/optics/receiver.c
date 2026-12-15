#include "node.h"
#include "peer.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const Path facing = {5, 1};
static const Clock nominal = {115200, 0, false};
static const Circuit diode = {3.3, 2, 1, .055};
static const Load floating = {0}, drive = {.bias = 3.3, .conductance = INFINITY};

typedef struct {
    Frontend front;
    Serial serial;
    unsigned count;
    uint8_t wire[184];
    double first;
} Observation;

// Drain immediately at each stop sample. Splitting the same illumination
// into smaller intervals must not change the observations.
static Observation observe(const Light *light, Detector d, Clock clock, double ready, double dc,
                           double step) {
    Observation out = {0};
    Ray ray = {light, 0}, other = {0};
    out.front = settled(dc);
    if (!light->count)
        return out;
    double until = light->spans[light->count - 1].end + 110;
    for (double now = 0; now < until;) {
        double end = fmin(until, fmin(boundary(&ray, now), now + step));
        if (out.serial.active)
            end = fmin(end, out.serial.stop);
        Span s = incident(&ray, &other, now, end);

        Pulse p = detect(&out.front, d, s, (Recovery){.mute_until = ready});
        if (p.end > p.start)
            edge(&out.serial, clock, p);
        latch(&out.serial, end);
        int byte = read_data(&out.serial);
        if (byte != -1) {
            assert(out.count < sizeof(out.wire));
            if (!out.count)
                out.first = end;
            out.wire[out.count++] = byte;
        }
        now = end;
    }
    return out;
}

static void close_to(double actual, double expected) {
    assert(fabs(actual - expected) < 1e-8);
}

static void electrical(void) {
    const double bit = 1e6 / nominal.baud;
    Serial s = {0};
    for (unsigned i = 0; i < 3; i++) {
        double t = i * 10 * bit;
        edge(&s, nominal, (Pulse){t, t + 1});
        if (i)
            edge(&s, nominal, (Pulse){t + bit, t + bit + 1});
        latch(&s, t + 9 * bit);
        if (!i)
            assert(!s.full);
        latch(&s, t + 10 * bit);
    }
    assert((s.overrun && s.overruns == 1 && read_data(&s) == 0xff) &&
           "Preserve the unread RDR byte and block reception until overrun clears");
    edge(&s, nominal, (Pulse){300, 301});
    edge(&s, nominal, (Pulse){300 + 9 * bit, 301 + 9 * bit});
    latch(&s, 390);
    assert(s.framing && !s.full && s.data == 0xff);
    edge(&s, nominal, (Pulse){400, 401});
    assert(!s.active && read_data(&s) == -1);
    edge(&s, nominal, (Pulse){500, 501});
    latch(&s, 590);
    assert(read_data(&s) == 0xff);

    Frontend f = {0};
    Detector d = {4, 2, false};
    Pulse p = detect(&f, d, (Span){0, 1, 0, 8}, (Recovery){0});
    close_to(p.start, .5);
    close_to(p.end, 2.5);
    detect(&f, d, (Span){1, 2, 0, 8}, (Recovery){0});
    assert(f.edges == 1 && f.blanked == 1);
    detect(&f, d, (Span){2, 3, 0, 500001}, (Recovery){0});
    assert(f.overload);
}

static void relaxation(void) {
    Detector d = {9, 2.2, false};
    Recovery ramp = recovery(100, 100, 200, 5);
    Recovery hard = recovery(100, 100, 200, INFINITY);
    // At 200 us the threshold is 27. A constant 27 crosses there
    // regardless of subdivision. A weaker pulse still has to wait.
    for (int pieces = 1; pieces <= 13; pieces++) {
        Frontend f = {0};
        for (int i = 0; i < pieces; i++) {
            Span s = {190 + i * 20. / pieces, 190 + (i + 1) * 20. / pieces, 27, 27};
            Pulse p = detect(&f, d, s, ramp);
            if (p.end)
                close_to(p.start, 200);
        }
        assert(f.edges == 1 && "Solve the crossing against the changing threshold");
    }
    Frontend f = {0};
    assert(!detect(&f, d, (Span){90, 92, 144, 144}, ramp).end);
    assert(!detect(&f, d, (Span){200, 202, 12, 12}, ramp).end);
    assert(detect(&f, d, (Span){210, 212, 144, 144}, ramp).end);
    assert(!detect(&f, d, (Span){220, 222, 0, 144}, hard).end);
    assert(detect(&f, d, (Span){300, 302, 0, 9}, hard).end);
    // Extinction may precede the stop bit by more than all of recovery.
    close_to(recovery(100, 15, 60, INFINITY).mute_until, 100);
}

static void serial(void) {
    const uint8_t probe = 0x56;
    Light light = {0};
    Emitter tx = hsdl.tx;
    tx.rise = tx.fall = 0;
    transmit(&light, facing, tx, 1, &probe, 1);
    const unsigned slots[] = {0, 1, 4, 6, 8};
    assert(light.count == 5);
    for (unsigned i = 0; i < 5; i++) {
        close_to(light.spans[i].start, 1 + slots[i] * 1e6 / 115200);
        close_to(light.spans[i].from, 320);
    }
    Detector d = {8.1, 2, false};
    Observation r = observe(&light, d, nominal, 0, 0, 50);
    assert(r.count == 1 && r.wire[0] == probe);
    close_to(r.first, 1 + 9.5e6 / 115200);
    light.spans[1].from = light.spans[1].to = 1;
    r = observe(&light, d, nominal, 0, 0, 50);
    assert(r.count == 1 && r.wire[0] == 0x57);
    illuminate(&light, (Span){79, 80, 10, 10});
    r = observe(&light, d, nominal, 0, 0, 50);
    assert(!r.count && r.serial.errors == 1);

    light.count = 0;
    transmit(&light, facing, hsdl.tx, 80, &probe, 1);
    assert(observe(&light, d, nominal, hsdl.recovery, 0, 50).wire[0] == probe);
    assert(observe(&light, d, nominal, koi6002a.recovery, 0, 50).front.edges == 3 &&
           "Suppress RXD crossings during the configured recovery interval");
    assert(koi6002a.tx.rise == .02 && koi6002a.tx.fall == .02 && koi6002a.limits.short_tx == 1.6 &&
           koi6002a.limits.long_tx == 1.9 && koi6002a.limits.rise == .6 &&
           koi6002a.limits.fall == .6 &&
           "Use the ordinary A's own pulse range and edge times from the 2011 sheet");
    uint8_t all[128];
    Part parts[] = {koi6002a, koi6002ae, koi6713bt};
    for (unsigned j = 0; j < sizeof(parts) / sizeof(*parts); j++) {
        for (int width = -1; width <= 1; width++) {
            Part part = parts[j];
            d.rxd_width = width ? pulse_limit(&part, width) : 2.2;
            for (int sign = -1; sign <= 1; sign += 2) {
                tx = part.tx;
                tx.baud *= 1 + sign * .0087;
                Clock rx = {115200 * (1 - sign * .0087), .21, true};
                for (unsigned base = 0; base < 256; base += sizeof(all)) {
                    for (unsigned i = 0; i < sizeof(all); i++)
                        all[i] = base + i;
                    light.count = 0;
                    transmit(&light, facing, tx, 0, all, sizeof(all));
                    r = observe(&light, d, rx, 0, 0, 50);
                    assert(!r.serial.errors && r.count == sizeof(all) &&
                           !memcmp(r.wire, all, sizeof(all)));
                }
            }
        }
    }
}

static Observation dense_train(Emitter tx, Detector d, double dc, double step) {
    Light light = {0};
    uint8_t bytes[24] = {0};
    transmit(&light, (Path){10, .1}, tx, 0, bytes, sizeof(bytes));
    return observe(&light, d, nominal, 0, dc, step);
}

static Observation dense(double peak, Detector d, double dc, double step) {
    return dense_train((Emitter){115200, 1.41, .4, .4, peak}, d, dc, step);
}

static void sensitivity(Part part, Detector d) {
    if (part.limits.short_tx) {
        // Hold FWHM, peak and charge fixed. Compare a full-ramp reading
        // of the maximum edge times with IrPHY's 10-90 percent convention.
        pulse_limit(&part, -1);
        part.tx.intensity = part.high;
        for (int i = 0; i < 2; i++) {
            Emitter tx = part.tx;
            if (i) {
                tx.rise /= .8;
                tx.fall /= .8;
            }
            Observation o = dense_train(tx, d, 490, .2);
            assert(o.count == 24 && o.front.edges == 216 && !memcmp(o.wire, (uint8_t[24]){0}, 24) &&
                   "Recheck minimum signal on short pulses under both ramp conventions");
        }
    }
    // Use the specified levels as probes, independently of the chosen
    // switching point. The lower limit is specific to the HSDL sheet.
    if (isfinite(part.low))
        assert(!dense(part.low, d, 0, 50).front.edges);
    for (int i = 0; i < 2; i++) {
        double peak = i ? 500000 : part.high;
        Observation dark = dense(peak, d, 0, 50);
        Observation sun = dense(peak, d, 490, .2);
        assert(dark.count == 24 && !dark.front.overload && dark.front.edges == 216);
        assert(sun.count == 24 && sun.front.edges == 216 && !sun.front.overload);
        for (unsigned j = 0; j < 24; j++)
            assert(!sun.wire[j] && !dark.wire[j]);
        close_to(sun.first, dark.first);
    }
}

static void lamp(void) {
    const double rate = 120, period = 1e6 / rate;
    for (unsigned i = 0; i < 2; ++i) {
        double peak = i ? 80 : 24.5;
        Frontend f = settled_lamp(490, peak, rate, .63);
        Frontend start = f;
        Detector d = {FILTER_DECISION, 2.2, true};
        for (unsigned j = 0; j < 8192; ++j) {
            double a = 2 * acos(-1.) / 8192, dt = period / 8192;
            Span s = {j * dt, (j + 1) * dt, peak * sin(.63 + a * j), peak * sin(.63 + a * (j + 1))};
            detect(&f, d, s, (Recovery){0});
        }
        assert(fabs(f.fast - start.fast) < 1e-5 && fabs(f.slow - start.slow) < 1e-5 &&
               "Initialize both detector poles to their steady periodic response");
        assert(f.edges == i &&
               "At 120 Hz about 8% of the lamp amplitude reaches the 4.5 µW/cm² decision");
    }
}

static void ambient(void) {
    lamp();
    // IrPHY table 8 total RMS is about 1.05 nA at the example detector.
    assert(fabs(noise_rms(490) * 17.2 - 1.05) < .02);
    assert(noise_rms(490) > noise_rms(0));
    Detector ideal = {8.1, 2, false}, ac = {4.05, 2, true};
    for (unsigned i = 0; i <= 10; i++)
        assert(!dense(5, ideal, i, 50).front.edges &&
               "Reject settled background before comparing pulse contrast");
    assert(dense(5, (Detector){2, 2, false}, 0, 50).count == 24);
    // Bound changes under a constant signed perturbation of the decision
    // level. This is a sensitivity check, not a random noise process.
    double shift = 3 * noise_rms(490);
    Detector easier = ac, harder = ac;
    easier.decision -= shift;
    harder.decision += shift;
    assert(dense(8.1, harder, 490, 50).count == 24);
    assert(!dense(1, easier, 490, 50).front.edges);
    assert(dense(5, easier, 490, 50).front.edges > dense(5, harder, 490, 50).front.edges);
    // Same change as the G5 ramp at 0.045 µA per µW/cm². No peer.
    // The filtered peer hypothesis can itself mistake a step for a start.
    Detector filtered = {FILTER_DECISION, 2, true};
    double duration = 160e6 / nominal.baud;
    for (int abrupt = 0; abrupt <= 1; abrupt++) {
        Light l = {0};
        illuminate(&l, (Span){0, duration, abrupt ? 9 : 0, 9});
        Observation r = observe(&l, filtered, nominal, 0, 490, 20);
        assert(r.count == (unsigned)abrupt && (!abrupt || r.wire[0] == 0xff) &&
               "Compare the same change in illumination at two rates before assuming DC rejection");
    }
    // At-port square wave. Its orientation and amplitude after window
    // loss are independent of the overhead stimulus in IrPHY A.1.
    for (int khz = 20; khz <= 200; khz += 20) {
        Frontend mod = settled(490);
        for (int i = 0; i < 200; i++) {
            double level = i % 2 ? .3 : 0;
            detect(&mod, ac, (Span){500. * i / khz, 500. * (i + 1) / khz, level, level},
                   (Recovery){0});
        }
        assert(!mod.edges);
    }
    // Filter response peaks within a constant segment. A DC step can
    // trigger once. After settling, no more edges appear without contrast.
    Frontend f = {0};
    Pulse p = detect(&f, ac, (Span){0, 5000, 490, 490}, (Recovery){0});
    assert(p.start > 0 && p.start < 1);
    detect(&f, ac, (Span){5000, 6000, 490, 490}, (Recovery){0});
    assert(f.edges == 1);
    Frontend split = {0};
    double first = 0;
    for (int i = 0; i < 6000; i++) {
        Pulse part = detect(&split, ac, (Span){i, i + 1, 490, 490}, (Recovery){0});
        if (part.end)
            first = part.start;
    }
    assert(split.edges == 1 && fabs(first - p.start) < 1e-6);
}

static void geometry(void) {
    Path path = displaced(5, .51, 1);
    assert(irradiance(path, 8) > 315 && irradiance(path, 8) < 316);
    close_to(irradiance(displaced(5, 0, .5), 8), 160);
    Light a = {0}, b = {0};
    illuminate(&a, (Span){0, 2, 0, 8});
    illuminate(&b, (Span){1, 3, 4, 0});
    Ray x = {&a, 0}, y = {&b, 0};
    Span sum = incident(&x, &y, 1, 2);
    close_to(sum.from, 8);
    close_to(sum.to, 10);
    assert(boundary(&x, 2) == INFINITY && boundary(&y, 2) == 3);
}
// A G46 stimulus, conditional on optical output while enabled. The F1
// rank code gives no conversion from gate time to absolute light.
static void stick(Light *light, double intensity, bool rail, bool gate, uint8_t wire) {
    double width = 3e6 / (16 * 115200);
    Emitter tx = {115200, width, .4, .4, rail && gate ? intensity : 0};
    light->count = 0;
    transmit(light, facing, tx, 1000, &wire, 1);
}

static double exposure(const Light *light) {
    double sum = 0;
    for (unsigned i = 0; i < light->count; i++) {
        Span s = light->spans[i];
        sum += (s.end - s.start) * (s.from + s.to) / 2;
    }
    return sum;
}

// Diagnostic that knows the first pulse time. Check its effect on the pad,
// then carry the same charge through the rest of the message.
static void first_pulse(const Light *light, Circuit c, double start, double expected) {
    Node n = {0};
    advance(c, &n, light, drive, start);
    advance(c, &n, light, floating, start + 3);
    close_to(charge(c, c.supply) - n.charge, expected);
    advance(c, &n, light, floating, start + 700);
    assert(n.clipped && voltage(c, n) == 0);
}

// F1 Fig. 2, visual estimates at 10 nm intervals from 880 through 1040 nm.
// Fraction of the plotted energy below an imagined sharp detector cutoff.
// The real receiver need not have a sharp cutoff anywhere.
static double fraction(unsigned cutoff_nm) {
    const double spectrum[] = {0,   .08, .17, .33, .6,  .86, 1,   .9, .66,
                               .43, .26, .18, .13, .09, .06, .03, 0};
    double total = 0, kept = 0;
    for (unsigned i = 1; i < sizeof(spectrum) / sizeof(*spectrum); i++) {
        double area = (spectrum[i - 1] + spectrum[i]) * 5;
        total += area;
        if (880 + 10 * i <= cutoff_nm)
            kept += area;
    }
    return kept / total;
}

static void spectrum(void) {
    for (unsigned cutoff = 900; cutoff <= 940; cutoff += 20) {
        double response = fraction(cutoff);
        printf("F1 through %u nm: %.1f%% of plotted area, conditional thresholds %.2f / %.2f mW/sr "
               "at 5 cm.\n",
               cutoff, 100 * response, required_intensity(facing, hsdl.high, response),
               required_intensity(facing, koi6002a.high, response));
    }
}

static void outbound(Part part) {
    Light light;
    double need = required_intensity(facing, part.high, .1);
    close_to(need, part.high / 4);
    assert(isinf(required_intensity(facing, part.high, 0)));
    close_to(required_intensity((Path){10, .5}, part.high, .1), 8 * need);
    stick(&light, need, false, true, 0x56);
    assert(!light.count);
    stick(&light, need, true, false, 0x56);
    assert(!light.count);
    Detector d = {part.high, 2, false};
    for (unsigned k = 0; k <= 100; k++) {
        double response = k * .01;
        stick(&light, 2.1 * response, true, true, 0x56);
        if (!k) {
            assert(!light.count);
            continue;
        }
        Observation r = observe(&light, d, nominal, 0, 0, 50);
        if (84 * response >= part.high)
            assert(r.count == 1 && r.wire[0] == 0x56);
        else
            assert(!r.front.edges && !r.count);
    }
    stick(&light, 2.1 * fraction(900), true, true, 0x56);
    assert(!observe(&light, d, nominal, 0, 0, 50).front.edges);
    stick(&light, 2.1 * fraction(920), true, true, 0x56);
    assert(observe(&light, d, nominal, 0, 0, 50).wire[0] == 0x56);
    stick(&light, 2.1, true, true, 0x56);
    Circuit other = diode;
    other.sensitivity = .060;
    first_pulse(&light, other, 1000, 84 * .060 * 3e6 / (16 * 115200));
    close_to(exposure(&light) / 84 / (1e7 / 115200), .09375);
    stick(&light, 2.1, true, true, 0);
    close_to(exposure(&light) / 84 / (1e7 / 115200), .16875);
}

void check_circuit(void);
void check_integrators(void);
int main(void) {
    // The end of a falling ramp is exactly dark, even when subdivided
    // at a gate boundary whose time has a large absolute offset.
    Light ramp = {.count = 1, .spans = {{40001, 40001.1, 1.64, 0}}};
    Span tail = incident(&(Ray){&ramp, 0}, &(Ray){0}, 40001.05, 40001.1);
    assert(tail.to == 0 && "Blend the ramp endpoints to avoid negative light at the end");
    check_circuit();
    check_integrators();
    electrical();
    relaxation();
    serial();
    geometry();
    ambient();
    assert(hsdl.low == 1 && hsdl.high == 8.1 && isnan(koi6002a.low) && koi6002a.high == 9);
    sensitivity(hsdl, (Detector){1.1, 1, false});
    sensitivity(hsdl, (Detector){4.05, 2, true});
    sensitivity(hsdl, (Detector){8.1, 4, false});
    sensitivity(koi6002a, (Detector){FILTER_DECISION, 2, true});
    sensitivity(koi6002a, (Detector){9, 4, false});
    spectrum();
    outbound(hsdl);
    outbound(koi6002a);
    sensitivity(koi6002ae, (Detector){9, 2.2, false});
    sensitivity(koi6713bt, (Detector){FILTER_DECISION, 2.2, true});
    outbound(koi6002ae);
    outbound(koi6713bt);
    puts("Optical limits, RXD, serial errors, overlapping light and ambient response passed.");
}
