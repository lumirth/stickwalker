#include "peer.h"
#include <assert.h>
#include <math.h>

// Kodenshi timing from p. 2 of each sheet. The 2011 A typical latency
// equals the 2008 maximum. Use the same conditional IrPHY input and output
// levels across parts. NAN means no independent low-input specification.
const Part koi6002a = {{115200, 1.7, .02, .02, 3.6}, NAN, 9, 100, {1.6, 1.9, .6, .6, 1, 4}};
const Part koi6002ae = {{115200, 1.7, .05, .1, 3.6}, NAN, 9, 60, {1.5, 1.8, .1, .15, 1.4, 4}};
const Part koi6713bt = {{115200, 1.9, .05, .1, 3.6}, NAN, 9, 60, {1.5, 2, .6, .6, 1.4, 3}};
const Part hsdl = {{115200, 1.6, .4, .4, 8}, 1, 8.1, 70, {0, 0, 0, 0, 0, 0}};

double pulse_limit(Part *part, int sign) {
    assert((sign == -1 || sign == 1) && part->limits.short_tx > 0 &&
           "Provide this part's pulse limits before sweeping the two endpoints");
    part->tx.width = sign < 0 ? part->limits.short_tx : part->limits.long_tx;
    part->tx.rise = part->limits.rise;
    part->tx.fall = part->limits.fall;
    return sign < 0 ? part->limits.short_rx : part->limits.long_rx;
}

// IrPHY v1.4 Appendix B, table 8. Input-referred RMS in µW/cm².
// Keep the operating point separate from the decision threshold.
double noise_rms(double ambient) {
    assert(ambient >= 0);
    // Approximate the noise bandwidth with the dominant first-order
    // low-pass pole. Its integrated squared gain is pi/2 times f3dB.
    double gain = 17.2e-9, bandwidth = 1.5707963267948966 * 250000;
    return hypot(2.44e-10, sqrt(2 * 1.602176634e-19 * gain * ambient * bandwidth)) / gain;
}

// Hypothesis using the two corner frequencies from that example. For an
// affine input x(t), each low-pass state follows x minus a lag plus a
// decaying exponential. Their difference has at most one turning point.
static const double fast = 6.283185307179586 * .250, slow = 6.283185307179586 * .0015;

static double response(double initial, double x, double slope, double rate, double dt) {
    return initial + slope * dt + (initial - x + slope / rate) * expm1(-rate * dt);
}

typedef struct {
    double x, slope, a, b;
} Ramp;

static double contrast(Ramp r, double t) {
    return response(r.a, r.x, r.slope, fast, t) - response(r.b, r.x, r.slope, slow, t);
}

static double crossing(Frontend *f, Span s, double threshold) {
    double dt = s.end - s.start;
    Ramp r = {s.from, (s.to - s.from) / dt, f->fast, f->slow};
    f->fast = response(r.a, r.x, r.slope, fast, dt);
    f->slow = response(r.b, r.x, r.slope, slow, dt);
    double first = r.a - r.b, last = f->fast - f->slow;
    double a = fast * (r.x - r.a) - r.slope, b = slow * (r.x - r.b) - r.slope;
    double lo = 0, hi = dt;
    if (a * b > 0 && fabs(a) > fabs(b)) {
        double turn = log(a / b) / (fast - slow);
        if (turn < dt) {
            if (a > 0)
                hi = turn;
            else
                lo = turn;
        }
    }
    if ((lo ? contrast(r, lo) : first) >= threshold ||
        (hi == dt ? last : contrast(r, hi)) < threshold)
        return INFINITY;
    for (unsigned i = 0; i < 36; i++) {
        double t = (lo + hi) / 2;
        if (contrast(r, t) < threshold)
            lo = t;
        else
            hi = t;
    }
    return s.start + hi;
}

Frontend settled(double background) {
    assert(background >= 0);
    return (Frontend){.fast = background, .slow = background, .background = background};
}

// A source already flickering when the player presses Connect has run
// through both poles. The amplitude and phase follow 1 / (1 + jωτ).
Frontend settled_lamp(double background, double peak, double hz, double phase) {
    Frontend f = settled(background);
    double w = hz * 2 * acos(-1.) / 1e6, a = w / fast, b = w / slow;
    f.fast += peak * (sin(phase) - a * cos(phase)) / (1 + a * a);
    f.slow += peak * (sin(phase) - b * cos(phase)) / (1 + b * b);
    return f;
}

// In the hard limit no crossing survives until full sensitivity. For
// finite loss, the threshold falls linearly from a multiple of the normal
// threshold at origin. The UART remains half duplex in both cases.
Recovery recovery(double tx_end, double origin, double duration, double initial_multiple) {
    assert(origin <= tx_end && duration > 0 && initial_multiple >= 1);
    double full = origin + duration;
    if (isinf(initial_multiple))
        return (Recovery){fmax(tx_end, full), full, 0};
    return (Recovery){tx_end, full, (initial_multiple - 1) / duration};
}

Pulse detect(Frontend *f, Detector d, Span s, Recovery rx) {
    assert(d.decision > 0 && d.rxd_width > 0 && s.end > s.start);
    f->overload |= fmax(s.from, s.to) > 500000;
    if (rx.loss_per_us && s.start < rx.full_at) {
        assert(!d.bandpass && "Use the direct detector for the linear sensitivity experiment");
        assert(s.end <= rx.full_at && "Split the input when full sensitivity returns");
        // Subtract the excess threshold. The difference is linear too,
        // including on a flat pulse while the threshold falls through it.
        s.from -= d.decision * rx.loss_per_us * (rx.full_at - s.start);
        s.to -= d.decision * rx.loss_per_us * (rx.full_at - s.end);
    }
    double t = INFINITY;
    if (d.bandpass) {
        s.from += f->background;
        s.to += f->background;
        t = crossing(f, s, d.decision);
    } else {
        if (!f->above && s.from >= d.decision)
            t = s.start;
        if (s.from < d.decision && s.to >= d.decision)
            t = s.start + (s.end - s.start) * (d.decision - s.from) / (s.to - s.from);
        f->above = s.to >= d.decision;
    }
    if (!isfinite(t))
        return (Pulse){0};
    if (t < rx.mute_until || t < f->low_until) {
        f->blanked++;
        return (Pulse){0};
    }
    f->edges++;
    f->low_until = t + d.rxd_width;
    return (Pulse){t, f->low_until};
}
