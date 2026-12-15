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

const Mount trimmed = {.sight = GAP, .window = .90, .tip = {1., 1.}};

typedef struct {
    double x, y, depth;
} Aperture;

// K150 shell, Everlight p. 2 and Vishay p. 4. See docs/hardware/infrared.md.
static const double led_x = .264, led_y = .34, pupil_r = .075, barrel_r = .25;

// Local coordinates, cm. Looking into an upright connector, +x points
// along the header from G5 to G3, +y toward the screen. Depth runs back
// into the case. Measured from the K150 shell and component drawings.
static Aperture aperture(Mount m, unsigned index, bool stick, bool tx) {
    if (m.sight == AXES)
        return (Aperture){0};
    if (!stick)
        return (Aperture){tx ? .255 : -.255, 0, 0};
    assert(m.tip[index] >= .86 && m.tip[index] <= 1.19 && "Choose a seated BPV10NF projection");
    Aperture point = tx ? (Aperture){led_x, led_y, m.tip[index]} : (Aperture){0, 0, .44};
    if (m.sight == GAP) {
        // Halfway along the clear segment between the two lens rims.
        double fraction = .5 + .5 * (barrel_r - pupil_r) / hypot(led_x, led_y);
        point.x -= fraction * led_x;
        point.y -= fraction * led_y;
    } else if (m.sight == CASES) {
        point.x -= .889;
        point.y -= .43;
    }
    return point;
}

// Clear distance from a single ray to the BPV body. Start at (u,v)
// on the LED face, end at the other port (x,y,z). The same parameter
// along the ray minimizes lateral separation for both cylinders. Clip
// it to the axial extent of each one. All dimensions here are in cm.
static double clamp(double x, double a, double b) {
    return fmax(a, fmin(x, b));
}

static double room(double tip, double x, double y, double z, double u, double v) {
    double dx = x - u, dy = y - v;
    u += led_x;
    v += led_y;
    double dot = -(dx * u + dy * v), slope = dx * dx + dy * dy;
    double t = slope ? dot / slope : 0;
    double shoulder = tip - .245, rim = tip - .76;
    double base = clamp(t, (tip - .86) / z, rim / z);
    double side = clamp(t, rim / z, shoulder / z);
    double cap = clamp((dot + z * shoulder) / (slope + z * z), shoulder / z, 1);
    double flange = hypot(u + base * dx, v + base * dy) - .2875;
    double barrel = hypot(u + side * dx, v + side * dy) - barrel_r;
    double dome = hypot(hypot(u + cap * dx, v + cap * dy), cap * z - shoulder) - .245;
    return fmin(flange, fmin(barrel, dome));
}

// Direct rays through a uniform circular pupil. A point at fraction t
// along a ray moves by (1-t) times a shift on the emitter face, so the
// entire bundle fits within one pupil radius of the central ray.
// Integrate only at the edge of the shadow. The clear comparison
// lets every ray pass, including those refracted by the diode.
static double clearance(double tip, double x, double y, double z) {
    if (z <= tip)
        return 0;
    double center = room(tip, x, y, z, 0, 0);
    if (center >= pupil_r)
        return 1;
    if (center <= -pupil_r)
        return 0;
    enum { N = 16 };
    unsigned seen = 0, total = 0;
    for (int i = 1 - 2 * N; i < 2 * N; i += 2)
        for (int j = 1 - 2 * N; j < 2 * N; j += 2) {
            if (i * i + j * j >= 4 * N * N)
                continue;
            total++;
            seen += room(tip, x, y, z, i * pupil_r / (2 * N), j * pupil_r / (2 * N)) > 0;
        }
    return seen / (double)total;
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
    const double degree = acos(-1.) / 180;
    double c = cos(t.yaw * degree), s = sin(t.yaw * degree);
    double p = cos(t.pitch * degree), q = sin(t.pitch * degree);
    double cr = cos(t.roll * degree), sr = t.roll == 180 ? 0 : sin(t.roll * degree);
    // Turn about the right sight. Looking into that connector, positive
    // roll takes +x toward the screen. Pitch aims up, yaw toward global +x.
    // Facing devices have opposite x axes and share the same up direction.
    double bx = cr * b.x - sr * b.y, by = sr * b.x + cr * b.y;
    double back = p * b.depth + q * by;
    double x = t.lateral - a.x - c * bx - s * back;
    double y = t.height - a.y + p * by - q * b.depth;
    double z = t.cm + a.depth - s * bx + c * back;
    double d = hypot(hypot(x, y), z);
    // Resolve the return ray in the right device's local axes.
    double depth = c * z - s * x, other = p * depth - q * y;
    double across = c * x + s * z, up = -p * y - q * depth;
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
            pass *= side ? clearance(m.tip[1], cr * across + sr * up, cr * up - sr * across, other)
                         : clearance(m.tip[0], x, y, z);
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

// A raised cosine starts and finishes at rest. Swing a little beyond
// the target in 300 ms and correct by 1/20 of the original offset in
// 150 ms. This is a repeatable hand motion, separate from either radio.
static double swing(double us) {
    if (us <= 0)
        return 1;
    if (us < 300000)
        return .475 + .525 * cos(acos(-1.) * (us / 300000));
    if (us < 450000)
        return -.025 * (1 + cos(acos(-1.) * ((us - 300000) / 150000)));
    return 0;
}

Path path_at(Trial t, unsigned side, unsigned sticks, double us) {
    t.yaw += t.turn.degrees * swing(us - t.turn.start_us);
    return optical_path(t, side, sticks);
}

void project(Endpoint *e, unsigned first) {
    Trial t = e->motion.scene;
    if (!t.turn.degrees)
        return;
    // Freeze the pose for one flash. Even at peak speed a 2 µs
    // pulse spans less than 0.001 degrees. Recompute for the next
    // flash, including the clearance of the emitter past the diode.
    double gain = 0;
    for (unsigned i = first; i < e->output.count; ++i) {
        Span *x = &e->output.spans[i];
        if (i == first || x->start > e->output.spans[i - 1].end)
            gain = irradiance(path_at(t, e->motion.side, e->motion.sticks, x->start), 1);
        x->from *= gain;
        x->to *= gain;
    }
}

void configure_endpoint(Endpoint *e, Trial t, unsigned side, unsigned sticks) {
    if (e->walker && e->walker->storage.serial)
        e->walker->storage.program = lround(t.program_us * e->ticks_per_us);
    if (t.turn.degrees) {
        // Leave output in mW/sr until each flash has a start time.
        e->path = (Path){1, .001};
        e->motion.scene = t;
        e->motion.side = side;
        e->motion.sticks = sticks;
    } else {
        e->path = optical_path(t, side, sticks);
        e->motion.scene.turn.degrees = 0;
    }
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
    if (t.latency[side] > 0)
        e->part.recovery = t.latency[side];
    e->initial_multiple = t.multiple;
    e->recovery_from = t.origin;
}
