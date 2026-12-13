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
    // Two sightings about half a bit apart. Keep the higher count.
    // An isolated flash can only depress one of the two readings.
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

static bool coarse(const Search *s) { return s->price >= 3 * DELAY_TEST / 2; }

// A long free discharge gives a useful lower bound on signal gain.
// Spend part of that gain on spacing reads farther apart. The other
// slopes have a controlled load and can be queried directly.
static bool slow_fall(const Search *s, Exposure e)
{
    return e.start == OPEN && e.finish == OPEN && e.after > 210 && e.stride == 1 && !coarse(s);
}

// Reserve about 42 ns in which to advance a falling read. At
// 35 µA this is 1.46 pC of adjustment, more than a 1 µA shift
// over the full exposure. Spend the rest of the pull early.
static int finish_time(const Search *s)
{
    return (10 * DELAY_TEST + s->price / 2) / s->price;
}

static void consider(Search *s, Exposure e, Reading r)
{
    if (r.low < 3 || r.high > 7 || r.period < IR_PERIOD_MIN ||
        r.period > IR_PERIOD_MAX) return;
    // Prefer quiet counts that repeat, then a bank near the middle
    // of the optical pulse. A falling pull trades contrast for stability.
    int cost = distance(TARGET - r.mean) * 4 + (r.high - r.low) * 5;
    cost += distance(r.period - 312) / 30;
    if (ir_direction(e) < 0) {
        if (e.after < 5 || r.low < 4 || r.high > 6) return;
        // Lengthen both pulls equally. If the falling pull wins, the
        // rising crossing is shallower and gives us more contrast.
        Exposure test = e;
        test.before += 3;
        test.after += 3;
        if (s->best.gate.start == DOWN && ask(s, test).mean > r.mean) return;
        cost += 5;
    } else if (e.finish == DOWN) {
        int margin = finish_time(s);
        cost += 10 + distance(e.after - margin) / 3;
        if (e.after < margin) cost += 2 * (margin - e.after);
        if (e.start == OPEN) cost += 4;
    } else {
        // In bright light the shadow of a hand can change the current
        // during our own send. Keep room to read earlier as it moves away.
        int reserve = coarse(s) ? 10 : 16;
        if (e.after < reserve) cost += 2 * (reserve - e.after);
        if (e.stride > 1) cost += 2;
        // If a brief nudge already brings the falling edge into range,
        // ambient supplies most of the discharge. Preserve fine spacing.
        if (e.start == DOWN && e.before < 12 && e.stride > 1 && !coarse(s)) return;
        if (slow_fall(s, e)) cost += 9;
        if (e.start == DOWN) {
            // Price one extra early pull in units of read spacing. Near
            // the beginning of the final slope there may be too little
            // delay left to do this. Take charge off for *less* time and
            // read later instead. A clipped result in either direction
            // tells us to try wider spacing or a controlled final slope.
            // A change of three steps can move the crossing outside
            // the aperture. Use the wider spacing to follow changes
            // in the background when each step costs two cycles.
            int allowance = coarse(s) ? 15 * e.stride : 4 + 2 * e.stride;
            Exposure test = e;
            if (e.after > allowance) {
                test.before += 3;
                test.after -= allowance;
                if (ask(s, test).mean < 2) return;
            } else {
                if (e.before <= 3) return;
                test.before -= 3;
                test.after += allowance;
                if (ask(s, test).mean > 7) return;
            }
            if (coarse(s)) cost += e.stride == 1 ? 5 : -1;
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
        int shift = ir_direction(e) * (r.mean - TARGET);
        if (!shift) break;
        if (shift > 0)
            lo = e.after + 1;
        else
            hi = e.after - 1;
        if (lo > hi) break;
        int next = e.after + shift * e.stride;
        if (r.mean == IR_READS || !r.mean || next < lo || next > hi)
            next = (lo + hi) / 2;
        e.after = next;
        r = ask(s, e);
    }
    // Center between the fifth and sixth reads. Widening the spacing
    // by two moves that midpoint by 4.5 × 2 delay steps.
    if (e.finish == OPEN && e.after >= 24 && s->cost > 2 &&
        (e.start == DOWN || slow_fall(s, e))) {
        e.stride = 3;
        e.after -= 9;
        r = ask(s, e);
        consider(s, e, r);
        if (s->cost > 2 && e.start == DOWN) {
            e.stride = 5;
            e.after -= 9;
            r = ask(s, e);
            consider(s, e, r);
        }
    }
}

static int loops(Search *s, int cadence)
{
    int n = (cadence * DELAY_TEST - s->base) / s->price;
    return n < 19 ? 19 : n;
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
            // On a shallow landing, the nearest two pull durations
            // can put the crossing on opposite sides of all eight
            // reads. Give both a chance to land in a wider aperture.
            if (s->cost >= 12 && e.start == DOWN && e.finish == OPEN && coarse(s)) {
                int delta = r.mean > TARGET ? 1 : -1;
                e.before += delta;
                e.after -= delta;
                if (e.before > 0 && e.after > 0) center(s, e, ask(s, e));
            }
            return;
        }
    }
}

