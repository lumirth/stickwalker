#include "listen.h"
#include "phase.h"
#include "stream.h"
#include <assert.h>
#include <math.h>

// First and last hits of each run. For a common period T allow each
// continuous response edge to vary by a ticks over the train. Sampling
// adds strictly less than one gate to either difference. All possible
// T survive the pairwise intersection. At any T, a common interval
// contains [min(first-kT)+a, max(last-kT)-a]. If even the shortest
// such interval spans a cadence, no slot can hide a pulse.
static void limit(Range *r, int distance, int low, int high) {
    assert(distance > 0);
    r->lo = fmax(r->lo, (double)low / distance);
    r->hi = fmin(r->hi, (double)high / distance);
}
static Range clock_range(void) {
    return (Range){(double)PHASE_MIN / PHASE_DEN, (double)PHASE_MAX / PHASE_DEN};
}
static Evidence begin(void) {
    return (Evidence){clock_range(), clock_range()};
}
static bool visible(Evidence f) {
    return f.clock.lo <= f.clock.hi &&
           fmax(f.clock.lo, f.narrow.lo) > fmin(f.clock.hi, f.narrow.hi);
}
static void include(Evidence *e, const Mark *v, int i, int g, int a) {
    Mark x = v[i];
    if (x.last - x.first >= g + 2 * a)
        e->narrow.hi = -1;
    for (int j = 0; j < i; j++) {
        Mark y = v[j];
        int k = x.slot - y.slot;
        int l = x.first - y.first, r = x.last - y.last;
        limit(&e->clock, k, (l > r ? l : r) - g - a, (l < r ? l : r) + g + a);
        limit(&e->narrow, k, x.last - y.first - g - 2 * a, x.first - y.last + g + 2 * a);
    }
}

// A simpler sufficient witness for the same visibility question.
// Even if every bit independently varies within the clock band and
// there is a further 1 us pause at each possible character boundary,
// is one pair of runs enough? Assume no alignment of the first hit.
static bool independent(const Listener *r) {
    for (int i = 0; i < r->used; i++) {
        Mark x = r->pulse[i];
        for (int j = 0; j < i; j++) {
            Mark y = r->pulse[j];
            int k = x.slot - y.slot;
            int latest = k * 2121 + ((k + 9) / 10) * 240;
            int earliest = k * 2045;
            int target = r->period + 2 * r->motion;
            if (x.last - y.first - latest >= target || y.last - x.first + earliest >= target)
                return true;
        }
    }
    return false;
}

// Desktop sensitivity calculation, after the decision. A larger edge
// budget only adds clocks and only makes a narrow response easier to fit.
static ClockFit replay(const Listener *r, int motion) {
    ClockFit c;
    clock_start(&c);
    for (int i = 0; i < r->used; i++) {
        Mark p = r->pulse[i];
        clock_add(&c, p.first, p.last, p.slot, r->period, motion);
    }
    return c;
}

static void budgets(Listener *r) {
    int lo = r->needed, hi = r->motion;
    while (lo < hi) {
        int a = (lo + hi) / 2;
        ClockFit c = replay(r, a);
        if (clock_possible(&c))
            hi = a;
        else
            lo = a + 1;
    }
    r->needed = lo;
    lo = r->motion;
    hi = r->frame == 1 ? r->single : r->multiple;
    while (lo < hi) {
        int a = (lo + hi + 1) / 2;
        ClockFit c = replay(r, a);
        if (clock_visible(&c))
            lo = a;
        else
            hi = a - 1;
    }
    if (r->frame == 1)
        r->single = lo;
    else
        r->multiple = lo;
}

static void finish(Listener *r, bool complete) {
    if (r->used) {
        r->trains++;
        if (complete && !r->broken && visible(r->evidence)) {
            budgets(r);
            bool triple = false;
            for (int j = 0; j < r->used; j++) {
                Mark p = r->pulse[j];
                triple |= p.last - p.first >= 2 * r->period;
                r->faint += p.peak == 2;
                r->flashes++;
            }
            r->accepted++;
            r->triple += triple;
            r->independent += triple || independent(r);
            r->sealed = r->frame;
            r->later += r->unresolved;
        }
    }
    r->unresolved = 0;
    r->evidence = begin();
    clock_start(&r->compact);
    r->used = r->processed = r->frame = r->due = 0;
    r->blocked = r->broken = false;
}
void listen_break(Listener *r) {
    r->sealed = 0;
    finish(r, false);
    r->seen = 0;
}
void listen_begin(Listener *r, int g, int threshold, int motion) {
    *r = (Listener){
        .period = g, .threshold = threshold, .motion = motion, .half = (1030 + g / 2) / g};
    assert(g >= 201 && g <= 339 && motion >= 0 && 2 * motion < g && g + motion + 375 < 1041);
    r->single = r->multiple = (g - 1) / 2;
    listen_break(r);
}

