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
    double limit_ua;    // Positive source limit, zero for a linear load
} Load;

// Code 0 (FUN_DRV=00) at 3.3 V. Use the nominal 5 mA drive scale
// with the same 0.66 V knee as the 40 mA test point for code 3.
// A positive override in µS selects an uncapped comparison resistor.
#define DRIVER_KNEE .66
static inline Load drive_high(double background, double rail, double override_us) {
    if (override_us)
        return (Load){background, rail, override_us, 0};
    return (Load){background, rail, 5000 / DRIVER_KNEE, 5000};
}

double charge(Circuit c, double volts);
double voltage(Circuit c, Node node);
void share(Circuit c, Node *node, double sample_pf, double initial_volts);
void advance(Circuit c, Node *node, const Light *light, Load load, double until);
