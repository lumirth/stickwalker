#include "listen.h"
#include "phase.h"
#include "stream.h"
#include <assert.h>
#include <math.h>

// Fixed drive and read bank. Explore free discharge first. If quiet
// clips high, find the latest APB-aligned pull giving <=5 highs.
// Bring the reads earlier without shifting either load transition.
static void ask(Placement *p) {
    int g = p->setting.period;
    p->index = (p->low + p->high) / 2;
    if (p->question == FIND_PULL) {
        // Move most of a long pull to the front. Keep at least 11
        // cycles on the final slope and room for the packed loop.
        int onset = 3 * p->index;
        int early = (g - 63 - onset) / 3 * 3;
        p->setting.early = p->split && early >= 12 ? early : 0;
        p->setting.pull = onset + p->setting.early;
    } else if (p->question == MOVE_READS)
        p->setting.read = p->index;
    p->count = 0;
}
void locate(Placement *p, int g) {
    assert(g >= 201 && g <= 339 && !(g % 3));
    *p = (Placement){.setting = {g, 0, g - 52, 0, 0, 0}};
}
static void center(Placement *p, int q) {
    p->high = p->setting.read;
    p->low = p->setting.pull + 7;
    // Earlier reads give more highs.
    if (q >= 5 || p->high - p->low <= 1) {
        p->ready = q > 0 && q < 9;
        p->failed = !p->ready;
        return;
    }
    p->question = MOVE_READS;
    if (q && p->setting.read - (5 - q) >= p->low) {
        p->setting.read -= 5 - q;
        p->index = p->setting.read;
        p->count = 0;
    } else
        ask(p);
}
static void search_up(Placement *p, int extra) {
    // Leave the electrical actions alone. A shallow slope can traverse
    // several consecutive reads on a small disturbance.
    p->setting.extra = extra;
    p->low = p->setting.up + 7 + 4 * extra;
    p->high = p->setting.period - 52 - 5 * extra;
    ask(p);
}
void answer(Placement *p, int q) {
    assert(!p->ready && !p->failed);
    int h = (1030 + p->setting.period / 2) / p->setting.period;
    if (++p->count == 3)
        p->previous = q;
    if (p->count == 4)
        p->first = q;
    if (p->count == 3 + h)
        p->neighbor = q > p->previous ? q : p->previous;
    if (p->count != 4 + h)
        return;
    if (p->first > q)
        q = p->first;
    // The other pair costs no new gates. At G=249 the two members
    // of a single pair always see the same parity.
    bool varies = !p->one_phase && p->neighbor != q;
    if (p->question == FREE_DISCHARGE && q > 5) {
        p->question = FIND_PULL;
        p->low = p->split ? 13 : 9;
        p->high = (p->setting.period - 59) / 3 + 1;
        ask(p);
    } else if (p->question == FIND_PULL) {
        if (q <= 5)
            p->low = p->index;
        else
            p->high = p->index;
        if (p->low + 1 < p->high) {
            ask(p);
            return;
        }
        if (p->low == (p->split ? 13 : 9)) {
            p->failed = true;
            return;
        }
        if (p->index != p->low) {
            ask(p);
            return;
        }
        if (p->tune && q >= 2 && p->setting.early >= 36) {
            // Same dose, different order. Later load attenuates more of the
            // background. A new high identifies a nearby count transition.
            p->initial = q;
            p->spread = varies;
            p->question = LATE_ONLY;
            p->probe = p->setting.early;
            p->setting.early = 0;
            p->setting.pull -= p->probe;
            p->count = 0;
        } else
            center(p, q);
    } else if (p->question >= LATE_ONLY) {
        if (p->question == LATE_ONLY)
            p->stable = !varies && q == p->initial + 1;
        if (p->question == LATE_ONLY && p->stable) {
            p->setting.early = p->probe - 12;
            p->setting.pull += p->setting.early;
            p->count = 0;
            p->question = MOVE_TWELVE;
            return;
        }
        p->spread |= varies;
        if (p->stable && p->spread) {
            p->setting.pull -= p->setting.early;
            p->setting.early = 0;
            center(p, p->initial + 1);
        } else if (p->question == MOVE_TWELVE && q == p->initial + 1) {
            // Step away from the new edge before keeping it.
            p->setting.early -= 12;
            p->setting.pull -= 12;
            p->count = 0;
            p->question = MOVE_AGAIN;
        } else if (p->question == MOVE_AGAIN && q == p->initial + 1) {
            center(p, q);
        } else {
            p->setting.pull += p->probe - p->setting.early;
            p->setting.early = p->probe;
            center(p, p->initial);
        }
    } else if (p->question == MOVE_READS) {
        if (p->setting.up)
            p->spread |= varies;
        if (q < 5)
            p->high = p->index;
        else
            p->low = p->index;
        if (q == 5 || p->low + 1 >= p->high) {
            if (p->assist && !p->setting.up && !p->setting.pull && q == 5 &&
                p->setting.read < 100) {
                p->fallback = p->setting.read;
                p->setting.up = (p->fallback + 4) / 3 * 3 - 6;
                search_up(p, p->bank == WIDE_BANK ? 3 : 0);
                return;
            }
            if (p->setting.up && !p->setting.extra && p->spread && p->bank == AUTO_BANK) {
                search_up(p, 3);
                return;
            }
            if (p->setting.up && (q < 3 || q > 7 || p->neighbor < 3 || p->neighbor > 7)) {
                p->setting.up = 0;
                p->setting.extra = 0;
                p->setting.read = p->fallback;
                q = 5;
            }
            p->ready = q > 0 && q < 9;
            p->failed = !p->ready;
        } else
            ask(p);
    } else if (q < 5) {
        p->low = 35;
        p->high = p->setting.read;
        p->question = MOVE_READS;
        ask(p);
    } else
        center(p, q);
}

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
    if (left > 0 && highs > 0 && mid < 9 && depth >= r->threshold) {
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
