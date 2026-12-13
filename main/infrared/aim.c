// Calibrate the whole circuit, including the bus and the pad. Only this
// file chooses the loads and delays. The same sampler answers each query
// and acquires the reply. See the measurement chapter for the tradeoffs.
#include "radio.h"

enum {
    TARGET = 5,      // retain headroom for an earlier crossing
    NOMINAL = 309,   // ~1.29 us per bank
    DELAY_TEST = 72, // additional loop iterations in the timing probe
    NO_SOLUTION = 100
};

typedef struct {
    Probe probe;
    void *ctx;
    Receiver best;
    // Time in cycles scaled by DELAY_TEST to retain the fractional estimate.
    int price, base;
    int cost;
} Search;

typedef struct {
    int mean, low, high, period;
} Reading;

static Reading ask(Search *s, Exposure gate)
{
    uint16_t w[IR_CAL];
    s->probe(s->ctx, gate, w);
    int sum = 0, lo = IR_READS, hi = 0;
    unsigned total = 0;
    // Two sightings about half a bit apart. The later crossing measures
    // quiet even if the other question caught an isolated flash.
    for (int i = 2; i < IR_CAL; ++i) {
        total += (w[i] - w[i - 1]) & IR_STAMP;
        if (i < 6) continue;
        int q = w[i] >> 12, other = w[i - 4] >> 12;
        if (q < other) q = other;
        if (q < lo) lo = q;
        if (q > hi) hi = q;
        sum += q;
    }
    return (Reading){(sum + 2) / 4, lo, hi, (total + 4) / 8};
}

static int distance(int d) { return d < 0 ? -d : d; }

static void consider(Search *s, Exposure e, Reading r)
{
    if (r.low < 3 || r.high > 7 || r.period < 240 || r.period > 420) return;
    // Prefer quiet counts that repeat, then a bank near the middle
    // of the optical pulse. A falling pull trades contrast for stability.
    int cost = distance(TARGET - r.mean) * 4 + (r.high - r.low) * 5;
    cost += distance(r.period - 312) / 30;
    if (e.finish == DOWN) {
        cost += 10;
        cost += distance(e.after - 4);
    } else {
        if (e.after < 12) cost += 16;
        if (e.stride > 1) cost += 2;
        if (e.start == DOWN) {
            // How strongly does a tiny increase of the initial pull
            // advance the crossing? Reject nearly flat readings.
            Exposure test = e;
            test.before += 3;
            int allowance = e.finish == BOTH ? 10 : 8 + 7 * e.stride;
            if (s->price >= DELAY_TEST * 3 / 2) allowance += allowance / 2;
            test.after -= allowance;
            if (test.after < 1 || ask(s, test).mean < 2) return;
        }
    }
    if (cost < s->cost) {
        s->best = (Receiver){e, r.period, r.mean, r.high - r.low};
        s->cost = cost;
    }
}

static void center(Search *s, Exposure e, Reading r)
{
    // Changing only the last delay moves the read head along the same
    // voltage trajectory. While clipped, search for the crossing.
    int lo = 1, hi = e.after + (e.start == OPEN ? 112 : 64);
    for (int i = 0; i < 9; i++) {
        consider(s, e, r);
        int q = r.mean;
        if (q == TARGET) break;
        if (q > TARGET)
            lo = e.after + 1;
        else
            hi = e.after - 1;
        if (lo > hi) break;
        int next = e.after + (q - TARGET) * e.stride;
        if (q == 8 || q == 0 || next < lo || next > hi) next = (lo + hi) / 2;
        e.after = next;
        r = ask(s, e);
    }
    // Preserve the location of the fifth read as the aperture widens.
    if (e.start == DOWN && e.finish == OPEN && e.after >= 60 && s->cost > 2) {
        e.stride = 3;
        e.after -= 10;
        r = ask(s, e);
        consider(s, e, r);
        if (s->cost > 2 && s->price < DELAY_TEST * 3 / 2) {
            e.stride = 5;
            e.after -= 10;
            r = ask(s, e);
            consider(s, e, r);
        }
    }
}

