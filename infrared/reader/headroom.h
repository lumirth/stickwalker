#pragma once
#include <stdint.h>

// Host experiments. All times are local 240 MHz cycles. Float until
// read - pull, enable the pull and take ten consecutive reads at read.
typedef struct {
    int cadence, read, pull;
    // Last high minus selected read, at fixed pull. Zero for a
    // fallback or no reserve. Only a float margin if reset is fixed.
    int reserve;
} Exposure;

// Supply the initial high count on a quiet node. The search cannot see
// voltage, threshold, background, light history or the circuit parameters.
typedef int QuietCount(void *context, int read, int pull);
Exposure place_reads(QuietCount *count, void *context, int reserve_divisor);

// Reserve room before the final pull for an earlier electrical action.
Exposure place_after(QuietCount *count, void *context, int reserve_divisor, int lead);

// Extra float time to the transition at each of the nine high reads.
// Entry d refers to the first low read of a flash of depth d. Zero
// means unbracketed. The last high is at extra, the first low at extra+3.
typedef struct {
    int extra[10];
} Boundaries;
Boundaries probe_boundaries(QuietCount *count, void *context, Exposure s);

// A single 8N1 character with no externally supplied slot assignments.
// Lower bounds in cycles on response width at each depth.
typedef struct {
    int width[10];
} Visibility;
Visibility visibility(const int8_t *code, int count, int quiet, int cadence);

// Sufficient retained fraction of the photocurrent for a one-count
// response at the same offset. One means no certified fade allowance.
// Assumes the passive pull model in inference.md. RC lower bound in ticks.
double retention(Exposure s, Boundaries b, int depth, double minimum_rc);
