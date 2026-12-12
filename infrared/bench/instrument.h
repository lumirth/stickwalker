#pragma once
#include "bank.h"
#include "listen.h"
#include "peer.h"
#include "voltage.h"

typedef struct {
    int unit, period, contrast, motion, binary;
    unsigned half_wave;
    double background, echo, shift, reset_conductance, step, mv, ripple;
    bool adapt, split, tune, one_phase, assist;
    enum ReadBank bank;
} Scene;
typedef struct {
    // Reuse a quiet measurement only at an exact electrical fixed point.
    ReferenceNode fixed;
    Setting setting;
    double background, threshold;
    int code;
    bool cached;
} Quiet;
typedef struct {
    Scene scene;
    Board board;
    ReferenceNode node;
    Quiet rest[2];
    double change_at;
    Light input, local;
    Ray reflection;
    Listener rx;
    Placement placement;
    double voltage[9]; // Observer only
    double next, release, hz, ready;
    unsigned gates, saturated, tx_gates, clipped, searches, turns;
    bool sending;
    unsigned pending;
    int last_code;
    uint8_t packet[184];
} Scope;
Scope *instrument(Scene scene, double rate, double gain, double start);

void sending(Scope *, Emitter, double, const uint8_t *, unsigned);
int sample_scope(Scope *, Span, bool);
void probe_phases(Scene, Path);
