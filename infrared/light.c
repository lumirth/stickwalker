#include "light.h"
#include <assert.h>
#include <math.h>

double irradiance(Path path, double intensity) {
    assert(path.distance > 0 && path.transmission >= 0 && path.transmission <= 1 && intensity >= 0);
    return 1000 * intensity * path.transmission / (path.distance * path.distance);
}

double required_intensity(Path path, double threshold, double response) {
    assert(threshold > 0 && response >= 0);
    double gain = irradiance(path, 1) * response;
    return gain ? threshold / gain : INFINITY;
}

void illuminate(Light *light, Span span) {
    assert(span.start >= 0 && span.end > span.start && span.from >= 0 && span.to >= 0);
    assert(!light->count || light->spans[light->count - 1].end <= span.start);
    assert(light->count < sizeof(light->spans) / sizeof(Span));
    light->spans[light->count++] = span;
}

double transmit(Light *light, Path path, Emitter tx, double start, const uint8_t *wire,
                unsigned size) {
    double peak = irradiance(path, tx.intensity);
    assert(tx.baud > 0 && tx.width > tx.edge && tx.edge >= 0);
    double bit = 1e6 / tx.baud;
    assert(tx.width + tx.edge < bit);
    for (unsigned i = 0; i < size && peak; i++) {
        unsigned frame = wire[i] << 1; // Start low, stop high (no pulse)
        for (unsigned slot = 0; slot < 9; slot++) {
            if (frame & (1u << slot))
                continue;
            double t = start + (10 * i + slot) * bit;
            if (tx.edge)
                illuminate(light, (Span){t, t + tx.edge, 0, peak});
            illuminate(light, (Span){t + tx.edge, t + tx.width, peak, peak});
            if (tx.edge)
                illuminate(light, (Span){t + tx.width, t + tx.width + tx.edge, peak, 0});
        }
    }
    return start + size * 10 * bit;
}

typedef struct {
    bool active;
    double start, low_until;
    uint8_t byte;
} Serial;

static void finish(Serial *s, Reception *out, double bit, double until) {
    double at = s->start + 10 * bit;
    if (s->active && at <= until) {
        assert(out->count < sizeof(out->wire));
        out->at[out->count] = at;
        out->wire[out->count++] = s->byte;
    }
    s->active = false;
}

// Active-low RXD one-shot. The H8 inverts RXD before IrDA pulse detection.
// Use the nearest local bit slot as a hypothesis for SCI3 phase tolerance.
static void detect(Serial *s, Reception *out, Receiver rx, double t, double until) {
    if (t < rx.ready || t < s->low_until || t > until)
        return;
    s->low_until = t + rx.rxd_width;
    out->edges++;
    double bit = 1e6 / rx.baud;
    if (s->active) {
        long slot = lround((t - s->start) / bit);
        if (slot < 9) {
            if (slot > 0)
                s->byte &= ~(1u << (slot - 1));
            return;
        }
        if (slot == 9) {
            out->errors++;
            s->active = false;
            return;
        }
        finish(s, out, bit, until);
    }
    s->start = t;
    s->byte = 0xff;
    s->active = true;
}

Reception receive(const Light *light, Receiver rx, double until) {
    assert(rx.baud > 0 && rx.response >= 0 && rx.threshold > 0 && rx.rxd_width > 0);
    Serial s = {0};
    Reception out = {0};
    if (rx.residual >= rx.threshold || !rx.response)
        return out; // No rising contrast
    double threshold = (rx.threshold - rx.residual) / rx.response;
    bool high = false;
    for (unsigned i = 0; i < light->count; i++) {
        Span a = light->spans[i];
        if (a.start > until)
            break;
        if (i && a.start > light->spans[i - 1].end)
            high = false;
        if (!high && a.from >= threshold)
            detect(&s, &out, rx, a.start, until);
        if (a.from < threshold && a.to >= threshold)
            detect(&s, &out, rx,
                   a.start + (a.end - a.start) * (threshold - a.from) / (a.to - a.from), until);
        high = a.to >= threshold;
    }
    finish(&s, &out, 1e6 / rx.baud, until);
    return out;
}
