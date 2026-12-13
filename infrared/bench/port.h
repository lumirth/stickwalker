#pragma once
#include "pad.h"
#include "pair.h"

// The bench supplies one digital input and consumes actual high and low
// intervals, in 240 MHz ticks. Only the observer can inspect the peer.
typedef struct Port Port;

typedef struct {
    Board board;
    Disturbance light;
    Trial path;
    double intensity; // IR928 radiant intensity, mW/sr
    double response;  // Peer response at 940 nm relative to 875 nm
    double echo;      // Irradiance on this G5 per mW/sr of our own light
    double period;    // Console poll interval in µs
    uint32_t seed;
    bool plain, older;
} Fixture;

Fixture fixture(void);
Port *port_new(const Fixture *f, unsigned mode);

// Cross-language setup for the physical unit, including the installed diode.
typedef struct {
    double pf, pull, falling, rising, supply, leakage;
    double sensitivity, dc, ripple, hz, noise, cm, loss, yaw, stagger;
} Setup;
Port *port_k150(const Setup *, unsigned mode);
void port_free(Port *p);
bool port_step(Port *p, uint64_t ticks, unsigned pin);
void port_send(Port *p, uint64_t ticks, const uint32_t *words, unsigned count);
unsigned port_result(Port *p);
unsigned port_sent(Port *p);
unsigned port_received(Port *p);
const char *port_verify(const Port *p, const uint8_t *before, const uint8_t *after);
