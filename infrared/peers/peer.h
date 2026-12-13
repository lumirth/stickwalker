#pragma once
#include "light.h"

// All light levels are in-band equivalent µW/cm². Part data and hypothetical
// switching parameters have separate homes. See README for test conditions.
typedef struct {
    Emitter tx;
    double low, high, recovery;
    struct {
        double short_tx, long_tx, rise, fall, short_rx, long_rx;
    } limits; // Width extrema and maximum ramp times, µs
} Part;
extern const Part koi6002a, koi6002ae, koi6713bt, hsdl;
// Select paired optical and RXD limits. Return RXD width in µs.
double pulse_limit(Part *part, int sign);

// IrPHY Appendix B table 8 example, 77.2 nA / (17.2 nA per µW/cm²), rounded.
#define FILTER_DECISION 4.5

typedef struct {
    double decision, rxd_width;
    bool bandpass;
} Detector;

typedef struct {
    double fast, slow;
    double background; // Steady ambient at the port, separate from modulation
    double low_until;
    bool above, overload;
    unsigned edges, blanked;
} Frontend;

typedef struct {
    double start, end; // RXD active low
} Pulse;

// Contiguous intervals, split at changes in slope or transmitter state.
// Split at full sensitivity as well as at changes in incident light.
typedef struct {
    double mute_until, full_at, loss_per_us;
} Recovery;
Recovery recovery(double tx_end, double origin, double duration, double initial_multiple);
Frontend settled(double background);
Frontend settled_lamp(double background, double peak, double hz, double phase);
Pulse detect(Frontend *f, Detector detector, Span input, Recovery rx);
double noise_rms(double ambient);

typedef struct {
    double baud, phase; // phase in µs of the local sampling clock
    bool sample16;      // align start to next tick, otherwise keep edge time
} Clock;

typedef struct {
    double start, stop;
    uint8_t shift, data;
    bool active, bad_stop, full, framing, overrun;
    unsigned errors, overruns, bytes;
} Serial;

void edge(Serial *s, Clock clock, Pulse pulse);
void latch(Serial *s, double now);
int read_data(Serial *s); // Clear errors, read RDR if full, otherwise -1
