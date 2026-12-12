#pragma once
#include "stream.h"

// Desktop projection of a contiguous burst onto all possible first bytes.
// Bounds are the hull of surviving trials, not a probability interval.
typedef struct {
    unsigned fits;
    int can_flash, can_skip;
    double min_bit, max_bit, min_gain, max_gain;
} Envelope;

Envelope explain(const Sample *x, unsigned n, double aperture, double width, double error);
