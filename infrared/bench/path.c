#include "pair.h"
#include <assert.h>
#include <math.h>

const Trial facing = {.cm = 5,
                      .throughput = 1,
                      .drive = {1, 1},
                      .sensitivity = {1, 1},
                      .latency = {60, 60},
                      .multiple = INFINITY,
                      .stagger = 1000,
                      .id = 2};

// One set of physical comparisons, used for originals and substitutions.
// e.g. row 6 has both the reduced transmission and the right-hand rotation.
Trial placement(unsigned point) {
    Trial t = facing;
    switch (point) {
    case 0:
        break;
    case 1:
        t.cm = 2.5;
        break;
    case 2:
        t.cm = 7.5;
        break;
    case 3:
        t.cm = 10;
        break;
    case 4:
    case 5:
    case 6:
        t.throughput = .25;
        if (point == 5)
            t.lateral = .51;
        if (point == 6)
            t.yaw = 15;
        break;
    case 7:
    case 8:
    case 9:
        t.filtered = true;
        t.khz = point == 7 ? 0 : point == 8 ? 20 : 200;
        break;
    case 10:
    case 11:
        t.drift = point == 10 ? -.0087 : .0087;
        break;
    case 12:
        t.stagger = 50000;
        break;
    default:
        assert(0 && "Select a reference placement");
    }
    return t;
}

// Smooth alternatives through the candidate sheets' half-response points.
// Receiver angular response includes projection. Do not multiply by cos twice.
static double lobe(double radians, double half_degrees) {
    const double degree = acos(-1.) / 180;
    return pow(fmax(0, cos(radians)), log(.5) / log(cos(half_degrees * degree)));
}

// IrPHY 1.4 tables 3 and 4 specify the signal at the *finished*
// port for every direction in the cone. The separate component
// model includes angular rolloff and any assumed window loss.
Path optical_path(Trial t, unsigned side, unsigned sticks) {
    double angle = atan2(t.lateral, t.cm), yaw = t.yaw * acos(-1.) / 180;
    double tx = angle + (side ? yaw : 0), rx = angle + (side ? 0 : yaw);
    bool stick_tx = sticks & (1u << side), stick_rx = sticks & (1u << (1 - side));
    if (t.port_floor) {
        assert(t.throughput == 1 && !t.broad &&
               "Use the component model to apply window losses or change the beam");
        double limit = acos(-1.) / 12;
        assert((stick_tx || fabs(tx) <= limit) && (stick_rx || fabs(rx) <= limit) &&
               "Use the component model outside the 15 degree IrPHY reference cone");
    }
    double emitted = stick_tx ? lobe(tx, 10) : t.port_floor ? 1 : lobe(tx, t.broad ? 30 : 15);
    double detected = stick_rx ? lobe(rx, 20) : t.port_floor ? 1 : lobe(rx, 15);
    return (Path){hypot(t.cm, t.lateral), t.throughput * emitted * detected};
}

void configure_endpoint(Endpoint *e, Trial t, unsigned side, unsigned sticks) {
    if (e->walker && e->walker->storage.serial)
        e->walker->storage.program = lround(t.program_us * e->ticks_per_us);
    e->path = optical_path(t, side, sticks);
    if (t.width_limit)
        e->detector.rxd_width = pulse_limit(&e->part, t.width_limit);
    e->part.tx.intensity *= t.drive[side];
    e->part.tx.baud *= 1 + (side ? t.drift : -t.drift);
    e->clock.baud = e->part.tx.baud;
    e->detector.bandpass = t.filtered;
    e->detector.decision = t.sensitivity[side] * (t.filtered ? FILTER_DECISION : e->part.high);
    e->front = settled(t.dc);
    if (t.khz) {
        e->half_period = 500 / t.khz;
        e->modulation = .3;
    }
    e->part.recovery = t.latency[side];
    e->initial_multiple = t.multiple;
    e->recovery_from = t.origin;
}
