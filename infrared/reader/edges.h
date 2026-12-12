#pragma once
#include <stdint.h>

// First visible run in a regular, uninterrupted record. Bit j in origins
// means the first run could be slot j (zero is start). Under start zero,
// data bits in lit have a run, those in hidden might fit between samples.
// These are outer bounds. A surviving alternative need not be realizable.
typedef struct {
    unsigned origins, lit, hidden;
    int byte;      // -1 unless start and all eight bits are established
    int universal; // conditional on start zero, every phase covered
} EdgeDecision;

// A common interval of offsets must register. Each side can extend
// by the given number of CPU ticks. All hits lie within +/-600 ticks
// of a slot reference. See alternatives.md for the observation requirements.
typedef struct {
    int left, right;
} EdgeMotion;
EdgeDecision edge_read(const int8_t *code, int count, int cadence, EdgeMotion motion);
