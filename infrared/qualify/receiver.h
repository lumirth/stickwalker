#pragma once
#include "sampler.h"
#include "voltage.h"

double radical(unsigned index, unsigned prime);
Board assembly(unsigned index);
Timing schedule_for(const char *name);

void check_radio(void);
void sensitivity(bool deep);
void stability(void);
void diversity(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped);
