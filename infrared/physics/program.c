#include "program.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { CACHE_BITS = 12, ENTRIES = 1 << CACHE_BITS };
typedef struct {
    Block block;
    double background;
    double boundary[PIN_READS];
    double first, last, minimum, turn, decay, late;
} Curve;

struct Responses {
    double minimum_cap, reset[4], rate, w, gain, relaxation[4], ceiling[4];
    unsigned levels;
    Light saved;
    double initial;
    bool verify, pending, rapid;
    Program program;
    Pad reference;
    Curve data[ENTRIES];
};

Responses *responses(const Pad *pad, double rate) {
    Board b = pad->board;
    Responses *r = calloc(1, sizeof(*r));
    assert(r && rate > 0);
    r->verify = getenv("STICK_CHECK_READS") != NULL;
    r->rate = rate;
    if (pad->model == LUMPED || b.physics.bias_gain || b.drive_conductance ||
        fabs(pad->environment.release_fc) > 30)
        return r;
    r->rapid = true;
    r->w = pad->environment.hz * (6.283185307179586 / 1e6);
    double rail = b.diode.supply;
    double zero = capacitance(b, 0);
    r->minimum_cap = capacitance(b, rail + .1);
    // Small ripples need fewer levels. The margin test below accounts
    // for the full current discrepancy, whatever spacing we choose.
    r->levels = (unsigned)fmin(2048, fmax(32, ceil(512 * fabs(pad->environment.ripple_ua))));
    r->gain = b.diode.sensitivity * (b.physics.gain_scale ? b.physics.gain_scale : 1);
    // All possible entry states down to -1 V must get the same loaded
    // voltage and the same latch from the steady driver calculation.
    double current = b.background + fabs(pad->environment.ripple_ua);
    for (unsigned i = 0; i < 4; i++) {
        Load l = pad_load(b, 4 | i);
        double drive = l.limit_ua / DRIVER_KNEE;
        double sink = current + rail * (b.leakage.us + (i & 1 ? 1500 / b.pull_kohm : 0));
        double charge = (rail + 1) * zero + b.physics.extra_forward_pf;
        double trip = b.threshold + b.physics.hysteresis +
                      .001 * (pad->environment.trip_mv + fmax(0, pad->environment.coupling.level_mv));
        double conductance = pad_load(b, i).conductance + b.leakage.us;
        if (i & 1 && b.physics.nonlinear_pull)
            conductance += 500 / b.pull_kohm;
        r->relaxation[i] = conductance / (r->minimum_cap * rate);
        r->ceiling[i] = l.limit_ua - sink;
        r->reset[i] = drive > 500 && l.limit_ua > sink && rail - DRIVER_KNEE > trip
                          ? rate * (charge / (l.limit_ua - sink) + 24 * zero / drive)
                          : INFINITY;
    }
    return r;
}

static unsigned direct(Pad *pad, const Light *light, const Program *p, double rate) {
    const Block *b = &p->block;
    for (unsigned i = 0; i < PIN_WRITES; ++i) {
        pad_until(pad, light, (p->start + b->t[i]) / rate);
        pad_load_at(pad, b->pin[i]);
    }
    unsigned bits = 0;
    for (unsigned i = 0; i < PIN_READS; ++i) {
        uint64_t t = p->start + b->t[PIN_WRITES] + i * b->stride;
        pad_until(pad, light, t / rate);
        bits |= (unsigned)pad->state.high << i;
    }
    return bits;
}

static const Light gap;

