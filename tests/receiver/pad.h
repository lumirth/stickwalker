#pragma once
#include "joint.h"
#include "node.h"
#include "stream.h"

// Reference instrument. Local time advances at rate relative to wall time.
// Only counts and local sample times cross into the reader.
typedef struct {
    Circuit circuit;
    Load pull;
    double rate, release, next, threshold, full;
    unsigned first, trials;
    int peak, cached;
    double cached_background, service;
    bool missed, turn;
    Light incident;
    Sample last;
    Stream reader;
    Joint joint;
    unsigned stride, tune_count;
    int error;
    unsigned clipped, gates;
} InstrumentPad;
void prepare_pad(InstrumentPad *p, double rate, double gain, double start);
void use_joint(InstrumentPad *p, unsigned stride);
void load_specimen(InstrumentPad *p, int unit);
void prepare_specimen(InstrumentPad *p, int unit);
int sample_pad(InstrumentPad *p, Span input, bool muted);
int pad_code(InstrumentPad *p, const Light *light, unsigned read);
int read_gate(InstrumentPad *p, Ray *r, bool muted);
