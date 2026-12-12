#pragma once
#include <stdbool.h>
#include <stdint.h>

// Times in µs. Light at the detector in µW/cm², linear inside each span,
// zero in the gaps. No serial clock, message boundaries or wire data.
typedef struct {
    double start, end, from, to;
} Span;

typedef struct {
    unsigned count;
    Span spans[184 * 9 * 3];
} Light;

typedef struct {
    double baud;
    double width;      // Full width at half maximum
    double rise, fall; // Full linear ramp durations
    double intensity;  // mW/sr along the ray
} Emitter;

typedef struct {
    double distance;     // cm
    double transmission; // Combined windows and projection
} Path;

double irradiance(Path path, double intensity);
double required_intensity(Path path, double threshold, double response);
void illuminate(Light *light, Span span);
// Local timing stays with the emitter, even if the path blocks all light.
typedef struct {
    double end, last_pulse_end;
} Transmission;

Transmission transmit(Light *light, Path path, Emitter tx, double start, const uint8_t *wire,
                      unsigned size);

// Cursor through a single source. Outside its spans the contribution is zero.
typedef struct {
    const Light *light;
    unsigned next;
} Ray;

double boundary(Ray *ray, double now);
Span incident(Ray *ray, Ray *other, double now, double end);
Path displaced(double axial_cm, double lateral_cm, double throughput);
