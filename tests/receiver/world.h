#pragma once
#include "node.h"
#include "receive.h"

typedef enum { LEVEL, EDGE, SWEEP, VOLTAGE, BALANCED } Instrument;
// Nonzero step selects the independent voltage-domain calculation.
// All options are conditional experiments, never passed to the decoder.
typedef struct {
    double step, tail_us, extra_forward_pf, hysteresis;
    double gain_scale; // zero selects the reference temperature
    bool figure5, smooth_cap, bias_gain, nonlinear_pull, forward;
} Physics;
typedef struct {
    Circuit diode;
    Physics physics;
    double threshold, background, pull_kohm, tick, sample_pf;
    double window, reset, delivery, action, conversion;
    double drive_conductance;
    double ripple;    // peak µA change from ambient across gates
    unsigned reserve; // shorten the calibrated pull by this many ticks
    double jitter_from, jitter_until;
    double jitter; // µs excursion of pull onset across gates
} Board;

enum { MAX_GATES = 6500 };
typedef struct {
    Gate gates[MAX_GATES];
    unsigned count, pull_ticks;
    bool below_zero; // Observer only, includes clipped runs of the charge solver
} Capture;

extern const Board reference;
void acquire(Capture *out, const Light *light, Board b, Instrument instrument, Policy policy,
             double until);

// Independent voltage integration for the calibrated GPIO experiment.
typedef struct {
    double time, volts, flux;
    unsigned span;
    bool high, below_zero;
} ReferenceNode;
void evolve(ReferenceNode *s, Board b, const Light *l, Load load, double end);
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
