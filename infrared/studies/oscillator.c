// Can the pin reset itself? The input drives an inverted open-drain
// output through a delay. The pull-up remains on throughout. Only the
// observer needs a clock in the free-running case. The control rounds
// feedback transitions to an 80 MHz grid.
#include "peer.h"
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

enum { EDGES = 24, ALIGN = 24, PHASES = 64 };
typedef struct {
    Circuit c;
    double pull, sink, low, high, delay;
    bool synchronized;
} Loop;
typedef struct {
    double rise[EDGES], fall[EDGES];
} Train;

// Currents here give a monotone ramp under each load. Step past
// the transition and bisect the last step in continuous time.
static void cross(Loop b, Node *n, const Light *l, Load load, bool up) {
    double trip = charge(b.c, up ? b.high : b.low);
    double dt = up ? .001 : .000005;
    assert((n->charge < trip) == up);
    for (int i = 0; i < 2000; i++) {
        Node a = *n;
        advance(b.c, n, l, load, a.time + dt);
        if ((n->charge < trip) == up)
            continue;
        while (n->time - a.time > 1e-9) {
            Node mid = a;
            advance(b.c, &mid, l, load, (a.time + n->time) / 2);
            if ((mid.charge < trip) == up)
                a = mid;
            else
                *n = mid;
        }
        return;
    }
    assert(false && "Restrict the phase experiment to ramps that reach both thresholds");
}

static double action(Loop b, double time) {
    return (b.synchronized ? ceil(time * 80) / 80 : time) + b.delay;
}

static Train run(Loop b, const Light *l) {
    Load up = {0, b.c.supply, 1000 / b.pull, 0};
    double g = up.conductance + 1e6 / b.sink;
    Load down = {0, up.bias * up.conductance / g, g, 0};
    Node n = {0};
    Train t;
    for (int i = -2; i < EDGES; i++) {
        cross(b, &n, l, up, true);
        if (i >= 0)
            t.rise[i] = n.time;
        advance(b.c, &n, l, up, action(b, n.time));
        cross(b, &n, l, down, false);
        if (i >= 0)
            t.fall[i] = n.time;
        advance(b.c, &n, l, down, action(b, n.time));
    }
    assert(!n.clipped);
    return t;
}

// A quiet rising edge at clock time t appears in bin ceil(t).
// For any earlier edge i and later edge j the elapsed time must
// lie strictly between y[j]-y[i] +/- 1. Intersect period bounds.
// Allow each quiet period to deviate by e/32 ticks from a common
// unknown period. No reference run or oscillator phase is supplied.
static bool excludes_quiet(const int y[EDGES], int e, bool gap) {
    int lo = 0, ld = 1, hi = 100000, hd = 1;
    for (int j = 1; j < EDGES; j++)
        for (int i = 0; i < j; i++) {
            if (gap && ((i >= 8 && i < 16) || (j >= 8 && j < 16)))
                continue;
            int d = j - i, a = 32 * (y[j] - y[i] - 1) - d * e, b = 32 * (y[j] - y[i] + 1) + d * e;
            if (a * ld > lo * d) {
                lo = a;
                ld = d;
            }
            if (b * hd < hi * d) {
                hi = b;
                hd = d;
            }
        }
    return lo * hd >= hi * ld;
}

static void sample(const Train *t, int y[EDGES], double origin) {
    for (int i = 0; i < EDGES; i++) {
        y[i] = (int)ceil(t->rise[i] * 240 - origin);
    }
}

// Ten one-cycle reads around each expected rise. A coarse lock gives
// the first rise to one tick and the period to half a tick (or better).
// The two spacings alternate if twice the estimated period is odd.
enum { READS = 10 };
typedef struct {
    int at[EDGES];
    unsigned bits[EDGES];
} Poll;

