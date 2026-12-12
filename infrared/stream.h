#pragma once
#include <stdbool.h>
#include <stdint.h>

// One exposure per entry. Times are local µs, code = initial high count.
// The instrument owns timing. No access to the light source or clock error.
typedef struct {
    double center;
    int code;
    bool missing;
} Sample;

enum { G5_LISTEN = -1, REFUSE = -2, AMBIGUOUS_FRAME = -3 };
typedef struct {
    double hits[48];
    unsigned used, starts, rejected;
    int quiet;
    double cadence;
    bool active, lost;
    double anchor;
} Stream;

// Return one 8N1 byte, G5_LISTEN, REFUSE or AMBIGUOUS_FRAME. No command or checksum priors.
int observe(Stream *s, Sample x);
