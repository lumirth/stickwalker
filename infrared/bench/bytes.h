#pragma once
#include "../../tests/game.h"
#include "walker.h"

// Byte-level H8 controls share one Timer W scheduler. All times in GRID_HZ ticks.
void deliver(Walker *w, Burst burst);
void expire(Walker *w, unsigned elapsed);

// Load the production game behind the host ABI, one instance per process.
const Game *open_game(void);
void new_walk(uint8_t *image, uint32_t seed);
