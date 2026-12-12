#include "phase.h"
#include <assert.h>
#include <limits.h>

// No assumed transfer curve. For each depth of drop below quiet, a flash
// has a single (possibly empty) interval in which it reaches that depth.
// A response can be arbitrary inside these nested intervals.
enum { MAX_SAMPLES = 384, LEVELS = 10, HALF_SUPPORT = PHASE_SUPPORT / 2, MAX_MODES = 3 };
typedef struct {
    int sample, depth, slot;
} Hit;
typedef struct {
    int cadence, modes;
    int slots, n, hits;
    bool visible;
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
    typedef struct {
        int lo[LEVELS + 1], hi[LEVELS + 1];
    } Response;
    Response response[MAX_MODES];
    for (int m = 0; m < s->modes; m++) {
        for (int d = 1; d <= LEVELS; d++) {
            response[m].lo[d] = INT_MAX;
            response[m].hi[d] = INT_MIN;
        }
    }
    uint32_t forced = 0;
    for (int j = 0; j < s->hits; j++) {
        Hit h = s->hit[j];
        Response *r = &response[h.sample % s->modes];
        int offset = h.sample * spacing - h.slot * period;
        forced |= 1u << h.slot;
        // Reaching this depth also reaches each shallower one.
        for (int d = 1; d <= h.depth; d++) {
            r->lo[d] = smaller(r->lo[d], offset);
            r->hi[d] = larger(r->hi[d], offset);
        }
    }
    // Can this slot contain a flash? If the weakest response exceeds
    // any observed upper bound, no other compatible response can fit.
    uint32_t flash = 0, blank = 0;
    for (int k = 0; k < s->slots; k++) {
        if (k % 10 == 9)
            continue;
        bool possible = true;
        if (s->hits) {
            // The origin can be anywhere in [0,period].
            int from = (k * period - HALF_SUPPORT * p.den) / spacing;
            for (int i = from < 0 ? 0 : from; i < s->n; i++) {
                int z = i * spacing - k * period;
                if (z > period + HALF_SUPPORT * p.den)
                    break;
                int d = s->ceiling[i] + 1;
                Response *r = &response[i % s->modes];
                if (d <= LEVELS && z >= r->lo[d] && z <= r->hi[d]) {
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
            if (possible && (required || !s->visible))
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

static Possibilities solve(const int *code, unsigned n, unsigned cadence, unsigned frames,
                           unsigned error, unsigned period_ppm, unsigned modes, int baseline,
                           bool visible) {
    assert(modes >= 1 && modes <= MAX_MODES && n <= MAX_SAMPLES && frames >= 1 && frames <= 3 &&
           cadence > 0 && cadence <= 1000 && error <= 10 && period_ppm <= PHASE_PPM);
    Search s = {.visible = visible,
                .modes = (int)modes,
                .slots = (int)frames * 10,
                .cadence = (int)cadence,
                .n = (int)n};
    // The lowest permissible quiet code suffices. Any solution with a
    // higher baseline can be capped here, preserving the interval property.
    int peak[MAX_MODES] = {0};
    for (int i = 0; i < s.n; i++) {
        assert(code[i] <= LEVELS);
        if (code[i] >= 0)
            peak[i % s.modes] = larger(peak[i % s.modes], code[i] - (int)error);
    }
    for (int i = 0; i < s.n; i++) {
        if (code[i] < 0) {
            s.ceiling[i] = LEVELS;
            continue;
        }
        int quiet = baseline ? baseline : peak[i % s.modes];
        if (code[i] > quiet + (int)error)
            return (Possibilities){0};
        s.ceiling[i] = quiet - code[i] + (int)error;
        int depth = quiet - code[i] - (int)error;
        if (depth > 0)
            s.hit[s.hits++] = (Hit){i, depth, 0};
    }
    // 240 MHz / 115200 = 1,000,000 / 480.
    int e = (int)period_ppm;
    place(&s, 0, (Period){1000000 - e, PHASE_DEN}, (Period){1000000 + e, PHASE_DEN});
    return s.out;
}

Possibilities phase_read(const int *code, unsigned n, unsigned cadence, unsigned frames,
                         unsigned error, unsigned period_ppm, unsigned modes) {
    return solve(code, n, cadence, frames, error, period_ppm, modes, 0, false);
}

Possibilities phase_frame(const int *code, unsigned n, unsigned cadence, int quiet, unsigned error,
                          bool visible) {
    assert(quiet > 0 && quiet < 10);
    return solve(code, n, cadence, 1, error, PHASE_PPM, 1, quiet, visible);
}

// At -1.8% the minimum flash spacing is 12275/6 cycles.
// Repeated readings of a mode either have to share a flash, or
// have to walk across successive flashes by at least min_bit - dt.
unsigned quiet_span(unsigned cadence, unsigned modes) {
    assert(cadence > 0 && cadence <= 1000 && modes >= 1 && modes <= MAX_MODES);
    unsigned dt = cadence * modes, width = 2 * HALF_SUPPORT;
    if (PHASE_DEN * (dt + width) < PHASE_MIN)
        return modes * (2 + width / dt);
    if (dt > width && PHASE_DEN * dt < PHASE_MIN)
        return modes * (2 + PHASE_DEN * width / (PHASE_MIN - PHASE_DEN * dt));
    return 0;
}
