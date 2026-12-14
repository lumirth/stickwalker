#pragma once
#include "port.h"
#include "sampler.h"

// Price one foreground outside the sampler. The full S3 runs independently
// in sim/run. The cheaper host can explore many more assemblies per minute.
typedef struct {
    Timing timing;
    unsigned program_us;
    unsigned wake_us;       // RMT end to opening G5
    unsigned dispatch_us;   // game work and RTOS overhead, per turn
    unsigned decode_cycles; // per retained bank, including the lead-in
} Service;
typedef struct {
    unsigned tx, probes, invalid, wrong, bytes, calibrations, response_us;
    unsigned role, remote, local, view, received, sent;
    double request_us, elapsed_us;
    bool accepted;
} Score;

Service prices(Timing timing);
Score play(const Fixture *f, Service price, unsigned mode, bool refusal, const uint8_t *initial,
           uint8_t *final);
typedef enum { FIELD, FRINGE, WEAK, GLARE, DISTANCE, BEARING, DOME, TILT, SHADE } Study;
void field(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped,
           Study study);
void delayed_arrival(void);
void matches(void);
void route(void);
void trips(unsigned first, unsigned count, const char *timing, double noise_mv, bool lumped);
void cards(unsigned id, const char *timing, double noise_mv, bool lumped);
void play_heading(void);
void itinerary(const Fixture *fixture, Service service, const char *name, unsigned point);
Fixture draw(unsigned i, bool right, bool fringe, bool lumped, double noise_mv);
