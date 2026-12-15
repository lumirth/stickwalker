#pragma once
#include "program.h"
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
    double edge_us;   // RMT edge to full light (and back)
    double echo;      // Irradiance on this G5 per mW/sr of our own light
    double launch;    // first probe in the shared wall clock (zero for the live firmware)
    double console_delay; // Console start relative to launch, µs
    double period;    // Console poll interval in µs
    double byte_work; // CPU work between SPI transfers in µs
    uint32_t seed;
    bool compressed, older, right, lumped;
} Fixture;

Fixture fixture(void);
Port *port_new(const Fixture *f, unsigned mode);
Result originals(const Fixture *f, unsigned mode, bool refusal, const uint8_t *image,
                 uint8_t *retained);
Result original_visit(const Fixture *f, const uint8_t *left, const uint8_t *right);
Port *port_stick(const Fixture *);
double port_finished(const Port *);

// Cross-language setup for the physical unit, including the installed diode.
typedef struct {
    double pf, pull, falling, rising, supply, leakage;
    struct {
        double cm, loss, yaw, dc, ripple, hz, noise, sensitivity, stagger, wiring_pf, drive, drift;
        Coupling coupling;
        Turn turn;
        uint8_t cover;
        int8_t width;
        bool older, filtered;
    } scene;
    bool bare;
} Setup;
// One quiet interval on a socket contact. A bare contact still has
// pad, trace and connector capacitance.
double port_bias(const Setup *, double volts, unsigned load, double us);
Port *port_k150(const Setup *, unsigned mode);
Port *port_twin(const Setup *, bool right);
const Span *port_emission(const Port *, unsigned *count);
const char *port_verify_partner(const Port *port, const uint8_t *before);
void port_illuminate(Port *target, const Span *pulses, unsigned count);
void port_free(Port *p);
bool port_step(Port *p, uint64_t ticks, unsigned pin);
unsigned port_sample(Port *p, const Program *program);
void port_send(Port *p, uint64_t ticks, const uint32_t *words, unsigned count);
unsigned port_result(Port *p);
// Compare a publication to the peer ledger after the receiver has decided.
bool port_matches(const Port *, uint64_t opened, const uint8_t *wire, unsigned n);
unsigned port_probes(const Port *);
unsigned port_role(const Port *);
double port_request(const Port *);
unsigned port_sent(Port *p);
unsigned port_received(Port *p);
const char *port_verify_transfer(const Port *p, const uint8_t *image, const uint8_t *tx,
                                 unsigned sent, const uint8_t *rx, unsigned received);
// Compare the successful handshake and everything since it, after both
// games have been free to search. Used for meetings and card refusals.
const char *port_verify_contact(const Port *p, const Traffic *local);
const char *port_verify(const Port *p, const uint8_t *before, const uint8_t *after);
