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

// The isolated instrument comparison grants an ideal reset and a clock.
// Keep these experimental freedoms out of the physical board.
typedef struct {
    Board board;
    double tick, sample_pf, window, reset, delivery, action, conversion;
    double ripple;    // peak µA change from ambient across gates
    unsigned reserve; // shorten the calibrated pull by this many ticks
    double jitter_from, jitter_until;
    double jitter; // µs excursion of pull onset across gates
} SamplingTrial;
extern const SamplingTrial ideal;
void acquire(Capture *out, const Light *light, SamplingTrial b, Instrument instrument,
             Policy policy, double until);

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
