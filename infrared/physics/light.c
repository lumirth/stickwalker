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

Transmission transmit(Light *light, Path path, Emitter tx, double start, const uint8_t *wire,
                      unsigned size) {
    double peak = irradiance(path, tx.intensity);
    double half_ramps = (tx.rise + tx.fall) / 2;
    assert(tx.baud > 0 && tx.width > half_ramps && tx.rise >= 0 && tx.fall >= 0);
    double bit = 1e6 / tx.baud;
    assert(tx.width + half_ramps < bit);
    double last = start;
    for (unsigned i = 0; i < size; i++) {
        unsigned frame = wire[i] << 1; // Start low, stop high (no pulse)
        for (unsigned slot = 0; slot < 9; slot++) {
            if (frame & (1u << slot))
                continue;
            double t = start + (10 * i + slot) * bit;
            last = t + tx.width + half_ramps;
            if (!peak)
                continue;
            if (tx.rise)
                illuminate(light, (Span){t, t + tx.rise, 0, peak});
            illuminate(light, (Span){t + tx.rise, last - tx.fall, peak, peak});
            if (tx.fall)
                illuminate(light, (Span){last - tx.fall, last, peak, 0});
        }
    }
    return (Transmission){start + size * 10 * bit, last};
}

Path displaced(double axial_cm, double lateral_cm, double throughput) {
    assert(axial_cm > 0);
    double d = hypot(axial_cm, lateral_cm);
    return (Path){d, throughput * axial_cm / d};
}

double boundary(Ray *ray, double now) {
    while (ray->light && ray->next < ray->light->count) {
        Span s = ray->light->spans[ray->next];
        if (now < s.start)
            return s.start;
        if (now < s.end)
            return s.end;
        ray->next++;
    }
    return INFINITY;
}

static void add(Span *total, Ray *ray) {
    double next = boundary(ray, total->start);
    assert(total->end <= next && "Split the illumination at each source boundary");
    if (isinf(next))
        return;
    Span s = ray->light->spans[ray->next];
    if (s.start > total->start)
        return;
    // Preserve exact plateaus and the endpoints of falling ramps.
    double u = (total->start - s.start) / (s.end - s.start);
    double v = (total->end - s.start) / (s.end - s.start);
    total->from += s.from + u * (s.to - s.from);
    total->to += total->end == s.end ? s.to : s.from + v * (s.to - s.from);
}

Span incident(Ray *ray, Ray *other, double now, double end) {
    assert(end > now);
    Span total = {now, end, 0, 0};
    add(&total, ray);
    add(&total, other);
    return total;
}
