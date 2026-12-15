#pragma once
#include "voltage.h"

// A neighboring net switches on its own clock. Its rising edge delivers
// C_mutual * ΔV to G5, the falling edge removes that much. A shared
// impedance can also move the input trip during the high phase.
typedef struct {
    double first_us, period_us, width_us;
    double edge_fc, level_mv;
} Coupling;

// The specimen stays with the player. The lamp and coupled net follow
// wall time, independent of every action of the sampler.
typedef struct {
    double ripple_ua, hz, phase; // sine amplitude, rate, phase in radians
    double trip_mv;              // bounded displacement in each drive cycle
    double release_fc;           // charge removed at output disable
    uint32_t seed;
    Coupling coupling;
} Disturbance;

typedef struct {
    Board board;
    Disturbance environment;
    ReferenceNode state;
    unsigned load;
    double offset;
    uint64_t edges;
    enum { JUNCTION, LUMPED } model;
} Pad;

// Form each time from the epoch so dividing an interval at a read can
// never change the time, the order or the number of edges.
static inline double pad_next_edge(const Pad *p) {
    const Coupling *c = &p->environment.coupling;
    return c->first_us + (p->edges / 2) * c->period_us + (p->edges & 1 ? c->width_us : 0);
}

static inline double pad_trip(const Pad *p) {
    return p->board.threshold + p->offset +
           (p->edges & 1 ? .001 * p->environment.coupling.level_mv : 0);
}

// Advance through incident light with the previous pin settings. Call
// pad_load_at after reaching the time at which the setting takes effect.
void pad_until(Pad *, const Light *, double end);
bool pad_load_at(Pad *, unsigned load);
