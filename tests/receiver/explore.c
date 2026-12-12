#include "envelope.h"
#include "pad.h"
#include "peer.h"
#include "world.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int read_gate(InstrumentPad *p, Ray *ray) {
    double now = p->release;
    for (;;) {
        double end = fmin(p->next, boundary(ray, now));
        bool last = end == p->next;
        int byte = sample_pad(p, incident(ray, &(Ray){0}, now, end), false);
        if (last)
            return byte;
        now = end;
    }
}

static void setup(InstrumentPad *p, int unit) {
    prepare_pad(p, 1, .055, 0);
    if (unit) {
        p->circuit.fixed_pf = 4;
        p->circuit.sensitivity = .045;
        p->pull.conductance = 1000. / 37;
        p->pull.background = .3;
        p->full = charge(p->circuit, 3.3);
        p->threshold = charge(p->circuit, 1.4);
    }
}

static void settle(InstrumentPad *p, int unit, bool busy) {
    setup(p, unit);
    Light l = {0};
    if (busy)
        transmit(&l, (Path){5, 1}, koi6002ae.tx, 0, (uint8_t[3]){0}, 3);
    Ray r = {&l, 0};
    while (!p->reader.quiet && p->gates < 100)
        read_gate(p, &r);
    assert(p->reader.quiet && "Check whether the observed crossing fits the pull range");
}

// Follow both sides of the reset, including the part of a ramp during
// the pull. Offset is relative to the midpoint of the unread interval.
typedef struct {
    int left, right;
} Pair;
static Pair split(InstrumentPad *p, double power, double offset) {
    double t = p->release + 2.4 + offset - .8625;
    Light l = {.count = 3,
               .spans = {{t, t + .05, 0, power},
                         {t + .05, t + 1.675, power, power},
                         {t + 1.675, t + 1.775, power, 0}}};
    Ray ray = {&l, 0};
    read_gate(p, &ray);
    int a = p->reader.quiet - p->last.code;
    read_gate(p, &ray);
    return (Pair){a, p->reader.quiet - p->last.code};
}

typedef struct {
    int unit, min_sum, max_sum, min_peak;
    double power, both, clipped, worst;
    double left_edge[10], right_edge[10];
    bool csv;
} Map;

// Refine observed transitions to sub-ns brackets. Equal adjacent endpoints
// can still hide two changes inside a coarse cell.
static void scan(InstrumentPad *p, Map *m, double a, Pair x, double b, Pair y) {
    if ((x.left != y.left || x.right != y.right) && b - a > .00025) {
        double mid = (a + b) / 2;
        Pair z = split(p, m->power, mid);
        scan(p, m, a, x, mid, z);
        scan(p, m, mid, z, b, y);
        return;
    }
    for (int k = 1; k <= 9; k++) {
        if (x.left >= k)
            m->left_edge[k] = b;
        if (x.right >= k && isnan(m->right_edge[k]))
            m->right_edge[k] = a;
    }
    int sum = x.left + x.right;
    if (sum < m->min_sum)
        m->min_sum = sum;
    if (sum > m->max_sum)
        m->max_sum = sum;
    int peak = x.left > x.right ? x.left : x.right;
    if (peak < m->min_peak)
        m->min_peak = peak;
    if (peak == p->reader.quiet)
        m->clipped += b - a;
    else if (x.left > 0 && x.right > 0) {
        m->both += b - a;
        double estimate = .75 * (x.right - x.left) / sum;
        m->worst = fmax(m->worst, fmax(fabs(a - estimate), fabs(b - estimate)));
    }
    if (m->csv)
        printf("%d,%.4f,%.6f,%.6f,%d,%d\n", m->unit, m->power, a, b, x.left, x.right);
}

