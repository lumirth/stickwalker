#include "edges.h"
#include "phase.h"
#include <assert.h>

// Times relative to the first hit, in CPU ticks. The endpoints below
// are *samples*, not estimates of the electrical crossing times.
typedef struct {
    int first, last, slot;
} Run;

// Strict limits on period. Every boundary denominator divides 480*7
// (slot separations 1..8 and PHASE_DEN). Keep an extra factor of two
// for an interior point between any distinct adjacent boundaries.
enum { SCALE = PHASE_DEN * 7 * 2 };
typedef struct {
    int lo, hi;
} Clock;

// Intersect with low < slots * period < high.
static void constrain(Clock *c, int slots, int low, int high) {
    if (slots < 0) {
        constrain(c, -slots, -high, -low);
        return;
    }
    if (!slots) {
        if (low >= 0 || high <= 0)
            c->hi = -1;
        return;
    }
    assert(slots <= 8 && SCALE % slots == 0);
    int a = low * (SCALE / slots) + 1, b = high * (SCALE / slots) - 1;
    if (a > c->lo)
        c->lo = a;
    if (b < c->hi)
        c->hi = b;
}

// Could the pulse in slot k fall entirely in one open sample gap?
// Every observed first hit bounds its left edge from above. Every
// last hit bounds its right edge from below. Both must fit at once.
static int hides(const Run *r, int n, Clock c, int k, int g, EdgeMotion motion) {
    // The first run includes zero. A candidate gap must reach
    // within the edge allowances of k*T, at most 300 ticks from
    // nominal. Allow for truncation in either direction.
    int near = (k * 6250) / (3 * g);
    int radius = 2 + (300 + motion.left + motion.right) / g;
    for (int i = near - radius; i <= near + radius; i++) {
        Clock try = c;
        for (int j = 0; j < n && try.lo <= try.hi; j++)
            constrain(&try, k - r[j].slot, i * g - r[j].first - motion.left,
                      (i + 1) * g - r[j].last + motion.right);
        if (try.lo <= try.hi)
            return 1;
    }
    return 0;
}

EdgeDecision edge_read(const int8_t *code, int count, int g, EdgeMotion motion) {
    assert(g >= 90 && g <= 600 && motion.left >= 0 && motion.right >= 0 && motion.left < g &&
           motion.right < g && g + motion.left + 300 < 1041);
    EdgeDecision out = {.byte = -1};
    const int dt = g * PHASE_DEN;
    int guard = (8 * PHASE_MAX + PHASE_SUPPORT * PHASE_DEN + dt - 1) / dt;
    if (count <= 2 * guard)
        return out;
    // No lookahead past the decision deadline. The leading guard
    // contains quiet under the support bound, even during traffic.
    int quiet = 0;
    for (int i = 0; i < guard; i++) {
        if (code[i] < 0 || code[i] > 10)
            return out;
        if (code[i] > quiet)
            quiet = code[i];
    }
    int first = 0;
    while (first < count && code[first] == quiet)
        first++;
    if (first < guard || count - first <= guard)
        return out;
    Run run[9];
    int n = 0;
    for (int i = 0; i <= guard; i++) {
        if (code[first + i] < 0 || code[first + i] > quiet)
            return out;
        if (code[first + i] == quiet)
            continue;
        if (!i || code[first + i - 1] == quiet) {
            if (n == 9)
                return out;
            // Quantizing two leading edges costs < g. With motion and
            // clock error the total still fits within half a nominal bit.
            run[n++] = (Run){.first = i * g, .slot = (3 * i * g + 3125) / 6250};
        }
        run[n - 1].last = i * g;
    }
    for (int origin = 0; origin <= 8; origin++) {
        Clock c = {PHASE_MIN * (SCALE / PHASE_DEN), PHASE_MAX * (SCALE / PHASE_DEN)};
        // If we missed the start, later hits might be in *another*
        // character. Use only the prefix before that becomes possible.
        int used = 0;
        while (used < n &&
               (run[used].first + PHASE_SUPPORT) * PHASE_DEN < (10 - origin) * PHASE_MIN) {
            Run a = run[used];
            if (a.slot + origin > 8 || (used && a.slot <= run[used - 1].slot) ||
                a.last - a.first > PHASE_SUPPORT) {
                c.hi = -1;
                break;
            }
            for (int j = 0; j < used; j++) {
                Run b = run[j];
                int f = a.first - b.first, l = a.last - b.last;
                constrain(&c, a.slot - b.slot, f - g - motion.left, f + g + motion.left);
                constrain(&c, a.slot - b.slot, l - g - motion.right, l + g + motion.right);
            }
            used++;
        }
        if (c.lo > c.hi)
            continue;
        if (origin) {
            if (hides(run, used, c, -origin, g, motion))
                out.origins |= 1u << origin;
            continue;
        }
        assert(used == n);
        out.origins |= 1;
        for (int j = 1; j < n; j++)
            out.lit |= 1u << (run[j].slot - 1);
        for (int k = 1; k <= 8; k++)
            if (!(out.lit & (1u << (k - 1))) && hides(run, n, c, k, g, motion))
                out.hidden |= 1u << (k - 1);
        // Can the required response interval be shorter than g?
        // Check every last/first pair at the SAME candidate period.
        Clock narrow = c;
        for (int i = 0; i < n; i++)
            for (int j = 0; j < n; j++)
                constrain(&narrow, run[i].slot - run[j].slot,
                          run[i].last - run[j].first - g - motion.left - motion.right, 20000);
        out.universal = narrow.lo > narrow.hi;
    }
    if (out.origins == 1 && !out.hidden)
        out.byte = 255 ^ out.lit;
    return out;
}
