#pragma once
#include "voltage.h"

// An instrument in its surroundings. The specimen stays with the player.
// Ripple follows wall time. The switching perturbation is constant from
// one assertion of output enable to the next, even across several reads.
typedef struct {
    double ripple_ua, hz, phase; // sine amplitude, rate, phase in radians
    double trip_mv;              // bounded displacement in each drive cycle
    double release_fc;           // charge removed at output disable
    uint32_t seed;
} Disturbance;

typedef struct {
    Board board;
    Disturbance environment;
    ReferenceNode state;
    unsigned load;
    double offset;
    enum { JUNCTION, LUMPED } model;
} Pad;

// Advance through incident light with the previous pin settings. Call
// pad_load_at after reaching the time at which the setting takes effect.
void pad_until(Pad *, const Light *, double end);
bool pad_load_at(Pad *, unsigned load);