// Without a varying input, the trajectory between changes of load
// is monotone. Its endpoints fix all the crossings of both thresholds.
static void evaluate(Pad *pad, const Program *p, double rate, Curve *curve) {
    const Block *b = &p->block;
    pad->state = (ReferenceNode){.time = p->start / rate};
    pad->load = b->pin[0];
    double h = pad->board.physics.hysteresis;
    double threshold = INFINITY;
    curve->minimum = INFINITY;
    for (unsigned i = 1; i < PIN_WRITES + PIN_READS; i++) {
        unsigned t = i < PIN_WRITES ? b->t[i] : b->t[PIN_WRITES] + (i - PIN_WRITES) * b->stride;
        pad_until(pad, &gap, (p->start + t) / rate);
        // Given falling trip x and hysteresis h, the latch is high
        // precisely for x < threshold. Each monotone segment clips that
        // threshold to [V-h,V], even through a change of direction.
        double v = pad->state.volts;
        threshold = fmax(v - h, fmin(threshold, v));
        curve->minimum = fmin(curve->minimum, v);
        if (i == PIN_WRITES - 1)
            curve->turn = v;
        if (i == PIN_WRITES)
            curve->first = v;
        curve->last = v;
        if (i < PIN_WRITES) {
            pad_load_at(pad, b->pin[i]);
            curve->minimum = fmin(curve->minimum, pad->state.volts);
        } else
            curve->boundary[i - PIN_WRITES] = threshold;
    }
}

// The aperture can be known without knowing the final voltage. Retain
// its physical inputs until a certified reset or an operation that needs
// the voltage. A replay starts after the original switching displacement.
static void finish(const Responses *r, Pad *pad) {
    unsigned span = pad->state.span;
    pad->load = r->program.block.pin[0];
    pad->state = (ReferenceNode){.time = r->program.start / r->rate, .flux = r->initial};
    direct(pad, &r->saved, &r->program, r->rate);
    pad->state.span = span;
}

void resolve(Responses *r, Pad *pad) {
    if (r && r->pending) {
        finish(r, pad);
        r->pending = false;
    }
}

static unsigned index_of(const Block *b, unsigned bin) {
    unsigned x = b->t[1] * 31 + b->t[2];
    x = (x * 61 + b->t[3]) * 127 + b->t[4];
    x = (x * 127 + b->t[5]) * 7 + b->stride;
    for (unsigned i = 0; i < PIN_WRITES; ++i)
        x = 8 * x + b->pin[i];
    return (x * 2654435761u + bin * 2246822519u) >> (32 - CACHE_BITS);
}

// A unit of differential charge can leak away through conductance G
// no faster than G / min C. An excursion into forward bias must pass
// through zero again to approach the comparator.
static void survival(const Responses *r, const Block *b, Curve *c) {
    unsigned end = b->t[5] + (PIN_READS - 1) * b->stride;
    // Give each portion of the pulse the longest possible time to decay.
    double tail = r->relaxation[b->pin[4]] * (end - b->t[4]);
    double middle = r->relaxation[b->pin[3]] * (b->t[4] - b->t[3]);
    double first = r->relaxation[b->pin[2]] * (b->t[3] - b->t[2]);
    c->late = exp(-tail - middle);
    c->decay = c->late * exp(-first);
}

static double carrier(const Light *light, unsigned i, double time, double flux, double end,
                      double tau) {
    if (!tau)
        return 0;
    while (i < light->count && light->spans[i].start < end) {
        Span x = light->spans[i++];
        if (time >= x.end)
            continue;
        if (time < x.start) {
            flux *= exp((time - x.start) / tau);
            time = x.start;
        }
        double slope = (x.to - x.from) / (x.end - x.start);
        double initial = x.from + slope * (time - x.start - tau);
        double stop = fmin(end, x.end);
        flux = initial + slope * (stop - time) + (flux - initial) * exp((time - stop) / tau);
        time = stop;
    }
    return flux * exp((time - end) / tau);
}

