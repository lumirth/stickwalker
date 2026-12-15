#pragma once
#include "session.h"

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
Path path_at(Trial, unsigned side, unsigned sticks, double us);
Result trial(bool report, const char *name, bool ds, Trial, Comparison *);
Result run(bool report, const char *name, bool ds, Trial);
void study(bool ds, bool report, Comparison *);
void check_ports(void);
void aiming(void);
