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
    Span spans[136 * 9 * 3];
} Light;

typedef struct {
    double baud;
    double width;     // Full width at half maximum
    double edge;      // Duration of each linear ramp
    double intensity; // mW/sr along the ray
} Emitter;

typedef struct {
    double distance;     // cm
    double transmission; // Combined windows and projection
} Path;

double irradiance(Path path, double intensity);
double required_intensity(Path path, double threshold, double response);
void illuminate(Light *light, Span span);
double transmit(Light *light, Path path, Emitter tx, double start, const uint8_t *wire,
                unsigned size);

typedef struct {
    double threshold; // In-band equivalent µW/cm²
    double response;  // Relative to in-band for this source
    double residual;  // In-band equivalent background after rejection
    double ready;     // End of blanking, absolute time
    double rxd_width;
    double baud;
} Receiver;

typedef struct {
    unsigned edges, errors, count;
    uint8_t wire[256];
    double at[256];
} Reception;

// Observe one listen interval, starting idle and ending at 'until'.
Reception receive(const Light *light, Receiver rx, double until);