// The carrier pole stores tau * flux. Integrated current is the light
// arriving in an interval plus the decrease in that store. Split at
// the first change of pull. Later photons escape the initial shunt.
static double absorbed(const Responses *r, const Pad *pad, const Light *input, const Program *p,
                       const Curve *c) {
    double tau = pad->board.physics.tail_us;
    double start = (p->start + p->block.t[2]) / r->rate;
    double split = (p->start + p->block.t[3]) / r->rate;
    double end = (p->start + p->block.t[5]) / r->rate;
    unsigned i = pad->state.span;
    double a = carrier(input, i, pad->state.time, pad->state.flux, start, tau);
    double b = carrier(input, i, start, a, split, tau);
    double d = carrier(input, i, split, b, end, tau);
    double early = (a - b) * tau, late = (b - d) * tau;
    for (; i < input->count && input->spans[i].start < end; ++i) {
        Span s = input->spans[i];
        double lo = fmax(s.start, start), hi = fmin(s.end, end);
        if (lo >= hi)
            continue;
        double mid = fmin(hi, fmax(lo, split));
        double slope = (s.to - s.from) / (s.end - s.start);
        double center = s.from + slope * (mid - s.start);
        early += (mid - lo) * (center - .5 * slope * (mid - lo));
        late += (hi - mid) * (center + .5 * slope * (hi - mid));
    }
    return r->gain * (c->decay * early + c->late * late);
}

static bool predict(Responses *r, Pad *pad, const Light *input, const Program *p, unsigned *bits) {
    const Block *b = &p->block;
    double duration = (last_read(p) - p->start) / r->rate;
    double current = pad->board.background;
    double error = .00000025; // sub-tick rounding in absolute wall times
    double shift = 0;
    unsigned bin = 0;
    Disturbance d = pad->environment;
    // A brighter constant can only lower the boundary. Keep that sign.
    // The remaining sine error integrates to at most the maximum slew
    // times the area under |t - midpoint| over the program.
    if (d.ripple_ua) {
        double center = p->start / r->rate + .5 * duration;
        double level = sin(r->w * center + d.phase);
        bin = (unsigned)(.5 * r->levels * (1 + level));
        double chosen = fmin(1, (2. * bin + 1) / r->levels - 1);
        current += chosen * d.ripple_ua;
        shift = d.ripple_ua * (level - chosen) * duration / r->minimum_cap;
        error += .25 * fabs(d.ripple_ua) * duration * duration * r->w / r->minimum_cap + .0001;
    }
    Curve *c = &r->data[index_of(b, bin)];
    if (c->background != current || memcmp(&c->block, b, sizeof(Block))) {
        c->block = *b;
        c->background = current;
        Pad model = {.board = pad->board, .environment.release_fc = d.release_fc};
        model.board.background = current;
        evaluate(&model, &(Program){.block = *b}, r->rate, c);
        survival(r, b, c);
    }
    Pad trial = *pad;
    pad_load_at(&trial, b->pin[0]);
    unsigned mask = 0;
    double trip = pad_trip(&trial);
    unsigned start = pad->state.span, i = start;
    double end = last_read(p) / r->rate;
    while (i < input->count && input->spans[i].start < end)
        i++;
    if (i != start) {
        // Prove ALL reads low. Either the latch was already low through
        // the first read, or the light forces it low by then. No rising
        // crossing can occur between the first and last reads.
        double h = pad->board.physics.hysteresis;
        error += .0005 - fmin(shift, 0);
        double drop =
            fmin(absorbed(r, pad, input, p, c), c->decay * (c->minimum - error) * r->minimum_cap);
        // The capacitance at a trip is an upper bound all the way
        // from there to the dark voltage. Compare directly in pC.
        bool held = c->turn + error <= trip && c->first + error <= trip + h;
        if ((!held && (c->first + error - trip) * capacitance(pad->board, trip) > drop) ||
            (fmax(c->first, c->last) + error - trip - h) * capacitance(pad->board, trip + h) > drop)
            return false;
    } else {
        // The pole contains flux * tau more light. Even if every
        // carrier reached the open pin, it cannot cost more than this.
        if (pad->state.flux)
            error +=
                .0005 + r->gain * pad->state.flux * pad->board.physics.tail_us / r->minimum_cap;
        for (unsigned j = 0; j < PIN_READS; ++j) {
            double margin = c->boundary[j] - trip;
            if (margin < -error + fmin(shift, 0))
                continue;
            if (margin <= error + fmax(shift, 0))
                return false;
            mask |= 1u << j;
        }
    }
    r->initial = pad->state.flux;
    r->saved.count = i - start;
    if (i != start)
        memcpy(r->saved.spans, &input->spans[start], (i - start) * sizeof(Span));
    if (i != start || r->initial)
        pad->state.flux =
            carrier(input, start, pad->state.time, r->initial, end, pad->board.physics.tail_us);
    pad->state.span = i > start && input->spans[i - 1].end > end ? i - 1 : i;
    r->pending = true;
    r->program = *p;
    pad->offset = trial.offset;
    pad->environment.seed = trial.environment.seed;
    pad->load = b->pin[PIN_WRITES - 1];
    *bits = mask;
    return true;
}