static Poll poll_train(const Train *t, int twice, double origin) {
    Poll p = {0};
    for (int i = 0; i < EDGES; i++) {
        p.at[i] = i * twice / 2 - 4;
        for (int j = 0; j < READS; j++) {
            double time = (origin + p.at[i] + j) / 240;
            assert((!i || time > t->fall[i - 1]) && (i + 1 == EDGES || time < t->rise[i + 1]) &&
                   "Revisit coarse lock before assigning one cycle per group");
            if (time >= t->rise[i] && time < t->fall[i])
                p.bits[i] |= 1u << j;
        }
    }
    return p;
}

// Subtract the proposed period times the cycle index. A constant
// high interval can explain all reads iff the smallest interval
// containing every folded high sample contains no folded low.
static bool fits(const Poll *p, int num, int den, bool use_empty, int slack) {
    int left = 100000, right = -100000;
    for (int i = 0; i < EDGES; i++) {
        if (!p->bits[i])
            continue;
        int a = p->at[i] * den - i * num;
        for (unsigned bits = p->bits[i]; bits; bits >>= 1, a += den)
            if (bits & 1) {
                if (a < left)
                    left = a;
                if (a > right)
                    right = a;
            }
    }
    // With +/- 1/(2 scale) ticks of independent read-time uncertainty
    // a low excludes the proposed period only if even its entire range
    // lies between the closest possible positions of the extreme highs.
    left += slack;
    right -= slack;
    if (left > right)
        return true;
    for (int i = 0; i < EDGES; i++) {
        if (!use_empty && !p->bits[i])
            continue;
        int a = p->at[i] * den - i * num;
        if (a > right || a + (READS - 1) * den < left)
            continue;
        for (int j = 0; j < READS; j++, a += den)
            if (a >= left && a <= right && !(p->bits[i] & (1u << j)))
                return false;
    }
    return true;
}

// Every change in ordering is a rational period with denominator
// <= EDGES-1. Visit the mediant of each successive Farey pair.
// A tie cannot rescue a fit since opposite values cannot coincide.
// With sample uncertainty, search in quarter ticks. The competing
// high/low boundaries move by one quarter tick relative to each other,
// so this scaling gives the same denominator bound.
static bool excludes_periodic(const Poll *p, int whole, bool use_empty, bool jitter) {
    int scale = jitter ? 4 : 1;
    int a = 0, b = 1, c = 1, d = EDGES - 1;
    for (;;) {
        int den = b + d;
        for (int k = (whole - 1) * scale; k < (whole + 1) * scale; k++)
            if (fits(p, k * den + a + c, den * scale, use_empty, jitter ? den : 0))
                return false;
        if (c == d)
            return true;
        int m = (EDGES - 1 + b) / d;
        int u = m * c - a, v = m * d - b;
        a = c;
        b = d;
        c = u;
        d = v;
    }
}

// With a constant capacitor and no light the only memory of a trip
// is the voltage reached while the delayed switch is still pending.
static void verify_loop(Loop b) {
    b.c.fixed_pf = 8;
    b.c.junction_scale = 0;
    double up = 1000 / b.pull, down = up + 1e6 / b.sink;
    double v = b.c.supply, floor_v = v * up / down;
    double rise_tau = b.c.fixed_pf / up, fall_tau = b.c.fixed_pf / down;
    double peak = v - (v - b.high) * exp(-b.delay / rise_tau);
    double trough = floor_v + (b.low - floor_v) * exp(-b.delay / fall_tau);
    double high = b.delay + fall_tau * log((peak - floor_v) / (b.low - floor_v));
    double low = b.delay + rise_tau * log((v - trough) / (v - b.high));
    Train t = run(b, &(Light){0});
    for (int i = 1; i < EDGES; i++)
        assert(fabs(t.fall[i] - t.rise[i] - high) < 1e-6 &&
               fabs(t.rise[i] - t.fall[i - 1] - low) < 1e-6 &&
               "Check both feedback delays and the parallel pull against the exact RC times");
}

