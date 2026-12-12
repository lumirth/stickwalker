#include "joint.h"
#include "listen.h"
#include "placement.h"
// The external circuit owns voltage. The board supplies its own specimen's
// loading and limits once. No passive Pad::segment on this connection.
#include "peer.h"
#include "receive.h"
#include "stream.h"
#include "voltage.h"
#include <assert.h>
#include <stdlib.h>

typedef struct {
    Board b;
    Light l;
    ReferenceNode pad;
    double drive;
} Fixture;

Fixture *g5_new(double supply, double pf, double leakage_na, double pull, double falling,
                double rising, double cm, double start, const uint8_t *wire, unsigned length,
                double period_scale, int scene, double background, double drive) {
    Fixture *f = calloc(1, sizeof(*f));
    assert(f);
    f->drive = drive;
    f->b = specimen(0);
    f->b.diode.supply = supply;
    f->b.diode.fixed_pf = pf;
    f->b.background = background - leakage_na / 1000;
    f->b.pull_kohm = pull / 1000;
    f->b.threshold = falling * supply;
    f->b.physics = (Physics){.step = .001,
                             .figure5 = true,
                             .hysteresis = (rising - falling) * supply,
                             .forward = true,
                             .extra_forward_pf = 40};
    Emitter tx = koi6002ae.tx;
    switch (scene) {
    case 0:
        break;
    case 1:
        tx = koi6713bt.tx;
        break;
    case 2:
    case 3:
        // Hold irradiance and pulse shape fixed. Isolate two 940 nm gains.
        f->b.diode.sensitivity = scene == 2 ? .030 : .060;
        break;
    case 5:
        f->b.diode.sensitivity = specimen(1).diode.sensitivity;
        break;
    case 4:
        // Joint sensitivity point. Apply the 870 nm 5 V temperature
        // coefficient to the bias proxy. Borrow dark current at 20 V.
        f->b.diode.fixed_pf += 3;
        f->b.background += .3 + .005;
        f->b.physics.nonlinear_pull = true;
        f->b.physics.tail_us = .035;
        f->b.physics.bias_gain = true;
        f->b.physics.gain_scale = 1 - .001 * (45 - 25);
        break;
    default:
        assert(false);
    }
    tx.baud /= period_scale;
    if (length)
        transmit(&f->l, (Path){cm, 1}, tx, start, wire, length);
    return f;
}

void g5_free(Fixture *f) {
    free(f);
}

bool g5_step(Fixture *f, double until, bool driving, bool down, bool up, double extra,
             double shift_mv) {
    assert(!(down && up));
    Load load = {.background = f->b.background + extra};
    if (driving) {
        load = drive_high(load.background, f->b.diode.supply, f->drive);
    } else if (down)
        load.conductance = 1000 / f->b.pull_kohm;
    if (up) {
        load.bias = f->b.diode.supply;
        load.conductance += 1000. / 45; // independent of pull-down, including during drive
    }
    Board b = f->b;
    b.threshold += .001 * shift_mv;
    evolve(&f->pad, b, &f->l, load, until);
    return f->pad.high;
}

// Timestamps are CPU cycles recorded by the guest. The fixed offsets
// from the first timestamp to release and from the second to publication
// are immaterial for this completed batch at a common deadline.
typedef struct {
    uint32_t start, end, code;
} Reading;
int g5_decode(unsigned mhz, const Reading *words, unsigned count, int reserve, bool reject_late) {
    Gate g[256];
    assert(count >= CALIBRATION && count <= 256);
    uint32_t span = words[0].end - words[0].start;
    for (unsigned i = 0; i < count; i++) {
        Reading w = words[i];
        int code = w.code;
        if (i >= CALIBRATION && code >= (int)words[0].code - reserve)
            code = words[0].code;
        g[i] = (Gate){w.start / (double)mhz, w.end / (double)mhz, code,
                      reject_late && w.end - w.start != span};
    }
    Estimate e = infer(g, count, g[count - 1].ready, .25, STATIONARY);
    if (!e.calibrated)
        return -3;
    if (!e.activity)
        return -2;
    if (!resolved(&e))
        return -1;
    return e.min_bytes == 1 ? e.wire[0] : 256;
}

