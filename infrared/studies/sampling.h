#pragma once
#include "receive.h"
#include "voltage.h"

typedef enum { LEVEL, EDGE, SWEEP, VOLTAGE, BALANCED } Instrument;
enum { MAX_GATES = 6500 };
typedef struct {
    Gate gates[MAX_GATES];
    unsigned count, pull_ticks;
    bool below_zero; // Observer only, includes clipped runs of the charge solver
} Capture;

extern const Board reference;
void acquire(Capture *out, const Light *light, Board b, Instrument instrument, Policy policy,
             double until);

void verify_physics(void);
void margins(void);
void explore(bool csv);
void equality(void);
void cadences(void);
void shaping(void);
void feedback(bool plan);
void oscillator(void);
void joint_trials(void);
void electrical_margin(bool expanded);
void edge_trials(bool expanded);