// A high at the same offset in groups zero and two forces a high
// there in group one for every constant period and pulse width.
static void verify_poll(void) {
    Poll p = {0};
    for (int i = 0; i < EDGES; i++) {
        p.at[i] = 75 * i;
        p.bits[i] = 1u << 4;
    }
    assert(!excludes_periodic(&p, 75, true, false));
    p.bits[1] = 0;
    assert(excludes_periodic(&p, 75, true, false) && !excludes_periodic(&p, 75, false, false) &&
           "Preserve all-low observations and distinguish them from missing read groups");
    assert(!excludes_periodic(&p, 75, true, true) &&
           "At a sampling boundary even a small independent time error can change one level");
}

static void measure(Loop b, double power) {
    Light l = {0};
    Train q = run(b, &l);
    double period = q.rise[1] - q.rise[0];
    int twice = (int)lround(period * 480), whole = (twice + 1) / 2;
    int sparse = 0, full = 0, robust = 0;
    double least = INFINITY, most = 0, longest = 0, shortest = INFINITY;
    int exact = 0, gap = 0, tolerant = 0;
    Emitter tx = koi6002ae.tx;
    tx.intensity = power * .001;
    for (int i = 0; i < ALIGN; i++) {
        double start = q.rise[7] + period * (i + .5) / ALIGN;
        l.count = 0;
        Transmission f = transmit(&l, (Path){1, 1}, tx, start, (uint8_t[]){255}, 1);
        Train t = run(b, &l);
        assert(t.rise[7] < start && t.rise[16] > f.last_pulse_end);
        double shift = t.rise[EDGES - 1] - q.rise[EDGES - 1];
        least = fmin(least, shift);
        most = fmax(most, shift);
        for (int j = 1; j < EDGES; j++) {
            longest = fmax(longest, t.rise[j] - t.rise[j - 1] - period);
            shortest = fmin(shortest, t.fall[j] - t.rise[j]);
        }
        for (int j = 0; j < PHASES; j++) {
            int y[EDGES];
            double phi = (j + .5) / PHASES;
            double origin = q.rise[0] * 240 + phi;
            if (!i) {
                Poll quiet = poll_train(&q, twice, origin);
                assert(!excludes_periodic(&quiet, whole, true, false) &&
                       "A constant train must fit its own sampled levels");
            }
            Poll p = poll_train(&t, twice, origin);
            bool without = excludes_periodic(&p, whole, false, false);
            bool with = excludes_periodic(&p, whole, true, false);
            bool sturdy = excludes_periodic(&p, whole, true, true);
            assert((with || (!without && !sturdy)) &&
                   "Loosening clock bounds or dropping lows cannot create evidence");
            robust += sturdy;
            sparse += without;
            full += with;
            sample(&q, y, origin);
            assert(!excludes_quiet(y, 0, false) &&
                   "Check integration before interpreting phase shifts");
            sample(&t, y, origin);
            bool hit = excludes_quiet(y, 0, false);
            bool skip = excludes_quiet(y, 0, true);
            bool margin = excludes_quiet(y, 1, false);
            assert((hit || (!skip && !margin)) && "Discarding evidence cannot improve separation");
            exact += hit;
            gap += skip;
            tolerant += margin;
        }
    }
    printf("%s %4.1f ns %3.0f ohm %7.3f ticks high >= %6.3f ns %6.3f power: "
           "max period change %.3f ns, final %.3f..%.3f ns, "
           "edges/all gap margin %4d %4d %4d, reads/nonempty all margin %4d %4d %4d of %d\n",
           b.synchronized ? "sync" : "free", b.delay * 1000, b.sink, period * 240, shortest * 1000,
           power, longest * 1000, least * 1000, most * 1000, exact, gap, tolerant, sparse, full,
           robust, PHASES * ALIGN);
}

void oscillator(void) {
    Loop a = {{3.3, 2, 1, .055}, 45, 18, 1.55, 1.75, .005, false};
    verify_loop(a);
    verify_poll();
    for (double x = 1.125; x <= 9; x *= 2)
        measure(a, x);
    a.synchronized = true;
    measure(a, 2.25);
    measure(a, 9);
    a.synchronized = false;
    a.delay = .002;
    measure(a, 2.25);
    a.delay = .01;
    measure(a, 2.25);
    a.sink = 100;
    measure(a, 2.25);
}
