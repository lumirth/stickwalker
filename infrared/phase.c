#include "phase.h"
#include <assert.h>
#include <limits.h>

// No assumed transfer curve. For each depth of drop below quiet, a flash
// has a single (possibly empty) interval in which it reaches that depth.
// A response can be arbitrary inside these nested intervals.
enum { MAX_SAMPLES = 384, LEVELS = 10, HALF_SUPPORT = 600 };
typedef struct {
    int sample, depth, slot;
} Hit;
typedef struct {
    int cadence;
    int slots, n, hits;
    int ceiling[MAX_SAMPLES];
    Hit hit[MAX_SAMPLES];
    Possibilities out;
} Search;

// Keep coincidences exact. All denominators are at most 480, or
// 960 at a mediant. Scaled sample times fit in a signed 32-bit int.
typedef struct {
    int num, den;
} Period;
static bool before(Period a, Period b) {
    return (int64_t)a.num * b.den < (int64_t)b.num * a.den;
}
static Period earlier(Period a, Period b) {
    return before(a, b) ? a : b;
}
static Period later(Period a, Period b) {
    return before(a, b) ? b : a;
}
static int smaller(int a, int b) {
    return a < b ? a : b;
}
static int larger(int a, int b) {
    return a > b ? a : b;
}

// If the response at two offsets reaches depth d, it must reach d
// everywhere between. Taking just these closed intervals gives a witness
// of the weakest compatible response at every offset simultaneously.
static void project(Search *s, Period p) {
    int period = p.num, spacing = s->cadence * p.den;
    int lo[LEVELS + 1], hi[LEVELS + 1];
    for (int d = 1; d <= LEVELS; d++) {
        lo[d] = INT_MAX;
        hi[d] = INT_MIN;
    }
    uint32_t forced = 0;
    for (int j = 0; j < s->hits; j++) {
        Hit h = s->hit[j];
        int offset = h.sample * spacing - h.slot * period;
        forced |= 1u << h.slot;
        lo[h.depth] = smaller(lo[h.depth], offset);
        hi[h.depth] = larger(hi[h.depth], offset);
    }
    for (int d = LEVELS - 1; d > 0; d--) {
        lo[d] = smaller(lo[d], lo[d + 1]);
        hi[d] = larger(hi[d], hi[d + 1]);
    }
    // Can this slot contain a flash? If the weakest response exceeds
    // any observed upper bound, no other compatible response can fit.
    uint32_t flash = 0, blank = 0;
    for (int k = 0; k < s->slots; k++) {
        if (k % 10 == 9)
            continue;
        bool possible = true;
        if (s->hits) {
            int from = (lo[1] + k * period + spacing - 1) / spacing;
            for (int i = from < 0 ? 0 : from; i < s->n; i++) {
                int z = i * spacing - k * period;
                if (z > hi[1])
                    break;
                int d = s->ceiling[i] + 1;
                if (d <= LEVELS && z >= lo[d] && z <= hi[d]) {
                    possible = false;
                    break;
                }
            }
        }
        bool required = k % 10 == 0 || (forced & (1u << k));
        if (required && !possible)
            return;
        if (k % 10) {
            uint32_t mask = 1u << (k / 10 * 8 + k % 10 - 1);
            if (possible)
                flash |= mask;
            if (!required)
                blank |= mask;
        }
    }
    s->out.feasible = true;
    s->out.flash |= flash;
    s->out.blank |= blank;
}

// With hit assignments fixed, only the ordering of i*cadence-k*period
// matters. It can change at multiples of cadence / slot separation.
// Exact ties can only add constraints, so include one interior point
// per open cell plus any singleton domain. Units are CPU cycles.
static void clocks(Search *s, Period low, Period high) {
    if (!before(low, high)) {
        project(s, low);
        return;
    }
    while (before(low, high)) {
        Period end = high;
        for (int k = 1; k < s->slots; k++) {
            int i = low.num * k / (low.den * s->cadence) + 1;
            end = earlier(end, (Period){i * s->cadence, k});
        }
        assert(before(low, end));
        project(s, (Period){low.num + end.num, low.den + end.den});
        low = end;
    }
}

// A forced hit at t in slot k puts the unknown origin in
// [t-k*period-HALF_SUPPORT, t-k*period+HALF_SUPPORT]. Intersect with [0,period] and
// every earlier interval by eliminating the origin pairwise.
static void place(Search *s, int i, Period low, Period high) {
    if (i == s->hits) {
        clocks(s, low, high);
        return;
    }
    Hit *h = &s->hit[i];
    int t = h->sample * s->cadence;
    for (int k = i ? s->hit[i - 1].slot : 0; k < s->slots; k++) {
        if (k % 10 == 9)
            continue;
        Period l = later(low, (Period){t - HALF_SUPPORT, k + 1});
        Period r = k ? earlier(high, (Period){t + HALF_SUPPORT, k}) : high;
        for (int j = 0; j < i && !before(r, l); j++) {
            int gap = k - s->hit[j].slot;
            int dt = t - s->hit[j].sample * s->cadence;
            if (gap) {
                l = later(l, (Period){dt - 2 * HALF_SUPPORT, gap});
                r = earlier(r, (Period){dt + 2 * HALF_SUPPORT, gap});
            } else if (dt > 2 * HALF_SUPPORT)
                r = (Period){-1, 1};
        }
        if (!before(r, l)) {
            h->slot = k;
            place(s, i + 1, l, r);
        }
    }
}

Possibilities phase_read(const int *code, unsigned n, unsigned cadence, unsigned frames,
                         unsigned error, unsigned period_ppm) {
    assert(n <= MAX_SAMPLES && frames >= 1 && frames <= 3 && cadence > 0 && cadence <= 1000 &&
           error <= 10 && period_ppm <= 18000);
    Search s = {.slots = (int)frames * 10, .cadence = (int)cadence, .n = (int)n};
    // The lowest permissible quiet code suffices. Any solution with a
    // higher baseline can be capped here, preserving the interval property.
    int quiet = 0;
    for (int i = 0; i < s.n; i++) {
        assert(code[i] <= LEVELS);
        if (code[i] >= 0 && code[i] - (int)error > quiet)
            quiet = code[i] - (int)error;
    }
    for (int i = 0; i < s.n; i++) {
        if (code[i] < 0) {
            s.ceiling[i] = LEVELS;
            continue;
        }
        s.ceiling[i] = quiet - code[i] + (int)error;
        int depth = quiet - code[i] - (int)error;
        if (depth > 0)
            s.hit[s.hits++] = (Hit){i, depth, 0};
    }
    // 240 MHz / 115200 = 1,000,000 / 480.
    int e = (int)period_ppm;
    place(&s, 0, (Period){1000000 - e, 480}, (Period){1000000 + e, 480});
    return s.out;
}
