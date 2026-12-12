// Observer voltages never cross into the calibration or visibility calculation.
#include "headroom.h"
#include "pad.h"
#include "peer.h"
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    Board b;
    int cost;    // One quiet trial per request, including nominal loop overhead.
    double kick; // fC removed at pull onset
} Device;

static Device boundary_device(int unit, int mv, double background, bool alternate) {
    InstrumentPad p;
    prepare_specimen(&p, unit);
    Device d = {.b = {.diode = p.circuit,
                      .pull_kohm = 1000 / p.pull.conductance,
                      .threshold = (unit ? 1.4 : 1.65) + mv * .001,
                      .background = background}};
    if (alternate)
        d.b.physics = (Physics){.step = .001,
                                .figure5 = true,
                                .nonlinear_pull = true,
                                .bias_gain = true,
                                .tail_us = .035};
    return d;
}

// The alternate solver carries the diode's optical tail through recharge.
// Voltage itself starts at the rail in both calculations.
static double at_read(Device d, const Light *light, double release, double floating,
                      double pulled) {
    Board b = d.b;
    double onset = release + floating / 240., end = onset + pulled / 240.;
    Load down = {.background = b.background, .conductance = 1000 / b.pull_kohm};
    Load open = {.background = b.background};
    if (b.physics.step) {
        assert(!d.kick);
        ReferenceNode v = {.volts = 3.3, .high = true};
        evolve(&v, b, light, (Load){.conductance = INFINITY, .bias = 3.3}, release);
        evolve(&v, b, light, open, onset);
        evolve(&v, b, light, down, end);
        return v.volts;
    }
    Circuit c = b.diode;
    Node n = {.time = release, .charge = charge(c, 3.3)};
    advance(c, &n, light, open, onset);
    // A long calibration probe can drain the node before the pull.
    // Keep the same zero-volt clamp as advance() for a removing kick.
    assert(d.kick >= 0);
    n.charge = fmax(0, n.charge - d.kick * .001);
    advance(c, &n, light, down, end);
    return voltage(c, n);
}

static const Light dark;
static int quiet(void *ctx, int read, int pull) {
    Device *device = ctx;
    device->cost += read + 52;
    Device d = *device;
    assert(read >= pull + 28 && pull >= 7);
    int lo = 0, hi = 10;
    while (lo < hi) {
        int k = (lo + hi) / 2;
        if (at_read(d, &dark, 0, read - pull, pull + k) <= d.b.threshold)
            hi = k;
        else
            lo = k + 1;
    }
    return lo;
}

// Positive margin in mV relative to the decision on the ninth read.
// The signal entries use the best and second best gates at each phase,
// then take the least favorable phase separately for the two criteria.
typedef struct {
    double quiet, first, second;
    int misses, splits;
} Margin;
static Margin measure(Device d, Exposure s, Emitter tx, double power, int phases) {
    int f = s.read - s.pull, n = s.pull + 8;
    double base = at_read(d, &dark, 0, f, n);
    Margin m = {.quiet = 1000 * (base - d.b.threshold), .first = INFINITY, .second = INFINITY};
    tx.intensity = power * .001;
    Light l;
    for (int i = 0; i < phases; i++) {
        l.count = 0;
        double t = i * s.cadence / (240. * phases);
        Transmission burst = transmit(&l, (Path){1, 1}, tx, t, (uint8_t[]){255}, 1);
        double a = -m.quiet, b = a;
        double tail = d.b.physics.tail_us * 10;
        for (int j = 0; j * s.cadence / 240. < burst.last_pulse_end + tail; j++) {
            double v = 1000 * (d.b.threshold - at_read(d, &l, j * s.cadence / 240., f, n));
            if (v > a) {
                b = a;
                a = v;
            } else if (v > b)
                b = v;
        }
        m.first = fmin(a, m.first);
        m.second = fmin(b, m.second);
        m.misses += a < 0;
        m.splits += b >= 0;
    }
    return m;
}

