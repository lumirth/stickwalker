#pragma once
#include "sampler.h"
#include "voltage.h"

Board assembly(unsigned index);
Timing schedule_for(const char *name);

void sockets(unsigned first, unsigned count);
void check_radio(void);
void sensitivity(bool deep);
void stability(void);
void diversity(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped);
