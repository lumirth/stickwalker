#pragma once
#include "light.h"

// V, pF, pC, µA, µs. Set junction_scale to zero for a linear capacitor.
typedef struct {
    double supply, fixed_pf, junction_scale;
    double sensitivity; // µA per µW/cm² for this incident spectrum
} Circuit;

typedef struct {
    double time, charge;
    unsigned next;
    bool clipped; // Left the modeled reverse-bias range at least once
} Node;

typedef struct {
    double background;  // Includes signed leakage, positive discharges
    double bias;        // Voltage behind the pull or clamp
    double conductance; // µS, zero floats, +infinity clamps
} Load;

double charge(Circuit c, double volts);
double voltage(Circuit c, Node node);
void share(Circuit c, Node *node, double sample_pf, double initial_volts);
void advance(Circuit c, Node *node, const Light *light, Load load, double until);