// At high background, a three-tick change of float can cross
// several read boundaries. Hold the count and both brackets fixed.
static void bright(void) {
    Device d = boundary_device(1, 3, 25, false);
    assert(quiet(&d, 1499, 7) == 0 &&
           "Keep the node discharged when background crosses before the pull");
    Exposure chosen = place_reads(quiet, &d, 6);
    assert(chosen.read == 92 && chosen.pull == 23 &&
           "Re-evaluate the bright example after changing read placement");
    for (int i = 0; i < 4; i++) {
        Exposure s = {201, 92 + 3 * i, 23 - i, 0};
        Boundaries b = probe_boundaries(quiet, &d, s);
        Margin m = measure(d, s, koi6002ae.tx, 9, 128);
        assert(b.extra[1] == 0 && b.extra[2] == 3 &&
               "Compare timings indistinguishable by both quiet brackets");
        assert((i != 0 || m.misses == 128) && (i != 3 || m.splits == 128) &&
               "Keep optical evidence independent of a successful calibration");
        printf("B 25 uA R%d P%d quiet / first / second %.3f %.3f %.3f mV\n", s.read, s.pull,
               m.quiet, m.first, m.second);
    }
}

static void nearby(void) {
    for (int mv = 2; mv <= 3; mv++) {
        Device d = boundary_device(1, mv, .3, false);
        for (int mode = 0; mode <= 1; mode++) {
            Exposure s = place_reads(quiet, &d, 6 * mode);
            Boundaries b = probe_boundaries(quiet, &d, s);
            assert(s.reserve == (mode ? b.extra[1] : 0) &&
                   "Report only reserve measured by the search at its final pull");
            Margin m = measure(d, s, koi6002ae.tx, 9, 1024);
            printf("B +%d mV G=%d read=%d pull=%d quiet=9 edges=%d/%d margin %.3f %.3f %.3f mV "
                   "misses=%d splits=%d\n",
                   mv, s.cadence, s.read, s.pull, b.extra[1], b.extra[2], m.quiet, m.first,
                   m.second, m.misses, m.splits);
            assert(m.misses == (!mode && mv == 3 ? 1024 : 0) &&
                   "Recheck where the quiet crossing falls inside its count");
            if (mode)
                assert(m.quiet > 2 && m.second > 2 &&
                       "Check both sides of the split before choosing timing");
        }
    }
}

