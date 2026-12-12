#pragma once
#include "phase.h"
#include "stream.h"

// Desktop reader. One local 240 MHz clock. No caller-supplied framing,
// period, optical power, pulse phase, pulse width or expected payload.
typedef struct {
    unsigned cadence, used, lead, deadline, idle;
    int quiet, error;
    unsigned longest, borrowed, checked;
    double last;
    bool timed, active, blocked;
    int8_t code[128];
    Possibilities choices;
    unsigned starts, rejected, unsupported, ambiguous, inconsistent;
} Joint;

void joint_begin(Joint *r, unsigned cadence, int quiet, int error);
void joint_mute(Joint *r);
int joint_observe(Joint *r, Sample sample);
