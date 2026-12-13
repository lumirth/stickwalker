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

const Mount trimmed = {.sight = DIODES, .window = .90, .tip = {1., 1.}};

typedef struct {
    double x, y, depth;
} Aperture;

// Local coordinates, cm. Looking into an upright connector, +x points
// along the header from G5 to G3, +y toward the screen. Depth runs back
// into the case. Measured from the K150 shell and component drawings.
static Aperture aperture(Mount m, unsigned index, bool stick, bool tx) {
    if (m.sight == AXES)
        return (Aperture){0};
    if (!stick)
        return (Aperture){tx ? .255 : -.255, 0, 0};
    assert(m.tip[index] >= .86 && m.tip[index] <= 1.19 && "Choose a seated BPV10NF projection");
    Aperture point = tx ? (Aperture){.264, .34, m.tip[index]} : (Aperture){0, 0, .44};
    if (m.sight == CASES) {
        point.x -= .889;
        point.y -= .43;
    }
    return point;
}

// Area of a uniform emitter pupil still visible past a circular stop.
// Project onto a section across the diode barrel using similar triangles.
// This lets us price an opaque package against a completely clear path.
static double open_fraction(double distance, double pupil, double stop) {
    if (distance >= pupil + stop)
        return 1;
    if (distance <= stop - pupil)
        return 0;
    double cut = .5 * (distance + (pupil * pupil - stop * stop) / distance);
    double h = sqrt(fmax(0., pupil * pupil - cut * cut));
    double covered =
        pupil * pupil * atan2(h, cut) + stop * stop * atan2(h, distance - cut) - distance * h;
    return fmin(1., fmax(0., 1 - covered / (acos(-1.) * pupil * pupil)));
}

static double clearance(double tip, double x, double y, double axial) {
    if (axial <= tip)
        return 0;
    double top = (tip - .245) / axial;
    double flange = (tip - .76) / axial;
    double barrel = open_fraction(hypot(.264 + top * x, .34 + top * y), .075 * (1 - top), .25);
    double rim =
        open_fraction(hypot(.264 + flange * x, .34 + flange * y), .075 * (1 - flange), .2875);
    return fmin(barrel, rim);
}

// Half-response angles already include projection.
static double lobe(double cosine, double half_degrees) {
    const double degree = acos(-1.) / 180;
    return pow(fmax(0., fmin(1., cosine)), log(.5) / log(cos(half_degrees * degree)));
}

Path optical_path(Trial t, unsigned side, unsigned sticks) {
    Mount m = t.mount;
    Aperture a = aperture(m, 0, sticks & 1, side == 0);
    Aperture b = aperture(m, 1, sticks & 2, side == 1);
    double left = m.inverted & 1 ? -1 : 1, right = m.inverted & 2 ? -1 : 1;
    double yaw = t.yaw * acos(-1.) / 180;
    double c = cos(yaw), s = sin(yaw);
    // Ray from left to right. Positive yaw points the right device toward
    // global +x. Turning about the sight moves the apertures too.
    double x = t.lateral - left * a.x - right * b.x * c - b.depth * s;
    double y = t.height - left * a.y + right * b.y;
    double z = t.cm + a.depth - right * b.x * s + b.depth * c;
    double d = hypot(hypot(x, y), z), other = c * z - s * x;
    double tx = (side ? other : z) / d, rx = (side ? z : other) / d;
    bool stick_tx = sticks & (1u << side), stick_rx = sticks & (1u << (1 - side));
    double pass = t.throughput;
    if (m.sight != AXES) {
        assert(!t.port_floor && m.window > 0 && m.window <= 1);
        if (!stick_tx)
            pass *= m.window;
        if (!stick_rx)
            pass *= m.window;
        if (stick_tx && !m.clear)
            pass *= side ? clearance(m.tip[1], right * (c * x + s * z), -right * y, other)
                         : clearance(m.tip[0], left * x, left * y, z);
    }
    if (t.port_floor) {
        // IrPHY tables 3–4 specify the signal at the finished port.
        assert(pass == 1 && !t.broad && "Use component lobes for individual window losses");
        double limit = cos(acos(-1.) / 12) - 1e-12;
        assert((stick_tx || tx >= limit) && (stick_rx || rx >= limit) &&
               "Use component lobes outside the 15 degree IrPHY reference cone");
    }
    double emitted = stick_tx ? lobe(tx, 10) : t.port_floor ? 1 : lobe(tx, t.broad ? 30 : 15);
    double detected = stick_rx ? lobe(rx, 20) : t.port_floor ? 1 : lobe(rx, 15);
    return (Path){d, pass * emitted * detected};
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
    if (e->detector.bandpass && t.lamp.peak) {
        assert(t.lamp.peak <= t.dc && t.lamp.hz > 0 && t.lamp.hz < 500);
        e->lamp = t.lamp;
        double phase = t.lamp.phase + 2 * acos(-1.) * t.lamp.hz * e->start * 1e-6;
        e->front = settled_lamp(t.dc, t.lamp.peak, t.lamp.hz, phase);
    }
    if (t.khz) {
        e->half_period = 500 / t.khz;
        e->modulation = .3;
    }
    if (t.latency[side] > 0) e->part.recovery = t.latency[side];
    e->initial_multiple = t.multiple;
    e->recovery_from = t.origin;
}
