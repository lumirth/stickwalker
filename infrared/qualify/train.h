#pragma once
#include "pad.h"
#include "peer.h"
#include "sampler.h"

// A native Stick receiving one burst. Only setup() binds the sampler to the circuit.
typedef struct {
    Pad pad;
    Light light;
    Responses *responses;
} Source;

typedef struct {
    int bytes;
    bool complete, correct;
    unsigned lost, extra;
} TrainScore;

Sampler setup(Source *source, Timing cost);
TrainScore send_train(Sampler *s, const Receiver *rx, Emitter tx, unsigned delay,
                      const uint8_t *input, unsigned size);
Emitter walker(double peak);
extern const uint8_t examples[8];
void payload(uint8_t bytes[136], unsigned seed);
