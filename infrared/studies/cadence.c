#include "pad.h"
#include "peer.h"
#include "phase.h"
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

// Three starts at the three nominal phases. No other visible flashes.
static void starts(void) {
    int x[100];
    for (int i = 0; i < 100; i++)
        x[i] = 9;
    Possibilities silent = phase_read(x, 100, 625, 3, 0, 18000, 1);
    assert(silent.feasible && silent.flash == 0xffffff && silent.blank == 0xffffff &&
           "An invisible start cannot establish that any data slot is empty");
    x[1] = x[34] = x[68] = 8;
    const unsigned mask[] = {0xdb, 0x92, 0};
    for (unsigned f = 1; f <= 3; f++) {
        Possibilities exact = phase_read(x, 100 * f / 3, 625, f, 0, 0, 1);
        Possibilities uncertain = phase_read(x, 100 * f / 3, 625, f, 0, 18000, 1);
        printf("%u starts: possible first-byte flashes %02x exact, %02x free\n", f,
               exact.flash & 255, uncertain.flash & 255);
        assert(exact.feasible && uncertain.feasible && (exact.blank & 255) == 255 &&
               (exact.flash & 255) == mask[f - 1] && (uncertain.flash & 255) &&
               "Check which bit phases the observed starts actually cover");
    }
    x[11] = -1;
    Possibilities missing = phase_read(x, 100, 625, 3, 0, 0, 1);
    assert(missing.feasible && missing.flash == 4 && missing.blank == 0xffffff &&
           "Keep both values of an erased data slot even with a known clock");
    x[2] = x[3] = 8;
    assert(!phase_read(x, 100, 625, 3, 0, 0, 1).feasible &&
           "Three consecutive drops fit neither one flash nor two at this spacing");
}

// Same reset and read schedule with either numerical method. For the
// independent voltage calculation select the same C(V) and load equations.
static int measure(InstrumentPad *p, const Light *l, unsigned gate, double step) {
    unsigned read = gate - 52;
    if (!step)
        return pad_code(p, l, read);
    Board b = ideal.board;
    b.diode = p->circuit;
    b.physics.step = step;
    b.threshold = 1.4; // specimen B
    ReferenceNode n = {.time = p->release, .volts = b.diode.supply, .high = true};
    evolve(&n, b, l, (Load){.background = p->pull.background},
           p->release + (read - p->first) / 240.);
    for (int k = 0; k < 10; k++) {
        evolve(&n, b, l, p->pull, p->release + (read + k) / 240.);
        if (!n.high)
            return k;
    }
    return 10;
}

static Emitter source(double power) {
    Emitter tx = koi6002ae.tx;
    tx.intensity = .001 * power; // 1 cm unobstructed ray
    return tx;
}

typedef struct {
    InstrumentPad *pad;
    unsigned gate;
    double power, step;
    int ceiling;
} Scan;

static bool visible(Scan s, Light *l, double offset) {
    l->count = 0;
    transmit(l, (Path){1, 1}, source(s.power), s.pad->release + offset / 240., (uint8_t[]){255}, 1);
    return measure(s.pad, l, s.gate, s.step) <= s.ceiling;
}

// Estimate the interval of flash onsets producing at least this drop.
// Screen for disconnected support on a coarse grid before refining edges.
static double width(InstrumentPad *p, unsigned gate, double power, int depth, double step) {
    Light l = {0};
    int quiet = measure(p, &l, gate, step);
    Scan s = {p, gate, power, step, quiet - depth};
    double a = INFINITY, b = -INFINITY;
    for (double t = -550; t <= gate; t += 4) {
        if (visible(s, &l, t)) {
            assert((!isfinite(b) || t - b == 4) && "Recheck connected support for this circuit");
            a = fmin(a, t);
            b = t;
        }
    }
    if (!isfinite(a))
        return 0;
    for (double d = 2; d > 1e-5; d *= .5) {
        if (visible(s, &l, a - d))
            a -= d;
        if (visible(s, &l, b + d))
            b += d;
    }
    return b - a;
}

