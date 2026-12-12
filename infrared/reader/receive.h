#pragma once
#include <stdbool.h>
#include <stdint.h>

// A gate is one integration and readout, starting at release. The instrument
// reports an integer code at ready. Lower codes mean earlier falls or lower
// voltages. A missing sample supplies no constraint. All times are local µs.
typedef struct {
    double release, ready;
    int code;
    bool missing;
} Gate;

enum { CALIBRATION = 4, MAX_WIRE = 136 };
typedef enum { FIXED, LOCKED, GUARDED } Policy;
typedef struct {
    Policy policy;
    double delay; // time required to act after delivery
    double anchor;
    bool locked;
} Schedule;

// Called immediately after a result becomes available, with the earliest
// uncommitted release. The scheduler cannot see the node or the transmitter.
double plan(Schedule *s, const Gate *prefix, unsigned count, double earliest);

typedef struct {
    unsigned explanations, min_bytes, max_bytes;
    uint8_t wire[MAX_WIRE], unknown[MAX_WIRE];
    bool pending, activity, calibrated, fragile;
} Estimate;

typedef enum { STATIONARY, ONE_FALSE_HIT } Hypothesis;

// Search a single contiguous 8N1 burst. min_span bounds the duration for
// which a pulse can be detected as the integration window slides past it.
Estimate infer(const Gate *gates, unsigned count, double deadline, double min_span,
               Hypothesis model);
bool resolved(const Estimate *e);
