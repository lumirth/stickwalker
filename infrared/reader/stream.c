#include "stream.h"
#include <assert.h>
#include <math.h>

// Conditional experiment. Assume each pulse leaves at least one sample
// outside the quiet band and that no other event does. Enumerate ALL
// assignments of those readings to start/data slots. One pulse can leave
// multiple hits. No second hit is required, even at a reset.
static const double bit = 1e6 / 115200;
static const double drift = .018;
typedef struct {
    double lo, hi;
    int slot;
} Window;

// Hit i implies lo_i <= origin + slot_i * period <= hi_i. Eliminate
// origin by requiring every lower bound to meet every upper bound.
static int assign(const Stream *s, Window *w, unsigned i, int byte, double min_period,
                  double max_period) {
    if (i == s->used)
        return byte;
    int result = REFUSE;
    for (int k = i ? w[i - 1].slot : 0; k <= (i ? 8 : 0); k++) {
        double lower = min_period, upper = max_period;
        for (unsigned j = 0; j < i; j++) {
            int gap = k - w[j].slot;
            if (!gap) {
                if (w[i].lo > w[j].hi)
                    upper = -1;
            } else {
                lower = fmax(lower, (w[i].lo - w[j].hi) / gap);
                upper = fmin(upper, (w[i].hi - w[j].lo) / gap);
            }
            if (lower > upper)
                break;
        }
        if (lower > upper)
            continue;
        w[i].slot = k;
        int next = assign(s, w, i + 1, k ? byte & ~(1 << (k - 1)) : byte, lower, upper);
        if (next == REFUSE)
            continue;
        if (result != REFUSE && result != next)
            return AMBIGUOUS_FRAME;
        result = next;
    }
    return result;
}

int observe(Stream *s, Sample x) {
    assert(s->cadence >= 2 && s->cadence < 3 && s->quiet >= 3);
    // Aperture bounded by one period. Allow 2 us total optical duration
    // stretched by the same clock uncertainty as the serial stream.
    double extent = s->cadence + 2 * (1 + drift);
    if (x.missing && s->active)
        s->lost = true;
    if (!x.missing && x.code < s->quiet - 1) {
        if (!s->active) {
            s->active = true;
            s->starts++;
            s->lost = false;
            s->anchor = x.center;
        }
        assert(s->used < sizeof(s->hits) / sizeof(*s->hits));
        s->hits[s->used++] = x.center;
    }
    // Last possible data observation relative to the first start hit.
    if (!s->active || x.center < s->anchor + 8 * bit * (1 + drift) + extent)
        return G5_LISTEN;
    Window w[48];
    for (unsigned i = 0; i < s->used; i++)
        w[i] = (Window){s->hits[i] - extent / 2, s->hits[i] + extent / 2, 0};
    int result = s->lost ? REFUSE : assign(s, w, 0, 255, bit * (1 - drift), bit * (1 + drift));
    s->active = false;
    s->used = 0;
    if (result < 0)
        s->rejected++;
    return result;
}
