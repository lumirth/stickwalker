#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum { STOP_END, PULSE_END } RecoveryOrigin;

typedef struct {
    double peak, phase, hz; // peak departure from DC, µW/cm²
} Lamp;

// Optional write-only observer of the programmed bursts on one endpoint.
typedef struct {
    double start, end, last_off;
    unsigned count;
    uint8_t wire[184];
} Sent;
typedef struct {
    unsigned count;
    Sent entries[128];
} Sends;

// The player places the chosen landmarks. Distance runs from the front
// of one device to the other (including a diode dome, when fitted).
typedef struct {
    enum { AXES, DIODES, GAP, CASES } sight;
    double window; // one pass through one original shell
    double tip[2]; // projection from the header in cm
    bool clear;    // remove the shadow cast by the diode itself
} Mount;
extern const Mount trimmed;

// Rotation of the right unit from an initial angular offset toward
// its final bearing. start_us uses the same wall clock as both radios.
typedef struct {
    double start_us, degrees;
} Turn;

typedef struct {
    Mount mount;
    Turn turn;
    Lamp lamp;
    double height; // right sight above the left, cm
    double cm, lateral, throughput;
    double yaw, pitch, roll; // degrees about the right sight
    double drive[2];         // Independent optical output factors, not battery voltages
    double sensitivity[2];   // Independent threshold factors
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