// Counterfactual deadline at the stop bit, before the next character.
// Keep identifying tentative bytes after a refusal for retrospective analysis.
static int decide(Listener *r) {
    int i = r->frame++;
    Evidence local = begin();
    int byte = 255;
    int first = r->processed;
    for (; r->processed < r->used; r->processed++) {
        Mark x = r->pulse[r->processed];
        int k = x.slot - 10 * i;
        if (k < 0 || k > 8 || (r->processed == first && k != 0)) {
            r->broken = true;
            continue;
        }
        if (k)
            byte &= ~(1 << (k - 1));
        include(&local, r->pulse + first, r->processed - first, r->period, r->motion);
        include(&r->evidence, r->pulse, r->processed, r->period, r->motion);
        if (!r->broken) {
            clock_add(&r->compact, x.first, x.last, x.slot, r->period, r->motion);
            Range f = r->evidence.clock;
            ClockFit *c = &r->compact;
            assert(clock_possible(c) == (f.lo <= f.hi) &&
                   clock_visible(c) == visible(r->evidence) &&
                   "Keep exactly the extrema on the remaining clock interval");
            assert(!clock_possible(c) || (f.lo == (double)c->lo.ticks / c->lo.slots &&
                                          f.hi == (double)c->hi.ticks / c->hi.slots));
            if (c->peak > r->peak)
                r->peak = c->peak;
        }
    }
    if (r->evidence.clock.lo > r->evidence.clock.hi) {
        r->invalid++;
        r->broken = true;
    }
    r->bytes[i] = byte;
    if (r->broken || !visible(r->evidence)) {
        r->uncertain++;
        r->unresolved++;
        r->blocked = true;
    }
    if (r->blocked) {
        r->refused++;
        return REFUSE;
    }
    if (!visible(local))
        r->borrowed++;
    r->decided++;
    return byte;
}
int listen_count(Listener *r, int highs) {
    int g = r->period, h = r->half;
    r->sealed = 0;
    unsigned i = r->gates++;
    r->ring[i % 16] = highs;
    if (r->seen < 128)
        r->seen++;
    if (r->seen <= 2 * h)
        return G5_LISTEN;
    int left = r->ring[(i - 2 * h) % 16], mid = r->ring[(i - h) % 16];
    int depth = left + highs - 2 * mid;
    // Keep cycles relative to the first hit. A free-running signed
    // 240 MHz cycle counter would overflow in under nine seconds.
    int now = r->used ? (int)(i - r->origin) * g : 0;

    // One contiguous train. If even the latest possible next start
    // has no hit, there is no more evidence to wait for under visibility.
    if (r->used && !r->due && now - r->start > 10 * 2121 + g + r->motion) {
        finish(r, true);
    }
    // A monotone quiet count can never fall below both neighbors.
    bool hit = r->valley ? mid < left && mid < highs
                         : left > 0 && highs > 0 && mid < 9 && depth >= r->threshold;
    if (hit) {
        if (r->used && now - r->last == g) {
            Mark *p = r->pulse + r->used - 1;
            p->last = now;
            if (depth > p->peak)
                p->peak = depth;
        } else {
            if (r->used == 184 * 9 || r->frame == 184) {
                r->broken = true;
                r->last = now;
                return G5_LISTEN;
            }
            int k = 0;
            if (r->used) {
                Mark p = r->pulse[r->used - 1];
                int step = ((now - p.first) * 3 + 3125) / 6250;
                if (step < 1 || step > 10)
                    r->broken = true;
                k = p.slot + (step > 0 ? step : 1);
            }
            // Leave room to have seen a start eight slots before this hit.
            if (!r->used) {
                r->origin = i;
                now = 0;
                if ((r->seen - 1 - 2 * h) * g < 8 * 2121 + g + r->motion)
                    r->broken = true;
            }
            r->pulse[r->used++] = (Mark){now, now, k, depth};
            if (!r->due) {
                r->start = now;
                r->due = now + 8 * 2121 + 1000;
            }
        }
        r->last = now;
    }
    if (!r->due || now < r->due)
        return G5_LISTEN;
    r->due = 0;
    return decide(r);
}
