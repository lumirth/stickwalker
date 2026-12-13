#pragma once
#include "walker.h"

// Byte-level H8 controls share one Timer W scheduler. All times in GRID_HZ ticks.
void deliver(Walker *w, Burst burst);
void expire(Walker *w, unsigned elapsed);