static void sweep(int unit, double bg, bool alternate, int divisor, double power, int phases) {
    int one = 0, two = 0, safe = 0, deep = 0, bracketed = 0;
    double worst = INFINITY;
    for (int mv = -16; mv <= 16; mv++) {
        Device d = boundary_device(unit, mv, bg, alternate);
        Exposure s = place_reads(quiet, &d, divisor);
        assert(s.pull && quiet(&d, s.read, s.pull) == 9);
        Boundaries b = probe_boundaries(quiet, &d, s);
        bracketed += b.extra[2] > 0;
        Margin m = measure(d, s, koi6002ae.tx, power, phases);
        one += m.first >= 0;
        two += m.second >= 0;
        safe += m.quiet > 2 && m.first >= 2;
        deep += m.quiet > 2 && m.second >= 2;
        worst = fmin(worst, fmin(m.quiet, m.first));
    }
    if (unit && bg == .3 && divisor == 6 && power == 9)
        assert(safe == 33 && "Check both electrical solvers before trusting the reserve");
    printf("%c %.2f %s divisor=%d %4.1f boundaries %2d visible %2d split %2d at 2 mV %2d/%2d worst "
           "%.3f mV\n",
           'A' + unit, bg, alternate ? "volts" : "charge", divisor, power, bracketed, one, two,
           safe, deep, worst);
}
// Sample one character on a local grid. The margin calculation gets
// neither the transmitted bits nor the clock or launch phase.
static void evidence(void) {
    Device d = boundary_device(1, 3, .3, false);
    Exposure s = place_reads(quiet, &d, 6);
    Boundaries b = probe_boundaries(quiet, &d, s);
    assert(s.cadence == 201 && s.read == 92 && s.pull == 61);
    for (int k = 1; k <= 5; k++)
        printf("depth %d extra %d retained %.4f\n", k, b.extra[k], retention(s, b, k, 60));
    // Each flash alone only establishes 201 ticks. Together they
    // establish at least floor(12*201 - 12725/6) = 291 ticks.
    int8_t pair[14] = {7, 7, 9, 9, 9, 9, 9, 9, 9, 9, 9, 7, 7, 9};
    Visibility v = visibility(pair, 14, 9, 201);
    assert(v.width[2] == 291 && v.width[3] == 0 &&
           "Include unknown bit period and round width down, never to nearest");
    pair[12] = -1;
    assert(visibility(pair, 14, 9, 201).width[2] == 201);
    // Observer alone gets the full plateau. For this schedule every
    // phase contains a gate illuminated throughout, so this is also
    // the limiting irradiance for one hit at all phases.
    double lo = 0, hi = 9;
    Emitter peak = koi6002ae.tx;
    assert((peak.width - (peak.rise + peak.fall) / 2) * 240 >= s.cadence + s.read + 8);
    Light flat;
    for (int i = 0; i < 24; i++) {
        flat.count = 0;
        double mid = (lo + hi) / 2;
        peak.intensity = mid * .001;
        transmit(&flat, (Path){1, 1}, peak, 0, (uint8_t[]){255}, 1);
        if (at_read(d, &flat, peak.rise, s.read - s.pull, s.pull + 8) > d.b.threshold)
            lo = mid;
        else
            hi = mid;
    }
    printf("observer full-plateau floor %.4f uW/cm2\n", hi);
    assert(!measure(d, s, peak, hi + .001, 256).misses &&
           measure(d, s, peak, lo - .001, 256).misses == 256 &&
           "Compare the plateau against independently shifted pulses");
    for (double power = 9; power <= 72; power *= 2) {
        Emitter tx = koi6002ae.tx;
        tx.intensity = power * .001;
        Light l;
        int split = 0, paired = 0, wide = 0, deep = 0, both = 0, nominal = 0, maxdepth = 0;
        int best_width = 0;
        for (int phase = 0; phase < 16; phase++) {
            // With full reset and disjoint supports an omitted slot
            // only restores quiet. Precompute the nine isolated slots.
            int8_t slot[9][100];
            memset(slot, 9, sizeof slot);
            for (int k = 0; k <= 8; k++) {
                l.count = 0;
                double start = (phase * s.cadence / 16.) / 240. + k * 1e6 / tx.baud;
                Transmission t = transmit(&l, (Path){1, 1}, tx, start, (uint8_t[]){255}, 1);
                for (int j = 0; j < 100; j++) {
                    double r = j * s.cadence / 240.;
                    if (r >= t.last_pulse_end || r + (s.read + 9) / 240. < start)
                        continue;
                    int code = 0;
                    while (code < 10 &&
                           at_read(d, &l, r, s.read - s.pull, s.pull + code) > d.b.threshold)
                        code++;
                    slot[k][j] = code;
                }
            }
            for (int byte = 0; byte < 256; byte++) {
                int8_t code[100];
                memcpy(code, slot[0], sizeof code);
                for (int k = 1; k <= 8; k++)
                    if (!(byte & (1 << (k - 1))))
                        for (int j = 0; j < 100; j++)
                            if (slot[k][j] < 9) {
                                assert(code[j] == 9);
                                code[j] = slot[k][j];
                            }
                Visibility w = visibility(code, 100, 9, s.cadence);
                int consecutive = 0;
                for (int j = 1; j < 100; j++)
                    if (code[j] < 9 && code[j - 1] < 9)
                        consecutive = 1;
                split += consecutive;
                paired += w.width[1] >= s.cadence;
                wide += w.width[1] > s.cadence;
                deep += w.width[2] >= s.cadence;
                both += w.width[2] > s.cadence;
                nominal++;
                if (w.width[2] > best_width)
                    best_width = w.width[2];
                for (int k = maxdepth + 1; k <= 9 && w.width[k] >= s.cadence; k++)
                    maxdepth = k;
            }
        }
        printf("visibility %.1f/%d split %d paired %d wide %d deep %d both %d max depth %d width2 "
               "%d\n",
               power, nominal, split, paired, wide, deep, both, maxdepth, best_width);
        assert(paired >= split && (power != 18 || (deep && both)) &&
               "A split always provides a full cadence of evidence");
        for (int depth = 1; depth <= maxdepth; depth++) {
            double fraction = retention(s, b, depth, 60);
            Margin m = measure(d, s, tx, power * fraction, 256);
            assert(power * fraction >= hi && !m.misses &&
                   "Verify each inferred fade allowance on fresh arrival phases");
        }
    }
}
// With zero background a change of float duration cannot change the
// quiet trajectory. The entire pull is indexed by one integer crossing.
static void dark_twins(void) {
    Device a = boundary_device(0, -2, 0, false), b = boundary_device(0, -1, 0, false);
    for (int i = 7; i <= 121; i++)
        assert(quiet(&a, 149, i) == quiet(&b, 149, i) &&
               "Check integer pull ages before declaring two dark nodes equivalent");
    Exposure s = place_reads(quiet, &a, 6);
    Boundaries bounds = probe_boundaries(quiet, &a, s);
    assert(!bounds.extra[1] && retention(s, bounds, 2, 60) == 1 &&
           "Without a float reference leave the charge margin unknown");
    Exposure longer = {240, 188, s.pull, 0};
    for (int i = 0; i <= 1; i++) {
        Device d = i ? b : a;
        Margin m = measure(d, s, koi6002ae.tx, 4.5, 256);
        Margin n = measure(d, longer, koi6002ae.tx, 4.5, 256);
        printf("A dark %+.0f mV pull %d misses at 201/240 %d/%d, margin %.3f/%.3f mV\n",
               (d.b.threshold - 1.65) * 1000, s.pull, m.misses, n.misses, m.first, n.first);
        assert(m.misses == (i ? 0 : 256) && !n.misses &&
               "Compare dark-equivalent thresholds on the same weak flash");
    }
}

