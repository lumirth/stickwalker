#include "receive.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static const double bit = 1e6 / 115200;

static bool stable(const Gate *g) {
    for (unsigned i = 0; i < CALIBRATION; i++)
        if (g[i].missing || g[i].code != g[0].code)
            return false;
    return g[0].code > 0;
}

// The first change gives a rough phase. Keep a second exposure halfway
// between predicted pulses in the guarded policy. No prediction of data.
double plan(Schedule *s, const Gate *g, unsigned count, double earliest) {
    if (s->policy == FIXED)
        return earliest;
    const Gate *last = g + count - 1;
    double free_at = fmax(earliest, last->ready + s->delay);
    if (count <= CALIBRATION || !stable(g))
        return free_at;
    if (!s->locked && !last->missing && last->code < g[0].code) {
        s->anchor = last->release;
        s->locked = true;
    }
    if (!s->locked)
        return free_at;
    double period = s->policy == LOCKED ? bit : bit / 2;
    // Skip a gate if the observation arrives too late to arm it.
    return s->anchor + ceil((free_at - s->anchor) / period - 1e-9) * period;
}

bool resolved(const Estimate *e) {
    if (!e->explanations || e->fragile || e->pending || e->min_bytes != e->max_bytes)
        return false;
    for (unsigned i = 0; i < e->max_bytes; i++)
        if (e->unknown[i])
            return false;
    return true;
}

// Each surviving placement represents a whole set of byte strings. Merge
// by consensus. No preference for a familiar command, checksum or length.
static void merge(Estimate *e, const uint8_t *wire, const uint8_t *unknown, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        if (i >= e->max_bytes)
            e->wire[i] = wire[i];
        e->unknown[i] |= unknown[i] | (wire[i] ^ e->wire[i]);
    }
    if (!e->explanations || n < e->min_bytes)
        e->min_bytes = n;
    if (n > e->max_bytes)
        e->max_bytes = n;
    e->explanations++;
}

// Given the clock, phase and visibility interval, each gate can intersect
// at most one slot. A pulse is mandatory at a start and forbidden at a stop.
// If a slot was never observed both bit values survive. Test every possible
// end of burst, including continuations hidden in gaps between measurements.
static void search(Estimate *e, const Gate *g, unsigned count, int dark, unsigned hits,
                   double phase, double period, double span) {
    uint8_t wire[MAX_WIRE] = {0}, unknown[MAX_WIRE] = {0};
    unsigned i = CALIBRATION;
    double last = g[count - 1].release;
    for (unsigned slot = 0; slot <= 10 * MAX_WIRE; slot++) {
        double lo = phase + slot * period;
        unsigned pos = slot % 10, byte = slot / 10;
        while (i < count && g[i].release <= lo + 1e-8) {
            if (!g[i].missing && g[i].code < dark)
                return; // A change outside all pulse windows
            i++;
        }
        if (!pos && byte && !hits)
            merge(e, wire, unknown, byte);
        if (byte == MAX_WIRE)
            return;
        bool pulse = false, clear = false;
        while (i < count && g[i].release <= lo + span + 1e-8) {
            if (!g[i].missing) {
                if (g[i].code < dark) {
                    pulse = true;
                    hits--;
                } else
                    clear = true;
            }
            i++;
        }
        if ((pulse && clear) || (!pos && clear) || (pos == 9 && pulse))
            return;
        if (lo + span > last && !clear) {
            e->pending = true;
            return;
        }
        if (pos && pos < 9) {
            uint8_t mask = 1u << (pos - 1);
            if (clear)
                wire[byte] |= mask;
            if (!clear && !pulse)
                unknown[byte] |= mask;
        }
    }
}

// A run of changed gates brackets the beginning and end of the response
// between adjacent releases. For each pair of runs, intersect the allowable
// periods for the two rising edges and separately for the falling edges.
// This proposes one additional clock. Sparse sampling or a lost pulse can
// invalidate the rounded slot spacing, so never discard the original clocks.
typedef struct {
    double before, first, last, after;
    unsigned slot;
} Run;

