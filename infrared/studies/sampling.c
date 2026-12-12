#include "sampling.h"
#include <assert.h>
#include <math.h>

// Coordinates for a controlled comparison, not a calibrated board.
const SamplingTrial ideal = {.board = {.diode = {3.3, 2, 1, .055},
                                       .threshold = 1.65,
                                       .pull_kohm = 45,
                                       .pull_up_kohm = 45,
                                       .drive_conductance = INFINITY},
                             .tick = .0125,
                             .sample_pf = 2,
                             .conversion = 10,
                             .window = 3.75,
                             .reset = .25,
                             .delivery = .1,
                             .action = .25};

typedef struct {
    Node q;
    ReferenceNode v;
} Pad;

static void move(Pad *n, SamplingTrial b, const Light *light, Load load, double until) {
    if (b.board.physics.step)
        evolve(&n->v, b.board, light, load, until);
    else
        advance(b.board.diode, &n->q, light, load, until);
}

static int compare(Pad *n, const Light *light, SamplingTrial b, double release, double pull) {
    double end = release + b.window;
    Load load = {.background = b.board.background};
    move(n, b, light, load, end - pull);
    load.conductance = 1000 / b.board.pull_kohm;
    move(n, b, light, load, end);
    return b.board.physics.step ? n->v.high : voltage(b.board.diode, n->q) > b.board.threshold;
}

static int measure(Node *n, const Light *light, SamplingTrial b, Instrument instrument,
                   double release) {
    Circuit c = b.board.diode;
    Load load = {.background = b.board.background};
    if (instrument == LEVEL || instrument == VOLTAGE) {
        advance(c, n, light, load, release + b.window);
        if (instrument == LEVEL)
            return voltage(c, *n) > b.board.threshold;
        share(c, n, b.sample_pf, 0);
        // Diagnostic quantizer only. No claim of SAR accuracy on G5.
        return (int)floor(256 * voltage(c, *n) / c.supply);
    }
    // Follow the first low sample until the end of the gate. The extra
    // bin distinguishes "still high" from a crossing on the last tick.
    double trip = charge(c, b.board.threshold);
    unsigned ticks = (unsigned)lround(b.window / b.tick);
    unsigned fall = ticks + 1;
    for (unsigned i = 1; i <= ticks; i++) {
        if (instrument == SWEEP && i > lround((b.window - .75) / b.tick))
            load.conductance = 1000 / b.board.pull_kohm;
        advance(c, n, light, load, release + i * b.tick);
        if (n->charge <= trip && fall > ticks)
            fall = i;
    }
    return (int)fall;
}

void acquire(Capture *out, const Light *light, SamplingTrial b, Instrument instrument,
             Policy policy, double until) {
    assert(instrument != VOLTAGE || policy == FIXED);
    double period = instrument == VOLTAGE ? b.conversion : b.window + b.reset;
    Schedule schedule = {.policy = policy, .delay = b.action};
    Pad node = {0};
    assert(!b.board.physics.step || instrument == BALANCED);
    double release = b.reset;
    Load drive = drive_high(b.board.background, b.board.diode.supply, b.board.drive_conductance);
    out->count = out->pull_ticks = 0;
    if (instrument == BALANCED) {
        // A quiet preamble, one GPIO read per trial. Do not use the
        // capacitance, resistance, voltage or threshold in the controller.
        unsigned lo = 0, hi = (unsigned)lround(1 / b.tick) + 1;
        while (hi - lo > 1) {
            unsigned mid = (lo + hi) / 2;
            move(&node, b, light, drive, release);
            if (compare(&node, light, b, release, mid * b.tick))
                lo = mid;
            else
                hi = mid;
            release += b.window + b.reset + b.delivery + b.action;
        }
        // Allow seven 6.2 µs calibration slots so the measurement grid
        // never moves when the search takes a different branch.
        assert(release <= 43.4);
        release = 43.4;
        out->pull_ticks = lo > b.reserve ? lo - b.reserve : 0;
    }
    while (release + b.window <= until) {
        // Hold high from the last read through any skipped integration.
        move(&node, b, light, drive, release);
        SamplingTrial actual = b;
        actual.board.background += b.ripple * sin(2 * acos(-1.) * .020 * release);
        bool disturbed = b.jitter_until ? release >= b.jitter_from && release < b.jitter_until
                                        : out->count % 3 == 1;
        double pull = out->pull_ticks * b.tick + (disturbed ? b.jitter : 0);
        int code = instrument == BALANCED ? compare(&node, light, actual, release, pull)
                                          : measure(&node.q, light, actual, instrument, release);
        assert(out->count < MAX_GATES);
        Gate gate = {release, release + b.window + b.delivery, code, false};
        out->gates[out->count++] = gate;
        release = plan(&schedule, out->gates, out->count, release + period);
    }
    out->below_zero = node.q.clipped || node.v.below_zero;
}