static int loops(Search *s, int cadence)
{
    int n = (cadence * DELAY_TEST - s->base) / s->price;
    return n < 16 ? 16 : n;
}

// Trade time on the initial load against time on the lighter one.
// With DOWN, a longer pull brings the crossing forward. With UP it
// pushes the crossing back. Hold the length of the bank fixed here.
static void balance(Search *s, Exposure base)
{
    int lo = 1, hi = (base.finish == OPEN ? base.after : base.during) - 1;
    while (lo <= hi) {
        int change = lo + (hi - lo) / 2;
        Exposure e = base;
        if (e.middle == UP)
            e.during += change;
        else
            e.before += change;
        if (e.finish == OPEN)
            e.after -= change;
        else
            e.during -= change;
        Reading r = ask(s, e);
        if ((r.mean > TARGET) == (base.start == DOWN))
            lo = change + 1;
        else
            hi = change - 1;
        if ((r.mean > 0 && r.mean < IR_READS) || lo > hi) {
            center(s, e, r);
            return;
        }
    }
}

bool ir_aim(Receiver *rx, Probe probe, void *context)
{
    Search s = {.probe = probe, .ctx = context, .cost = NO_SOLUTION};
    // The difference prices the delay instruction. The intercept includes
    // recharge, bookkeeping, branch cost and register transactions.
    int a = ask(&s, (Exposure){OPEN, OPEN, OPEN, 1, 1, 10, 1}).period;
    int b = ask(&s, (Exposure){OPEN, OPEN, OPEN, 1, 1, 10 + DELAY_TEST, 1}).period;
    if (b <= a || b - a > 4 * DELAY_TEST) return false;
    s.price = b - a;
    s.base = DELAY_TEST * a - 12 * s.price;
    int n = loops(&s, NOMINAL);
    Exposure open = {OPEN, OPEN, OPEN, 1, 1, n - 2, 1};
    Reading r = ask(&s, open);
    center(&s, open, r);
    // Let ambient discharge the node if it can. If already low, oppose
    // the background for the first part of the exposure.
    if (s.cost > 2 && r.mean == 0) {
        balance(&s, (Exposure){UP, UP, OPEN, 1, 1, n - 2, 1});
        if (s.cost > 4) balance(&s, (Exposure){UP, OPEN, OPEN, 1, 1, n - 2, 1});
    }
    // In the dark, remove some charge early. BOTH is useful where the
    // opposing pulls still discharge the node near the input threshold.
    if (s.cost > 2 && r.mean == IR_READS) {
        balance(&s, (Exposure){DOWN, OPEN, OPEN, 1, 1, n - 2, 1});
        if (s.cost == NO_SOLUTION) {
            Exposure alt = {OPEN, OPEN, DOWN, 1, n - 5, 4, 1};
            center(&s, alt, ask(&s, alt));
        }
        if (s.cost > 4 && n > 23) balance(&s, (Exposure){DOWN, OPEN, BOTH, 1, n - 19, 18, 1});
        if (s.cost > 4) balance(&s, (Exposure){DOWN, OPEN, DOWN, 1, n - 5, 4, 1});
    }
    if (s.cost >= 10) {
        n = loops(&s, r.mean == 0 ? 253 : 365);
        if (r.mean == 0)
            balance(&s, (Exposure){UP, UP, OPEN, 1, 1, n - 2, 1});
        else
            balance(&s, (Exposure){DOWN, OPEN, DOWN, 1, n - 5, 4, 1});
    }
    *rx = s.best;
    return s.cost < NO_SOLUTION;
}

// Check the landing point while we still own the turn. The handset or
// a hand may have moved since the last exchange. A ten-bank query is
// normally enough. Search again only if the old slope has lost its range.
void ir_refresh(Receiver *rx, Probe probe, void *context)
{
    Search s = {.probe = probe, .ctx = context};
    Reading r = ask(&s, rx->gate);
    if (r.low >= 4 && r.high <= 6) return;
    Receiver candidate;
    if (ir_aim(&candidate, probe, context)) *rx = candidate;
}