// A strong pull-down or a long delay instruction can spend a lot of
// charge in one read. Try the other edge of the Schmitt input.
// Find just enough initial pull to *pass* the falling crossing, add
// clearance, then center the reads on the return under a pull-up.
static void rising(Search *s)
{
    int n = loops(s, 325);
    Exposure e = {DOWN, OPEN, UP, 1, n, 1, 1};
    int lo = 1, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        e.before = mid;
        e.during = n + 1 - mid;
        if (ask(s, e).mean) lo = mid + 1;
        else hi = mid;
    }
    // About 25 ns of further discharge. On a 35 µA pull this buys
    // 0.88 pC beyond the first observed low.
    e.before = lo + (6 * DELAY_TEST + s->price / 2) / s->price;
    e.during = n + 1 - lo;
    if (ask(s, e).mean > 1) return;
    e.after = 16;
    center(s, e, ask(s, e));
}

bool ir_aim(Receiver *rx, Probe probe, void *context)
{
    Search s = {.probe = probe, .ctx = context, .cost = NO_SOLUTION};
    // The difference prices the delay instruction. The intercept includes
    // recharge, bookkeeping, branch cost and register transactions.
    int a = ask(&s, (Exposure){OPEN, OPEN, OPEN, 1, 1, 10, 1}).period;
    int b = ask(&s, (Exposure){OPEN, OPEN, OPEN, 1, 1, 10 + DELAY_TEST, 1}).period;
    if (b - a < DELAY_TEST * 3 / 4 || b - a > 4 * DELAY_TEST) return false;
    s.price = b - a;
    s.base = DELAY_TEST * a - 12 * s.price;
    int n = loops(&s, NOMINAL);
    Exposure open = {OPEN, OPEN, OPEN, 1, 1, n - 2, 1};
    Reading r = ask(&s, open);
    center(&s, open, r);
    if (s.cost > 2 && r.mean == 0) {
        // Ambient light alone discharges the pad too soon. Oppose it,
        // then let it finish the job. Try the shortest possible hold
        // near the point where even steady pull-up can no longer keep up.
        balance(&s, (Exposure){UP, UP, OPEN, 1, 1, n - 2, 1});
        if (s.cost > 4) balance(&s, (Exposure){UP, OPEN, OPEN, 1, 1, n - 2, 1});
        if (s.cost >= 10) {
            // Leave the assist before it can nearly balance the diode.
            // At 225 cycles even 144 characters + 400 us fit after the trigger.
            int short_bank = loops(&s, 233);
            balance(&s, (Exposure){UP, UP, OPEN, 1, 1, short_bank - 2, 1});
            if (s.cost >= 10) {
                Exposure edge = {UP, UP, OPEN, 1, short_bank - 10, 9, 1};
                center(&s, edge, ask(&s, edge));
            }
        }
        if (s.cost >= 10) {
            Exposure quick = {UP, UP, OPEN, 1, 1, 1, 1};
            center(&s, quick, ask(&s, quick));
        }
        if (s.cost == NO_SOLUTION) {
            // Near balance, buy voltage per count by spreading the reads.
            Exposure held = {UP, UP, UP, 1, 1, n - 2, 3};
            center(&s, held, ask(&s, held));
            if (s.cost == NO_SOLUTION) {
                held.stride = 1;
                center(&s, held, ask(&s, held));
            }
        }
    } else if (s.cost > 2 && r.mean == IR_READS) {
        // In low light, take charge off early to preserve the whole
        // signal. If the landing is too flat add a short final pull.
        balance(&s, (Exposure){DOWN, OPEN, OPEN, 1, 1, n - 2, 1});
        if (coarse(&s) && s.cost > 2)
            balance(&s, (Exposure){DOWN, OPEN, OPEN, 1, 1, loops(&s, 380) - 2, 1});
        int tail = finish_time(&s);
        if (s.cost > 4) balance(&s, (Exposure){DOWN, OPEN, DOWN, 1, n - tail - 1, tail, 1});
        if (s.cost >= 10) {
            n = loops(&s, 365);
            balance(&s, (Exposure){DOWN, OPEN, DOWN, 1, n - tail - 1, tail, 1});
            rising(&s);
        }
        if (s.cost >= 14) {
            Exposure late = {OPEN, OPEN, DOWN, 1, n - tail - 1, tail, 1};
            center(&s, late, ask(&s, late));
        }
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
