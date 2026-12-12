#pragma once
#include "node.h"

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

// Independent voltage integration for the calibrated GPIO experiment.
typedef struct {
    double time, volts, flux;
    unsigned span;
    bool high, below_zero;
} ReferenceNode;
void evolve(ReferenceNode *s, Board b, const Light *l, Load load, double end);
double capacitance(Board b, double volts);
void linear(ReferenceNode *, Board, const Light *, Load, double end);
Board specimen(int unit);