static void map(bool csv) {
    if (csv)
        puts("unit,power,from_us,to_us,left,right");
    else
        puts("unit power min/max sum, worst peak, two uncensored %, clipped %, max split error ns");
    for (int u = 0; u < 2; u++) {
        InstrumentPad p, busy;
        settle(&p, u, false);
        settle(&busy, u, true);
        assert(busy.first == p.first && busy.reader.quiet == p.reader.quiet &&
               "Recheck calibration on consecutive flashes");
        if (!csv)
            printf("  active calibration %u gates, first %u quiet %d\n", busy.gates, busy.first,
                   busy.reader.quiet);
        for (int i = 0; i <= 24; i++) {
            double power = 9 * exp2(i / 4.);
            Map m = {.unit = u, .power = power, .min_sum = 20, .min_peak = 10, .csv = csv};
            for (int k = 1; k <= 9; k++)
                m.left_edge[k] = m.right_edge[k] = NAN;
            Pair x = split(&p, power, -1.25);
            for (int k = 1; k <= 80; k++) {
                double b = k / 32. - 1.25;
                Pair y = split(&p, power, b);
                scan(&p, &m, b - 1. / 32, x, b, y);
                x = y;
            }
            if (!csv && i % 4 == 0) {
                double worst = 0;
                for (int k = 1; k <= 9; k++)
                    if (isfinite(m.left_edge[k]) && isfinite(m.right_edge[k]))
                        worst = fmax(worst, 500 * fabs(m.left_edge[k] + m.right_edge[k]));
                printf("mirror %.1f ns ", worst);
            }
            if (!csv && i % 4 == 0)
                printf("  %d %4.0f %2d..%2d %2d %5.1f %5.1f %6.1f\n", u, power, m.min_sum,
                       m.max_sum, m.min_peak, 40 * m.both, 40 * m.clipped,
                       m.both ? m.worst * 1000 : -1);
        }
    }
}

// Desktop prefix study. Only the observer knows the start, rate or data.
static void prefix(double power, double delay) {
    InstrumentPad p;
    settle(&p, 0, true);
    Light l = {0};
    uint8_t wire[] = {0x91, 0xff, 0, 0xb6};
    Emitter tx = koi6002ae.tx;
    tx.baud *= 1.006;
    tx.intensity = power * .001;
    double start = p.release + 10 + delay;
    transmit(&l, (Path){1, 1}, tx, start, wire, sizeof(wire));
    Ray r = {&l, 0};
    Sample x[160];
    unsigned n = 0;
    for (int i = 1; i <= 4; i++) {
        while (p.next <= start + i * 1e7 / tx.baud) {
            read_gate(&p, &r);
            assert(n < 160);
            x[n++] = p.last;
        }
        Envelope v = explain(x, n, 2.30, 1.70, 1.);
        if (!v.fits) {
            printf("%g +%g %d: outside response family\n", power, delay, i);
            continue;
        }
        printf("%g +%g %d: clock span %.1f ns, gain %.2f..%.2f, first %02x unknown %02x\n", power,
               delay, i, 1000 * (v.max_bit - v.min_bit), v.min_gain, v.max_gain, v.can_skip,
               v.can_skip & v.can_flash);
    }
}

// A repeated start leaves the same level set at an unknown displacement
// from the optical origin. Enclose each edge by two neighboring samples.
// Pair differences eliminate the displacement AND the absolute phase.
typedef struct {
    double low, high;
} Interval;
typedef struct {
    Interval bounds, edge[136][2][10];
    unsigned count;
} Beat;

static void constrain(Beat *b, Sample *x, unsigned n, int quiet) {
    unsigned i = b->count++;
    for (int k = 1; k <= quiet; k++) {
        unsigned first = n, last = 0;
        for (unsigned j = 1; j + 1 < n; j++)
            if (quiet - x[j].code >= k) {
                if (first == n)
                    first = j;
                last = j;
            }
        if (first == n)
            continue;
        b->edge[i][0][k] = (Interval){x[first - 1].center, x[first].center};
        b->edge[i][1][k] = (Interval){x[last].center, x[last + 1].center};
        for (unsigned j = 0; j < i; j++)
            for (unsigned side = 0; side < 2; side++) {
                Interval a = b->edge[i][side][k], prior = b->edge[j][side][k];
                if (!prior.high)
                    continue;
                b->bounds.low = fmax(b->bounds.low, (a.low - prior.high) / (i - j));
                b->bounds.high = fmin(b->bounds.high, (a.high - prior.low) / (i - j));
            }
    }
}

