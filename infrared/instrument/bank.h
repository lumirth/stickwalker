#pragma once
#include "placement.h"
#include "voltage.h"

// A gate starts at release. Light times are relative to that release.
// Only the initial high count reaches the reader. Voltages are for the observer.
int observe_bank(ReferenceNode *node, Board board, const Light *input, Setting setting,
                 double cycles_per_us, double voltage[9]);
