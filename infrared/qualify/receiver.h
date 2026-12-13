#pragma once
#include "sampler.h"

void check_radio(void);
void sensitivity(bool deep);
void stability(void);
void diversity(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped);
