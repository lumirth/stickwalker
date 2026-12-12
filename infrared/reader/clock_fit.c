// Exact streaming alternative to the all-pairs calculation in listen.c.
#include "clock_fit.h"
#include "phase.h"
#include <assert.h>
#include <stdint.h>
#include <string.h>

static int compare(Ratio a, Ratio b) {
    int64_t x = (int64_t)a.ticks * b.slots;
    int64_t y = (int64_t)b.ticks * a.slots;
    return (x > y) - (x < y);
}
static Ratio larger(Ratio a, Ratio b) {
    return compare(a, b) > 0 ? a : b;
}
static Ratio smaller(Ratio a, Ratio b) {
    return compare(a, b) < 0 ? a : b;
}
void clock_start(ClockFit *c) {
    *c = (ClockFit){.lo = {PHASE_MIN, PHASE_DEN}, .hi = {PHASE_MAX, PHASE_DEN}};
    c->narrow_lo = c->lo;
    c->narrow_hi = c->hi;
}
bool clock_possible(const ClockFit *c) {
    return compare(c->lo, c->hi) <= 0;
}
bool clock_visible(const ClockFit *c) {
    return clock_possible(c) &&
           compare(larger(c->lo, c->narrow_lo), smaller(c->hi, c->narrow_hi)) > 0;
}
static Ratio slope(Ratio x, Ratio y) {
    assert(x.slots > y.slots);
    return (Ratio){x.ticks - y.ticks, x.slots - y.slots};
}

// New slots arrive in increasing order. On an upper hull, slopes decrease.
// Discard middle points below a chord, then prune ends whose supporting
// periods have already been excluded. Reverse both tests on a lower hull.
static void retain(ClockFit *c, ClockHull *h, Ratio x, int sign) {
    Ratio *v = h->point;
    int n = h->count;
    while (n >= 2 && sign * compare(slope(v[n - 1], v[n - 2]), slope(x, v[n - 1])) <= 0)
        n--;
    assert(n < 20 && "Recheck the train length and the lattice bound before extending a hull");
    v[n++] = x;
    Ratio left = sign > 0 ? c->hi : c->lo;
    Ratio right = sign > 0 ? c->lo : c->hi;
    while (n > 1 && sign * compare(slope(v[n - 1], v[n - 2]), right) <= 0)
        n--;
    int i = 0;
    while (i + 1 < n && sign * compare(slope(v[i + 1], v[i]), left) >= 0)
        i++;
    n -= i;
    if (i)
        memmove(v, v + i, n * sizeof(*v));
    h->count = n;
    if ((unsigned)n > c->peak)
        c->peak = n;
}

void clock_add(ClockFit *c, int first, int last, int slot, int g, int a) {
    if (!clock_possible(c))
        return;
    assert(slot >= 0 && slot < 1840 && 2 * a < g);
    Ratio s = {first, slot}, e = {last, slot};
    if (last - first >= g + 2 * a)
        c->narrow_hi = (Ratio){0, 1};
    ClockHull *h[] = {&c->first_min, &c->last_min, &c->first_max, &c->last_max};
    for (int j = 0; j < 4; j++) {
        for (int i = 0; i < h[j]->count; i++) {
            Ratio y = h[j]->point[i];
            Ratio d = slope(j % 2 ? e : s, y);
            if (j < 2)
                c->lo = larger(c->lo, (Ratio){d.ticks - g - a, d.slots});
            else
                c->hi = smaller(c->hi, (Ratio){d.ticks + g + a, d.slots});
            if (j == 0)
                c->narrow_lo = larger(c->narrow_lo, (Ratio){last - y.ticks - g - 2 * a, d.slots});
            if (j == 3)
                c->narrow_hi = smaller(c->narrow_hi, (Ratio){first - y.ticks + g + 2 * a, d.slots});
        }
    }
    if (!clock_possible(c))
        return;
    for (int j = 0; j < 4; j++)
        retain(c, h[j], j % 2 ? e : s, j < 2 ? -1 : 1);
}
