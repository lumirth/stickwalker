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
    double threshold, background, pull_kohm, pull_up_kohm;
    struct {
        double ua, us; // pad leakage into the node is ua - us * V
    } leakage;
    double strength; // code-zero current and conductance scale, zero selects nominal
    double drive_conductance; // µS override for comparison with a linear reset
} Board;

// Independent voltage integration for the calibrated GPIO experiment.
typedef struct {
    double time, volts, flux;
    unsigned span;
    bool high, below_zero;
} ReferenceNode;
void evolve(ReferenceNode *s, Board b, const Light *l, Load load, double end);
double capacitance(Board b, double volts);
// Voltage immediately after a charge impulse. Includes the extra stored
// charge in forward bias. The caller handles clamping and the input latch.
double charged_voltage(Board b, double volts, double pc);
// Adaptive voltage solver for whole sessions. Same circuit as evolve().
void propagate(ReferenceNode *, Board, const Light *, Load, double end);
void linear(ReferenceNode *, Board, const Light *, Load, double end);
Board specimen(int unit);

// G5 stimulus. Bits 0 and 1 select FUN_PD and FUN_PU, bit 2 enables
// a high push-pull output. Pulls remain connected through recharge.
void pad_leakage(Board *board, double ua);
Load pad_load(Board b, unsigned pin);
