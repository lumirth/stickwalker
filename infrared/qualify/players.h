#pragma once
#include "../../tests/game.h"
#include "walker.h"

// Byte-level H8 controls share one Timer W scheduler. All times in GRID_HZ ticks.
void deliver(Walker *w, Burst burst);
void expire(Walker *w, unsigned elapsed);

// Open the production game behind the host ABI. Load both instances
// before starting threads. Prepare independent saves through real sends.
const Game *game_instance(unsigned index);
void start_walk(uint8_t *image, uint32_t seed, uint8_t id);