static double fit(const Gate *g, unsigned count, int dark) {
    Run *runs = calloc(count, sizeof(*runs));
    assert(runs);
    unsigned used = 0;
    double low = bit / 1.0087, high = bit / .9913;
    for (unsigned i = CALIBRATION; i < count && low < high; i++) {
        if (g[i].missing || g[i].code >= dark)
            continue;
        unsigned start = i;
        while (i + 1 < count && !g[i + 1].missing && g[i + 1].code < dark)
            i++;
        if (i + 1 == count || g[start - 1].missing || g[i + 1].missing)
            continue;
        Run r = {g[start - 1].release, g[start].release, g[i].release, g[i + 1].release, 0};
        if (used) {
            Run prev = runs[used - 1];
            unsigned delta = (unsigned)lround((r.first - prev.first) / bit);
            if (!delta)
                continue;
            r.slot = prev.slot + delta;
        }
        for (unsigned j = 0; j < used; j++) {
            Run q = runs[j];
            double slots = r.slot - q.slot;
            low = fmax(low, fmax(r.before - q.first, r.last - q.after) / slots);
            high = fmin(high, fmin(r.first - q.before, r.after - q.last) / slots);
        }
        runs[used++] = r;
    }
    free(runs);
    return used >= 2 && low < high ? (low + high) / 2 : 0;
}

static Estimate explain(const Gate *g, unsigned n, double min_span) {
    Estimate e = {0};
    if (n < CALIBRATION || !stable(g))
        return e;
    e.calibrated = true;
    int dark = g[0].code;
    unsigned hits = 0;
    double first = 0;
    for (unsigned i = CALIBRATION; i < n; i++) {
        if (!g[i].missing && g[i].code < dark) {
            if (!hits)
                first = g[i].release;
            hits++;
        }
    }
    if (!hits)
        return e;
    e.activity = true;
    // Search continuous phase and span at each clock. A pulse changes
    // gates whose releases lie in (phase + kT, phase + kT + span].
    // Between successive left-edge contacts with a gate, slide that edge
    // back to the previous contact. Shortening the right edge until the
    // last required hit (or min_span) can only remove constraints on
    // empty slots. Thus every possible byte string survives at a contact.
    // See alternatives.md for the assumptions behind this reduction.
    double lower = g[CALIBRATION - 1].release;
    for (unsigned i = CALIBRATION; i < n; i++) {
        if (g[i].missing)
            continue;
        if (g[i].release - lower > min_span + 1e-8 || g[i].code < dark)
            break; // Even an earlier start could have escaped detection.
        lower = g[i].release;
    }
    double extra = fit(g, n, dark);
    for (int rate = -2; rate <= 3; rate++) {
        double period = rate == 3 ? extra : bit / (1 + rate * .00435);
        if (!period)
            continue;
        for (unsigned j = CALIBRATION - 1; j < n; j++) {
            if (g[j].missing)
                continue;
            double at = g[j].release;
            int k = (int)fmax(0, floor((at - first) / period));
            for (; k < MAX_WIRE * 10; k++) {
                double phase = at - k * period;
                if (phase < lower - 1e-8)
                    break;
                if (phase >= first - 1e-8)
                    continue;
                double span = min_span;
                for (unsigned i = CALIBRATION; i < n; i++) {
                    if (g[i].missing || g[i].code >= dark)
                        continue;
                    double dt = g[i].release - phase;
                    double offset = dt - floor((dt - 1e-8) / period) * period;
                    span = fmax(span, offset);
                    if (span > 6 + 1e-8)
                        break;
                }
                if (span <= 6 + 1e-8)
                    search(&e, g, n, dark, hits, phase, period, span);
            }
        }
    }
    return e;
}

Estimate infer(const Gate *g, unsigned count, double deadline, double min_span, Hypothesis model) {
    assert(min_span > 0 && min_span <= 6);
    unsigned n = 0;
    while (n < count && g[n].ready <= deadline) {
        assert(!n || (g[n].ready >= g[n - 1].ready && g[n].release > g[n - 1].release));
        n++;
    }
    Estimate e = explain(g, n, min_span);
    if (model == STATIONARY || !resolved(&e))
        return e;

    // One unexpected early pull can create a hit on a fixed schedule.
    // Veto a result if silence, a different burst or a continuation could
    // have produced it. Never choose a corrected replacement byte.
    Gate *copy = malloc(n * sizeof(*copy));
    assert(copy);
    memcpy(copy, g, n * sizeof(*copy));
    for (unsigned i = CALIBRATION; i < n; i++) {
        if (g[i].missing || g[i].code >= g[0].code)
            continue;
        copy[i].code = g[0].code;
        Estimate alt = explain(copy, n, min_span);
        copy[i].code = g[i].code;
        if (!alt.activity || alt.pending ||
            (alt.explanations && (!resolved(&alt) || alt.min_bytes != e.min_bytes ||
                                  memcmp(e.wire, alt.wire, e.min_bytes)))) {
            e.fragile = true;
            break;
        }
    }
    free(copy);
    return e;
}