// At fixed background, find the longest exposure strictly above a
// given quiet code. No knowledge of the input current inside the search.
static unsigned plateau(InstrumentPad *p, int q) {
    Light dark = {0};
    unsigned low = 219, high = 625;
    // q is the reading at full length, or an even higher target.
    while (high - low > 1) {
        unsigned mid = (low + high) / 2;
        if (measure(p, &dark, mid, 0) > q)
            low = mid;
        else
            high = mid;
    }
    return low > 219 ? low : 0;
}

static void windows(void) {
    InstrumentPad p;
    prepare_specimen(&p, 0);
    p.first = 44;
    p.release = 5;
    puts("gate    W minus gate (cycles), by incident power / count drop");
    puts("          4.5/1     9/1     9/2    18/2    18/3");
    const unsigned gates[] = {160, 200, 250, 375, 600, 625};
    for (unsigned i = 0; i < sizeof gates / sizeof *gates; i++) {
        unsigned g = gates[i];
        printf("%4u    %7.1f %7.1f %7.1f %7.1f %7.1f\n", g, width(&p, g, 4.5, 1, 0) - g,
               width(&p, g, 9, 1, 0) - g, width(&p, g, 9, 2, 0) - g, width(&p, g, 18, 2, 0) - g,
               width(&p, g, 18, 3, 0) - g);
    }
    prepare_specimen(&p, 1);
    p.first = 60;
    p.release = 5;
    Light dark = {0};
    // Find a quiet transition using no illuminated observations.
    unsigned g = plateau(&p, measure(&p, &dark, 625, 0));
    assert(g && "Bracket a quiet transition for the loaded specimen");
    for (unsigned j = g; j <= g + 1; j++) {
        int q = measure(&p, &dark, j, 0);
        double w = width(&p, j, 4.5, 1, 0);
        double v = width(&p, j, 4.5, 1, .00025);
        printf("B gate %u quiet %d width %.2f charge, %.2f voltage, coverage at fixed 625 "
               "%.1f%%\n",
               j, q, w, v, 100 * fmin(1, w / 625));
        assert(q == measure(&p, &dark, j, .00025) && fabs(w - v) < .5 &&
               "Resolve numerical disagreement near a quiet crossing before using its width");
    }
}

// Generate the observations independently of the inference. Supply a
// fixed-length window even when the transmitter clock changes.
enum { SAMPLES = 320, PHASES = 48 };
static unsigned record(int *x, unsigned g, double power, double scale, double onset,
                       uint32_t word) {
    InstrumentPad p;
    prepare_specimen(&p, 0);
    p.first = 44;
    Emitter tx = source(power);
    tx.baud /= scale;
    Light l = {0};
    uint8_t data[] = {word, word >> 8, word >> 16};
    transmit(&l, (Path){1, 1}, tx, onset / 240., data, 3);
    unsigned n = 0;
    for (unsigned c = 0; c < 62500; c += g) {
        assert(n < SAMPLES);
        p.release = c / 240.;
        x[n++] = pad_code(&p, &l, g - 52);
    }
    return n;
}

static bool includes(Possibilities v, uint32_t word) {
    return v.feasible && !(word & ~v.blank) && !(~word & ~v.flash & 0xffffff);
}

