#include "envelope.h"
#include <assert.h>
#include <math.h>

typedef struct {
    double lo, hi;
} Range;

static bool intersect(Range *a, Range b) {
    a->lo = fmax(a->lo, b.lo);
    a->hi = fmin(a->hi, b.hi);
    return a->lo <= a->hi;
}

// Each reading constrains a single slot because aperture + pulse < bit.
// Given timing and background, a lit slot constrains one shared gain.
// An optional pulse can always be absent. Therefore intersect only forced
// slots, then project each optional slot against that final intersection.
// This covers all bit strings without enumerating their Cartesian product.
static void trial(Envelope *out, const Sample *x, unsigned n, double a, double w, double e,
                  double origin, double bit, double dark) {
    Range gain = {0, INFINITY}, optional[8] = {0};
    int skip = 0;
    unsigned j = 0;
    while (j < n && x[j].center < origin - bit / 2) {
        if (!x[j].missing && fabs(dark - x[j].code) > e)
            return;
        j++;
    }
    for (unsigned i = 0; j < n; i++) {
        double t = origin + i * bit;
        bool blank = i % 10 != 0;
        Range pulse = {0, INFINITY};
        while (j < n && x[j].center < t + bit / 2) {
            Sample m = x[j++];
            if (m.missing)
                continue;
            double d = dark - m.code;
            double f = fmin(w, fmax(0, (a + w) * .5 - fabs(t - m.center))) / w;
            if (fabs(d) > e)
                blank = false;
            // A zero only bounds gain below. A ten only bounds it above.
            if (f > 0) {
                if (m.code < 10)
                    pulse.lo = fmax(pulse.lo, (d - e) / f);
                if (m.code > 0)
                    pulse.hi = fmin(pulse.hi, (d + e) / f);
            } else if (fabs(d) > e)
                pulse.hi = -1;
        }
        if (!blank && (i % 10 == 9 || !intersect(&gain, pulse)))
            return;
        if (i > 0 && i < 9 && blank) {
            optional[i - 1] = pulse;
            skip |= 1 << (i - 1);
        }
    }
    int flash = 255 ^ skip;
    for (int i = 0; i < 8; i++)
        if ((skip & (1 << i)) && intersect(optional + i, gain))
            flash |= 1 << i;
    out->fits++;
    out->can_flash |= flash;
    out->can_skip |= skip;
    out->min_gain = fmin(out->min_gain, gain.lo);
    out->max_gain = fmax(out->max_gain, gain.hi);
    out->min_bit = fmin(out->min_bit, bit);
    out->max_bit = fmax(out->max_bit, bit);
}

Envelope explain(const Sample *x, unsigned n, double aperture, double width, double error) {
    assert(aperture >= width && aperture + width <= 4.5 && error >= .5);
    Envelope out = {.min_gain = INFINITY, .min_bit = INFINITY};
    // Condition on a visible first start after idle. A flat record also
    // admits silence. Don't infer a byte before all its data can arrive.
    int peak = 0;
    for (unsigned i = 0; i < n; i++)
        if (!x[i].missing && x[i].code > peak)
            peak = x[i].code;
    if (peak == 10)
        return out; // high-censored baseline needs a wider search
    for (int q = -2; q <= 2; q++) {
        double dark = peak + q * .25;
        unsigned i = 0;
        while (i < n && (x[i].missing || dark - x[i].code <= error))
            i++;
        if (i == n || x[n - 1].center - x[i].center < 76)
            continue;
        for (int k = -90; k <= 90; k++) {
            double origin = x[i].center + .025 * k;
            for (int r = -90; r <= 90; r++)
                trial(&out, x, n, aperture, width, error, origin, 1e6 / 115200 * (1 + r * .0002),
                      dark);
        }
    }
    return out;
}
