#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "pokewalker_host.h"

enum {
    IR_RING = 16384,
    IR_CAL = 10,
    IR_READS = 8,
    IR_PERIOD_MIN = 204, // room for 144 bytes, clock drift and the closing gap
    IR_PERIOD_MAX = 468,
    IR_STAMP = 4095,
    IR_GAP = 400 * 240, // µs to cycles at 240 MHz
    IR_HEAD = 512,      // retain weak leading characters before confirmation
    IR_DIP_MIN = 1024,  // 4.27–95.29 µs between dips, see measure.S
    IR_DIP_MAX = 22869,
    IR_ADVANCE = 128,  // signed step displacement in the diagnostic record
    IR_RETARD = 127,
    IR_EARLY = 0xcccc, // any of four successive counts greater than three
    IR_TRIGGER = 2,
};

typedef enum { OPEN, DOWN, UP } Bias;

typedef struct {
    Bias start, middle, finish;
    // Zero before and during select a single uninterrupted float.
    // The general schedule has three nonempty delays.
    int before, during, after;
    int stride;
} Exposure;

typedef enum { IR_DISCOVERY, IR_REPLY, IR_EITHER } IrDuty;

typedef struct {
    Exposure gate;
    unsigned period, quiet, spread;
    int min_after, max_after;
    IrDuty duty;
} Receiver;

// High counts from the quiet check we make before sending.
typedef struct {
    unsigned low, high;
    enum { IR_CENTERED, IR_RETUNED, IR_KEPT } action;
} IrCheck;

// More light reduces the high count on either edge. Moving a read
// later reduces it on a falling edge, and increases it on a rising edge.
static inline int ir_direction(Exposure gate)
{
    return gate.start == DOWN && gate.finish == UP ? -1 : 1;
}

// The sampler returns a count in the top four bits and the low twelve
// bits of elapsed CCOUNT. Arm and read use the same hot loop.
typedef void (*Probe)(void *, Exposure, uint16_t words[IR_CAL]);
bool ir_aim(Receiver *receiver, IrDuty duty, Probe probe, void *context);
IrCheck ir_refresh(Receiver *receiver, IrDuty duty, Probe probe, void *context);
int ir_decode(const Receiver *receiver, const uint16_t ring[IR_RING], unsigned first, unsigned end,
              uint8_t wire[PW_IR_CAPACITY]);
