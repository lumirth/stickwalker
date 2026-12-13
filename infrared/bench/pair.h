#pragma once
#include "session.h"

// The player places the chosen landmarks. Distance runs from the front
// of one device to the other (including a diode dome, when fitted).
typedef struct {
    enum { AXES, DIODES, CASES } sight;
    double window;     // one pass through one original shell
    double tip[2];     // projection from the header in cm
    unsigned inverted; // rotate either device 180° about its optical axis
    bool clear;        // remove the shadow cast by the diode itself
} Mount;
extern const Mount trimmed;

typedef struct {
    Mount mount;
    Lamp lamp;
    double height; // right sight above the left, cm
    double cm, lateral, yaw, throughput;
    double drive[2];       // Independent optical output factors, not battery voltages
    double sensitivity[2]; // Independent threshold factors
    double dc, khz, drift, alternate;
    bool filtered, broad, port_floor;
    int width_limit; // -1 short, +1 long, 0 typical
    double latency[2], multiple;
    RecoveryOrigin origin;
    unsigned work, program_us;
    bool ram;
    Sends *history;
    double stagger;
    unsigned id;
} Trial;

typedef struct {
    bool complete;
    unsigned retries;
    double linked, elapsed, disconnected;
} Result;

typedef struct {
    // Source intensity explicitly chosen by each experiment. Response
    // converts Stick light to peer-equivalent irradiance only for a KOI.
    double stick_mw_sr, boost;
    unsigned mask; // bit 0 left, bit 1 right
    double response, service;
    unsigned n, passed, wrong, phantom, rejected, received, retries;
    double max_delta, request_delay;
    Scene scene[2];
    unsigned later, uncertain, invalid, borrowed_train, searches;
    unsigned accepted, triple, independent, faint, flashes, peak;
    int needed, single, multiple;
    char requester;
    bool verbose;
} Comparison;

extern const Trial facing;
enum { DS_POINTS = 12, MEETING_POINTS = 13 };
Trial placement(unsigned point);
extern const double diagnostic_mw_sr;
void configure_endpoint(Endpoint *, Trial, unsigned side, unsigned sticks);
Path optical_path(Trial, unsigned side, unsigned sticks);
Result trial(bool report, const char *name, bool ds, Trial, Comparison *);
Result run(bool report, const char *name, bool ds, Trial);
void study(bool ds, bool report, Comparison *);
void check_ports(void);
void aiming(void);
