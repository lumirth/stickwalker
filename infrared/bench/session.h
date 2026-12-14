#pragma once
#include "hgss.h"
#include "instrument.h"
#include "peer.h"
#include "walker.h"

typedef enum { STOP_END, PULSE_END } RecoveryOrigin;

typedef struct {
    double peak, phase, hz; // peak departure from DC, µW/cm²
} Lamp;

// All endpoint times except the walker's native counters are in µs.
typedef struct {
    double period, pause, spi_byte, dummy, processing, write_gap;
    bool partial; // Counterfactual: expose a prefix at every poll
    Hgss game;
    uint8_t fifo[0xb8];
    unsigned used;
    double last, busy_until;
    // Observer only. Compare the prefix before any SPI packet grouping.
    unsigned polls, lengths[16], observed, dropped;
    uint8_t stream[184];
} Cartridge;

enum { CARD_POLL_US = 4000, CARD_WORK_US = 4 };
Cartridge game_card(HgssJob *job, double period, double byte_work);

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

// Independent of UART packet boundaries. Observe exactly what each game wrote
// or consumed, including the one-byte probe before its partner began listening.
typedef struct {
    uint8_t data[65536];
    unsigned len;
} Stream;
typedef struct {
    Stream sent, received;
} Traffic;
void observe_bytes(Stream *, const uint8_t *, unsigned n);
void reseal(uint8_t *wire, unsigned n);
const char *transfer_error(const Hgss *ds, unsigned role, const Traffic *peer, const uint8_t *image,
                           const uint8_t *tx, unsigned sent, const uint8_t *rx, unsigned received);

typedef struct {
    Traffic *traffic;
    Sends *observer;
    Scope *scope;
    double delivery, alternate;
    // Observer ledger only. Timestamps and intended data never enter G5.
    struct {
        double end;
        uint8_t data, offset;
        bool last, matched;
    } ledger[184];
    unsigned written, wrong, phantom, decoded;
    unsigned previous_bytes;
    double previous_start;
    Part part;
    Detector detector;
    Clock clock;
    double start, ticks_per_us, pulse_delay;
    RecoveryOrigin recovery_from;
    double initial_multiple;
    Recovery rx;
    Path path; // Outbound, including response to this emitter
    Walker *walker;
    Cartridge *cart;

    Lamp lamp;
    Ray interference;
    double half_period, modulation; // Additional at-port square wave, µs and µW/cm²
    Frontend front;
    Serial serial;
    uint8_t cover; // Obstruct this outgoing command while preserving the wire schedule.
    Light output;
    Ray signal;
    double next, tx_start, tx_end;
    unsigned tick;
    bool started, drain;
    unsigned sent, received, drained;
    unsigned probes;
    double first_request;                // Observer only, first status request after handshake
    uint8_t last_command, last_argument; // Observer only
} Endpoint;

Endpoint *station(Part part, double start);
// Advance the partner up to now, then find the light at the socket until
// the next possible optical, CPU or UART event. A new local emission or
// injection ends the validity of the returned span.
Span socket_light(Endpoint *stick, Endpoint *remote, double from, double now);
void simulate(Endpoint *a, Endpoint *b, double until);
void audit_publication(Endpoint *, Endpoint *, double end);