static bool resets(const Responses *r, const Pad *pad, const Program *p) {
    const Block *b = &p->block;
    return r->rapid && pad->state.volts >= -1 && pad->load <= 3 && b->pin[0] == (4 | pad->load) &&
           (b->pin[1] & 4) && b->pin[2] < 4 && b->pin[3] < 4 && b->pin[4] < 4 &&
           b->t[1] > r->reset[pad->load] &&
           (!pad->environment.coupling.period_us || pad_next_edge(pad) > last_read(p) / r->rate);
}

// Bound the largest load over the entire drive interval, across any
// number of optical edges. Even forward bias can be erased by recharge.
// Advance the optical pole separately, including light already in progress.
static unsigned query(Responses *r, Pad *pad, const Light *light, const Program *p) {
    if (resets(r, pad, p)) {
        double start = p->start / r->rate;
        double last = pad->state.flux ? pad->state.time : -INFINITY;
        unsigned i = pad->state.span;
        while (i < light->count && light->spans[i].end <= start)
            last = light->spans[i++].end;
        if (i < light->count && light->spans[i].start < start)
            last = start;
        double tau = pad->board.physics.tail_us;
        double flux = start - last >= 50 * tau ? 0
                                               : carrier(light, pad->state.span, pad->state.time,
                                                         pad->state.flux, start, tau);
        double peak = flux;
        double stop = (p->start + p->block.t[1]) / r->rate;
        for (unsigned j = i; j < light->count && light->spans[j].start < stop; ++j) {
            Span span = light->spans[j];
            peak = fmax(peak, fmax(span.from, span.to));
        }
        if ((r->ceiling[pad->load] - r->gain * peak) * p->block.t[1] >
            r->ceiling[pad->load] * r->reset[pad->load]) {
            r->pending = false;
            pad->state = (ReferenceNode){.time = start, .span = i, .flux = flux};
            unsigned bits;
            if (predict(r, pad, light, p, &bits)) {
                pad->state.time = last_read(p) / r->rate;
                return bits;
            }
        }
    }
    resolve(r, pad);
    return direct(pad, light, p, r->rate);
}

unsigned read_pin(Responses *r, Pad *pad, const Light *light, const Program *p) {
    if (!r->verify)
        return query(r, pad, light, p);
    // Keep the fast path live, including its deferred states. Carry a
    // second circuit through every individual edge for the comparison.
    if (!r->pending)
        r->reference = *pad;
    r->reference.state.span = pad->state.span;
    unsigned reference = direct(&r->reference, light, p, r->rate);
    unsigned mask = query(r, pad, light, p);
    Pad actual = *pad;
    if (r->pending)
        finish(r, &actual);
    const Pad *expected = &r->reference;
    if (mask != reference || actual.load != expected->load || actual.edges != expected->edges ||
        actual.environment.seed != expected->environment.seed ||
        actual.offset != expected->offset || actual.state.high != expected->state.high ||
        actual.state.time != expected->state.time ||
        fabs(pad->state.flux - expected->state.flux) > 1e-8 ||
        fabs(actual.state.volts - expected->state.volts) > 1e-8) {
        fprintf(stderr,
                "At %.9f us read %02x vs %02x, voltage error %.9g V, carrier error %.9g. "
                "Check the reset bound, light history and Schmitt margins in program.c.\n",
                actual.state.time, mask, reference, actual.state.volts - expected->state.volts,
                pad->state.flux - expected->state.flux);
        abort();
    }
    return mask;
}