// The online reader identifies the start. The observer checks ordering
// separately. Only observed groups steer the next reset.
static void beats(int unit, double period, double power, bool walk, bool sparse) {
    InstrumentPad p;
    settle(&p, unit, true);
    Light l = {0};
    uint8_t wire[136];
    for (unsigned j = 0; j < sizeof(wire); j++)
        wire[j] = sparse ? 255 : (uint8_t)(j * 67);
    Emitter tx = koi6002ae.tx;
    tx.baud = 1e7 / period;
    tx.intensity = .001 * power;
    Transmission t = transmit(&l, (Path){1, 1}, tx, p.release + 12.313, wire, sizeof(wire));
    Ray ray = {&l, 0};
    Beat b = {.bounds = {0, INFINITY}};
    Sample x[6] = {0};
    unsigned countdown = 0, bytes = 0;
    printf("%s unit %d period %.5f power %g %s, bit span (ns)", sparse ? "isolated" : "payload",
           unit, period, power, walk ? "walk" : "fixed");
    while (p.next < t.end) {
        unsigned prior = p.reader.starts;
        int decoded = read_gate(&p, &ray);
        if (p.reader.starts != prior)
            countdown = 3;
        for (unsigned i = 1; i < 6; i++)
            x[i - 1] = x[i];
        x[5] = p.last;
        if (countdown && !--countdown) {
            assert(b.count < 136);
            constrain(&b, x, 6, p.reader.quiet);
            if (b.count == 4 || b.count == 16 || b.count == 64 || b.count == 136)
                printf(" %.5g", 100 * (b.bounds.high - b.bounds.low));
        }
        if (decoded != G5_LISTEN) {
            assert(bytes < 136 && decoded == wire[bytes] &&
                   "Check recognition before interpreting start times");
            bytes++;
            if (walk) {
                // Grant a configurable additional high hold AFTER an event.
                // Relative to a 600-cycle gate, 229 is coprime to 600.
                p.release += 229. / 240;
                p.next += 229. / 240;
            }
        }
    }
    puts("");
    assert(
        b.count == 136 && bytes == 136 && b.bounds.low <= period + 1e-8 &&
        period <= b.bounds.high + 1e-8 &&
        "Check contiguous starts and invariant, connected level sets before projecting the clock");
}

static void clocks(void) {
    for (unsigned i = 0; i < 2; i++)
        for (unsigned walk = 0; walk < 2; walk++) {
            beats(i, 87.5, 18, walk, true);
            beats(i, 1e7 / 115200, 18, walk, false);
            beats(i, 1e7 / 115200, 288, walk, false);
        }
}

// Identical observation budgets with and without a gap. Erasing a
// complete slot must leave both values feasible even after later starts.
static void erasure(void) {
    InstrumentPad p;
    settle(&p, 0, false);
    Light l = {0};
    uint8_t wire[] = {0x4c, 0xb9};
    double start = p.release + 13;
    Transmission t = transmit(&l, (Path){sqrt(200), 1}, koi6002ae.tx, start, wire, 2);
    Ray r = {&l, 0};
    Sample x[80];
    unsigned n = 0;
    int first = G5_LISTEN;
    while (p.next <= t.end) {
        p.missed = fabs(p.release + 1.15 - (start + .8625 + 5e6 / 115200)) < 3;
        int got = read_gate(&p, &r);
        if (first == G5_LISTEN)
            first = got;
        assert(n < 80);
        x[n++] = p.last;
    }
    assert(first == REFUSE && "Reject a frame containing an unobserved data slot");
    Envelope gap = explain(x, n, 2.3, 1.7, 1.);
    assert((gap.can_flash & gap.can_skip & 16) && "A missed slot must admit both bit values");
    for (unsigned j = 0; j < n; j++)
        x[j].missing = false;
    Envelope seen = explain(x, n, 2.3, 1.7, 1.);
    assert(seen.can_skip == wire[0] && seen.can_flash == 255 - wire[0] &&
           "Recheck timing and gain before attributing the ambiguity to an erasure");
}

static void dim(double power) {
    InstrumentPad p;
    settle(&p, 0, false);
    uint8_t data[136];
    for (unsigned i = 0; i < 136; i++)
        data[i] = i * 97;
    double start = p.release + 16;
    Light l = {0};
    Transmission t = transmit(&l, (Path){sqrt(3600 / power), 1}, koi6002ae.tx, start, data, 136);
    Ray r = {&l, 0};
    unsigned right = 0, wrong = 0, phantom = 0;
    while (p.next < t.end + 100) {
        int got = read_gate(&p, &r);
        if (got < 0)
            continue;
        double pos = (p.release - start) * 115200 / 1e7;
        int i = (int)lround(pos) - 1;
        if (i < 0 || i >= 136 || fabs(pos - i - 1) * 1e7 / 115200 > 20)
            phantom++;
        else if (got == data[i])
            right++;
        else
            wrong++;
    }
    printf("stream %.1f: %u correct %u wrong %u phantom %u refused out of %u starts\n", power,
           right, wrong, phantom, p.reader.rejected, p.reader.starts);
}

void explore(bool csv) {
    map(csv);
    if (csv)
        return;
    equality();
    erasure();
    for (int i = 0; i <= 4; i++)
        dim(4.5 * exp2(i / 2.));
    clocks();
    prefix(9, .3);
    prefix(18, .3);
    prefix(36, .3);
}
