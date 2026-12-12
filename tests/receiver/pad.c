#include "pad.h"
#include <assert.h>
#include <math.h>

// 600 cycles. Move the pull write relative to the first dedicated read
// while preserving the remaining instruction budget. Assume complete recharge
// before the next release. The compiled probe tests finite drive.
static int group(InstrumentPad *p, unsigned first, bool light) {
    Circuit c = p->circuit;
    Node n = {.time = p->release, .charge = p->full};
    double hz = 240 * p->rate;
    double onset = p->release + (548 - first) / hz;
    advance(c, &n, &p->incident, (Load){.background = p->pull.background}, onset);
    p->clipped += light && n.clipped;
    if (n.charge <= p->threshold)
        return 0;
    for (unsigned k = 0; k < 10; k++) {
        advance(c, &n, &p->incident, p->pull, p->release + (548 + k) / hz);
        if (n.charge <= p->threshold)
            return k;
    }
    return 10;
}

void prepare_pad(InstrumentPad *p, double rate, double gain, double start) {
    *p = (InstrumentPad){.rate = rate,
                         .release = start,
                         .next = start + 2.5 / rate,
                         .circuit = {3.3, 2, 1, gain},
                         .pull = {0, 0, 1000. / 45}};
    p->full = charge(p->circuit, 3.3);
    p->threshold = charge(p->circuit, 1.65);
    p->reader.cadence = 2.5;
    p->first = 7;
    p->cached = -1;
}

// Calibration is part of reception. Use only observed groups. Four
// consecutive gates span more than one bit, so even a stream of zero
// bytes supplies an unaffected gate under the short-pulse model.
static void calibrate(InstrumentPad *p, int code) {
    if (code > p->peak)
        p->peak = code;
    if (++p->trials < 4)
        return;
    if (p->peak == 10 && p->first + 10 <= 70)
        p->first += 10;
    else if (p->peak < 9 && p->first >= 7u + 9 - p->peak)
        p->first -= 9 - p->peak;
    else if (p->peak >= 3 && p->peak < 10)
        p->reader.quiet = p->peak;
    else if (p->peak == 10 && p->first < 70)
        p->first++;
    p->cached = -1;
    p->trials = p->peak = 0;
}

// Called once per continuous piece of illumination. A gate straddling
// local transmission is unavailable, even if its end would be visible.
int sample_pad(InstrumentPad *p, Span input, bool muted) {
    assert(input.end <= p->next);
    if (muted) {
        p->reader.active = false;
        p->reader.used = 0;
        p->incident.count = 0;
        p->release = input.end;
        p->next = p->release + 2.5 / p->rate;
        return G5_LISTEN;
    }
    if (input.from || input.to)
        illuminate(&p->incident, input);
    if (input.end < p->next)
        return G5_LISTEN;
    // An ideal reset makes repeated empty exposures identical. Cache
    // the circuit result only, never substitute the estimated background.
    int code;
    if (p->incident.count)
        code = group(p, p->first, true);
    else {
        if (p->cached < 0 || p->cached_background != p->pull.background) {
            p->cached = group(p, p->first, false);
            p->cached_background = p->pull.background;
        }
        code = p->cached;
    }
    p->gates++;
    p->incident.count = 0;
    double center = p->release * p->rate + 1.15;
    p->release = p->next;
    p->next += 2.5 / p->rate;
    if (!p->reader.quiet) {
        if (!p->missed)
            calibrate(p, code);
        return G5_LISTEN;
    }
    p->last = (Sample){center, code, p->missed};
    return observe(&p->reader, p->last);
}