// Keep releases 625 cycles apart. Move the final pull and its ten
// reads together. Use the extra time for recharge. No flashes in tuning.
static void headroom(void) {
    InstrumentPad p;
    prepare_specimen(&p, 1);
    p.first = 60;
    p.release = 5;
    Light dark = {0};
    for (unsigned percent = 2; percent <= 5; percent += 3) {
        unsigned available = 0, stable[5] = {0}, covered[5] = {0};
        for (unsigned i = 1; i <= 20; i++) {
            double current = i * .05;
            p.pull.background = current;
            int q = measure(&p, &dark, 625, 0);
            unsigned g = plateau(&p, q);
            if (!g)
                continue;
            available++;
            // Also try observing the bright end of the excursion before
            // committing. The other columns see only the central condition.
            p.pull.background = current * (1 + .01 * percent);
            unsigned lengths[] = {625, g, g - g / 32, g - g / 16, plateau(&p, q)};
            for (unsigned j = 0; j < 5; j++) {
                unsigned h = lengths[j];
                if (!h)
                    continue;
                p.pull.background = current;
                int baseline = measure(&p, &dark, h, 0);
                bool same = true, all = true;
                for (int direction = -1; direction <= 1; direction++) {
                    p.pull.background = current * (1 + .01 * percent * direction);
                    same &= measure(&p, &dark, h, 0) == baseline;
                    all &= width(&p, h, 4.5, 1, 0) >= 625;
                }
                stable[j] += same;
                covered[j] += same && all;
            }
        }
        printf("B +/- %u%%, quiet transition on %u/20. Stable / also full coverage", percent,
               available);
        for (unsigned j = 0; j < 5; j++)
            printf("  %u/%u", stable[j], covered[j]);
        puts(" (full, edge, back off 1/32, 1/16, observed excursion)");
    }
}

// At 625 cycles, slot 27 falls exactly 90 readings after the start.
// Trace a small phase shift through two independent numerical methods.
static void coincidence(void) {
    InstrumentPad p;
    prepare_specimen(&p, 1);
    p.first = 60;
    Light dark = {0};
    unsigned edge = plateau(&p, measure(&p, &dark, 625, 0));
    assert(edge && "Choose an exposure with a reachable quiet transition");
    unsigned trim = edge - edge / 32;
    for (unsigned method = 0; method < 2; method++) {
        double step = method ? .00025 : 0;
        for (unsigned skew = 0; skew < 2; skew++) {
            Emitter tx = source(5);
            tx.baud /= skew ? .999999 : 1;
            int x[2][100], y[2][100];
            for (unsigned lit = 0; lit < 2; lit++) {
                Light l = {0};
                uint8_t data[] = {255, 255, lit ? 0xbf : 255};
                transmit(&l, (Path){1, 1}, tx, 488. / 240, data, 3);
                for (unsigned i = 0; i < 100; i++) {
                    p.release = i * 625. / 240;
                    x[lit][i] = measure(&p, &l, 625, step);
                    y[lit][i] = measure(&p, &l, trim, step);
                }
                Possibilities raw = phase_read(x[lit], 100, 625, 3, 0, 1, 1);
                Possibilities nominal = phase_read(x[lit], 100, 625, 3, 0, 0, 1);
                assert(nominal.feasible && !(nominal.flash & nominal.blank) &&
                       nominal.blank == ((lit && !skew) ? 0xbfffff : 0xffffff) &&
                       "Check the exact-clock implication against the visible starts");
                Possibilities tuned = phase_read(y[lit], 100, 625, 3, 0, 18000, 1);
                uint32_t word = lit ? 0xbfffff : 0xffffff;
                assert(includes(raw, word) && includes(tuned, word) &&
                       !(tuned.flash & tuned.blank) &&
                       "Keep both messages until the exposures distinguish them");
            }
            unsigned changed = 0, after = 0;
            for (int i = 0; i < 100; i++) {
                changed += x[0][i] != x[1][i];
                after += y[0][i] != y[1][i];
            }
            printf("%s %d ppm: changed gates %u at 625, %u at %u\n", method ? "voltage" : "charge",
                   -(int)skew, changed, after, trim);
            assert(changed == 1 - skew && after && "Check visibility at the quantization boundary");
        }
    }
}