// Publication time stays separate from the position of a sample.
// Return every decision to the observer. The reader never sees the wire.
unsigned g5_stream(const Reading *words, unsigned count, int *result) {
    assert(count >= 4);
    int quiet = 0;
    for (unsigned i = 0; i < 4; i++)
        if ((int)words[i].code > quiet)
            quiet = words[i].code;
    if (quiet < 3)
        return 0;
    Stream rx = {.quiet = quiet, .cadence = (words[1].start - words[0].start) / 240.};
    uint32_t span = words[0].end - words[0].start;
    unsigned n = 0;
    for (unsigned i = 0; i < count; i++) {
        Reading w = words[i];
        int got = observe(&rx, (Sample){w.start / 240., w.code, w.end - w.start != span});
        if (got != G5_LISTEN)
            result[n++] = got;
    }
    if (rx.active)
        result[n++] = REFUSE;
    return n;
}

// One decision per observation, including silence. Give the desktop
// reader the issued schedule and only what the IRAM loop stored.
void g5_joint(const Reading *words, unsigned count, unsigned cadence, int *result) {
    unsigned n = quiet_span(cadence, 1);
    assert(n && count > n);
    int quiet = 0;
    for (unsigned i = 0; i < n; i++) {
        result[i] = G5_LISTEN;
        if ((int)words[i].code > quiet)
            quiet = words[i].code;
    }
    Joint r;
    joint_begin(&r, cadence, quiet, 0);
    for (unsigned i = n; i < count; i++) {
        Reading w = words[i];
        result[i] = joint_observe(&r, (Sample){w.start / 240., (int)w.code,
                                               w.end - w.start != words[0].end - words[0].start});
    }
}

// Observer only. Resolve the fractional cycle left at the last quiet high
// of a periodic free discharge, separately from the LX7 digital observations.
double g5_free_reserve(const Fixture *f, unsigned period, unsigned drive, unsigned read) {
    assert(f->l.count == 0 && drive + read < period);
    Board b = f->b;
    Load floating = {.background = b.background};
    Load reset = drive_high(b.background, b.diode.supply, f->drive);
    ReferenceNode v = {0};
    for (unsigned i = 1; i <= 8; i++) {
        evolve(&v, b, &f->l, floating, (period * i - drive) / 240.);
        evolve(&v, b, &f->l, reset, period * i / 240.);
    }
    double at = (period * 8 + read) / 240.;
    evolve(&v, b, &f->l, floating, at);
    assert(v.high && "Locate the last high on the free-running G5 samples first");
    for (int t = 1; t <= 1000; t++) {
        evolve(&v, b, &f->l, floating, at + t / 240000.);
        if (!v.high)
            return t / 1000.;
    }
    assert(false && "Recheck read times against the quiet crossing");
    return 0;
}

// The host chooses the next image from observations in guest SRAM.
// Replay the short calibration transcript to avoid sharing C layout.
int g5_place(const Reading *words, unsigned count, int *settings) {
    Placement p;
    locate(&p, 249);
    p.split = true;
    p.tune = true;
    p.assist = true;
    for (unsigned i = 0; i < count; i++)
        answer(&p, words[i].code);
    settings[0] = p.setting.read;
    settings[1] = p.setting.pull;
    settings[2] = p.setting.early;
    settings[3] = p.setting.up;
    settings[4] = p.setting.extra;
    return p.failed ? -1 : p.ready;
}

int g5_listen(const Reading *words, unsigned count, uint8_t *out) {
    Listener rx;
    listen_begin(&rx, 249, 2, 60);
    int n = 0;
    for (unsigned i = 0; i < count; i++) {
        Reading w = words[i];
        if (i && (w.start - words[i - 1].start != 249 ||
                  w.end - w.start != words[0].end - words[0].start))
            return -1;
        listen_count(&rx, w.code);
        if (rx.sealed) {
            if (n)
                return -2;
            n = rx.sealed;
            for (int j = 0; j < n; j++)
                out[j] = rx.bytes[j];
        }
    }
    return n;
}
