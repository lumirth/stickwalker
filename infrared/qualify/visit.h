#pragma once
#include "play.h"

// Two actual game instances. Only the observer sees bytes. The world
// delivers each train as light on the other diode, in wall time.
typedef struct Visitor Visitor;
Score play_meeting(Visitor *, const Fixture *, Service, const uint8_t *, uint8_t *);
void reach(Visitor *, Port *, uint64_t tick, uint64_t earliest);
void shine(Visitor *, const Port *, const uint8_t *wire, unsigned n);
void heard(Visitor *, uint64_t begin, uint64_t end, const uint8_t *wire, unsigned n);
void visits(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped,
            bool mounted);