// Change the sampling instant relative to the analog trajectory.
// Bisection in ticks, keeping the electrical actions fixed.
static double slack(Device d, Exposure s, double power) {
    double lo = 0, hi = 1;
    Light l = {0};
    Emitter tx = koi6002ae.tx;
    tx.intensity = power * .001;
    transmit(&l, (Path){1, 1}, tx, 0, (uint8_t[]){255}, 1);
    double f = s.read - s.pull, n = s.pull + 8;
    double plateau = (tx.width - (tx.rise + tx.fall) / 2) * 240;
    assert(plateau >= s.cadence + s.read + 9 &&
           "Use a full phase sweep unless the plateau covers every phase");
    for (int i = 0; i < 24; i++) {
        double shift = (lo + hi) / 2;
        bool high = at_read(d, &dark, 0, f, n + shift) > d.b.threshold;
        bool low = at_read(d, &l, tx.rise, f, n - shift) <= d.b.threshold;
        if (high && low)
            lo = shift;
        else
            hi = shift;
    }
    return lo;
}

static void timing(void) {
    for (int mv = 2; mv <= 3; mv++) {
        Device d = boundary_device(1, mv, .3, false);
        for (int mode = 0; mode <= 1; mode++) {
            Exposure s = place_reads(quiet, &d, 6 * mode);
            double dt = slack(d, s, 9);
            Part narrow = koi6002ae;
            pulse_limit(&narrow, -1);
            Margin m = measure(d, s, narrow.tx, 9, 256);
            printf(
                "B +%d mV %s symmetric time %.4f cycles %.3f ns, short pulse misses %d splits %d\n",
                mv, mode ? "placed" : "fixed", dt, dt * 1000 / 240, m.misses, m.splits);
        }
    }
}