static void repeatability(void) {
    int x[34];
    for (int i = 0; i < 34; i++)
        x[i] = 9;
    x[1] = x[2] = 8;
    Possibilities same = phase_read(x, 34, 625, 1, 0, 18000, 1);
    Possibilities mixed = phase_read(x, 34, 625, 1, 0, 18000, 3);
    assert(same.feasible && same.flash == 0 && same.blank == 255 && mixed.feasible &&
           mixed.flash == 255 && mixed.blank == 255 &&
           "Only infer continuous coverage from two hits of the same response");
    // At the shortest period, eight successive flashes can cover eight
    // samples spaced by 1875. The ninth is beyond the support interval.
    unsigned span = quiet_span(625, 3);
    assert(span == 27 && quiet_span(250, 3) == 9 && quiet_span(600, 1) == 4 &&
           !quiet_span(700, 3) && "Bound repeated exposures before estimating the quiet level");
    for (unsigned i = 0; i < span / 3; i++) {
        int offset_sixths = 3600 - (int)i * (12275 - 6 * 1875);
        assert((offset_sixths >= -3600) == (i + 1 < span / 3) &&
               "Allow a full run of eight affected readings of one bus phase");
    }
}

static void errors(void) {
    for (unsigned i = 0; i < 256; i++) {
        int x[SAMPLES];
        unsigned n = record(x, 375, 18, 1.006, 270 + i, i * 0x010101);
        for (unsigned j = 0; j < n; j++) {
            x[j] += (int)((j * 7 + i) % 3) - 1;
            if (x[j] < 0)
                x[j] = 0;
            if (x[j] > 10)
                x[j] = 10;
        }
        x[i % n] = -1;
        Possibilities v = phase_read(x, n, 375, 3, 1, 18000, 1);
        assert(includes(v, i * 0x010101) &&
               "Bounded count error and an erasure must preserve the transmitted bit values");
    }
}

typedef struct {
    unsigned unique, ambiguous, empty, excluded;
} Results;

static void add(Results *r, Possibilities v, uint32_t word) {
    if (!v.feasible)
        r->empty++;
    else if (!includes(v, word))
        r->excluded++;
    else if (v.flash & v.blank)
        r->ambiguous++;
    else
        r->unique++;
}

static void compare(uint32_t word, double power, unsigned error) {
    printf("word %06x, power %g, error %u. %u phases per column\n", word, power, error, PHASES);
    puts("gate  exact  1ppm  free -0.87% +0.87%  ambiguous  no-fit excluded (totals)");
    const unsigned gates[] = {600, 625, 624, 375, 250, 249, 200};
    for (unsigned j = 0; j < sizeof gates / sizeof *gates; j++) {
        unsigned g = gates[j];
        Results r[5] = {0};
        for (unsigned i = 0; i < PHASES; i++)
            for (int skew = 0; skew < 3; skew++) {
                int x[SAMPLES];
                double scale = (double[]){1, .9913, 1.0087}[skew];
                unsigned n = record(x, g, power, scale, 260 + g * (i + .5) / PHASES, word);
                Possibilities v = phase_read(x, n, g, 3, error, 18000, 1);
                add(&r[2 + skew], v, word);
                if (!skew) {
                    Possibilities u = phase_read(x, n, g, 3, error, 0, 1);
                    Possibilities near = phase_read(x, n, g, 3, error, 1, 1);
                    add(&r[1], near, word);
                    assert((!u.feasible || near.feasible) && (!near.feasible || v.feasible) &&
                           !(u.flash & ~near.flash) && !(u.blank & ~near.blank) &&
                           !(near.flash & ~v.flash) && !(near.blank & ~v.blank) &&
                           "Releasing a clock constraint must preserve every nominal possibility");
                    add(&r[0], u, word);
                }
            }
        unsigned ambiguous = 0, empty = 0, excluded = 0;
        for (unsigned i = 0; i < 5; i++) {
            ambiguous += r[i].ambiguous;
            empty += r[i].empty;
            excluded += r[i].excluded;
        }
        printf("%4u %6u %5u %5u %6u %6u %10u %7u %8u\n", g, r[0].unique, r[1].unique, r[2].unique,
               r[3].unique, r[4].unique, ambiguous, empty, excluded);
    }
}

void cadences(void) {
    starts();
    repeatability();
    windows();
    coincidence();
    headroom();
    errors();
    compare(0xffffff, 4.5, 0);
    compare(0x4af791, 4.5, 0);
    compare(0x4af791, 9, 0);
    compare(0x4af791, 18, 1);
}
