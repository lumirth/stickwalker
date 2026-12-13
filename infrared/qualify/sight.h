#pragma once
#include "pair.h"

Trial draw_position(unsigned id, bool fringe);
void tilt(Trial *position, unsigned id);
void sights(unsigned first, unsigned count);