static void scale(void) {
    // Express two independent noise scales as charge. No distribution
    // for pad timing, threshold motion or charge injection is assumed.
    Device d = boundary_device(1, 3, .3, false);
    Exposure s = place_reads(quiet, &d, 6);
    double pf = d.b.diode.fixed_pf + 4.45; // visual curve at 3.3 V
    double kt = 1.380649e-23 * 300;
    double photo = .3 + .045 * 9;
    double q = photo * (s.read + 8) / 240.;
    printf("300 K reset %.4f fC, %.4f mV, shot %.4f fC, background per tick %.3f fC\n",
           sqrt(kt * pf * 1e18), sqrt(kt / pf * 1e18), sqrt(1.602176634e-19 * q * 1e18),
           .3 * 1000 / 240);
    Boundaries b = probe_boundaries(quiet, &d, s);
    assert(b.extra[1] == 48 && b.extra[2] == 342 && retention(s, b, 2, 60) < .464 &&
           "Check the electrical bound against both float transitions");
    double low = b.extra[1] * .3 * 1000 / 240, high = (b.extra[1] + 3) * .3 * 1000 / 240;
    printf("B +3 mV quiet charge %.2f..%.2f fC\n", low, high);
    // Same charge step with two correlations to the calibration.
    for (int kick = 0; kick <= 80; kick += 20) {
        Device moved = d;
        moved.kick = kick;
        Exposure retuned = place_reads(quiet, &moved, 6);
        Margin shared = measure(moved, retuned, koi6002ae.tx, 9, 64);
        Margin changed = measure(moved, s, koi6002ae.tx, 9, 64);
        printf("%d fC shared %.3f/%.3f, after tune %.3f/%.3f mV\n", kick, shared.quiet,
               shared.first, changed.quiet, changed.first);
    }
}
// Allow the steady current to change after tuning. Monotonicity makes
// the bright extreme hardest for quiet and the dim extreme hardest for
// activity. Also require the original quiet code at both endpoints.
static void drift(void) {
    for (int mode = 0; mode < 2; mode++) {
        int ticks = 0, fewest = 1000000;
        int stable[4] = {0}, visible[4] = {0};
        for (int mv = -16; mv <= 16; mv++) {
            Device d = boundary_device(1, mv, .3, false);
            Exposure s = place_reads(quiet, &d, mode ? 6 : 0);
            if (d.cost > ticks)
                ticks = d.cost;
            if (d.cost < fewest)
                fewest = d.cost;
            for (int i = 0; i < 4; i++) {
                double amount = (double[]){.02, .05, .10, .20}[i];
                Device low = d, high = d;
                low.b.background *= 1 - amount;
                high.b.background *= 1 + amount;
                if (quiet(&low, s.read, s.pull) != 9 || quiet(&high, s.read, s.pull) != 9)
                    continue;
                stable[i]++;
                Margin m = measure(low, s, koi6002ae.tx, 9, 32);
                visible[i] += m.first >= 0;
            }
        }
        printf("placement %d %.2f..%.2f us, drift 2/5/10/20%% stable and visible", mode,
               fewest / 240., ticks / 240.);
        for (int i = 0; i < 4; i++)
            printf(" %d/%d", stable[i], visible[i]);
        puts("");
    }
}

static void streams(void) {
    uint8_t wire[32];
    for (unsigned i = 0; i < sizeof wire; i++)
        wire[i] = 97 * i;
    for (double power = 4.5; power <= 18; power *= 2)
        for (int mode = 0; mode < 2; mode++) {
            int complete = 0;
            BurstScore score = {0};
            for (int mv = -16; mv <= 16; mv++) {
                Device d = boundary_device(1, mv, .3, false);
                Exposure s = place_reads(quiet, &d, mode ? 6 : 0);
                InstrumentPad p;
                prepare_specimen(&p, 1);
                p.threshold = charge(p.circuit, d.b.threshold);
                use_joint(&p, s.cadence);
                p.read = s.read;
                p.first = s.pull;
                p.reader.quiet = quiet(&d, s.read, s.pull);
                unsigned before = score.right;
                score_burst(&score, &p, koi6002ae.tx, wire, sizeof wire, power, .17, true);
                complete += score.right - before == sizeof wire;
            }
            assert(!score.wrong && !score.phantom && (!mode || complete == 33) &&
                   "Check framing and visibility across the nearby circuit sweep");
            printf("stream %.1f %s complete %d/33 correct %u wrong %u unmatched %u refused %u\n",
                   power, mode ? "placed" : "fixed", complete, score.right, score.wrong,
                   score.phantom, score.rejected);
        }
}

void electrical_margin(bool expanded) {
    streams();
    bright();
    nearby();
    drift();
    dark_twins();
    timing();
    scale();
    evidence();
    if (!expanded)
        return;
    fflush(stdout);
    for (int p = 0; p <= 2; p++) {
        double power = 4.5 * (1 << p);
        for (int k = 0; k < 4; k++)
            sweep(1, .3, false, (int[]){0, 4, 6, 10}[k], power, 64);
    }
    for (int k = 0; k < 2; k++) {
        int divisor = k * 6;
        sweep(0, 0, false, divisor, 9, 32);
        sweep(0, .3, false, divisor, 9, 32);
        sweep(1, .1, false, divisor, 9, 32);
        sweep(1, 1, false, divisor, 9, 32);
        sweep(1, .3, true, divisor, 9, 32);
    }
}
