#include "pad.h"
#include <assert.h>
#include <math.h>

// Move the pull write relative to the first dedicated read
// while preserving the remaining instruction budget. Assume complete recharge
// before the next release. The compiled probe tests finite drive.
int pad_code(InstrumentPad *p, const Light *light, unsigned read) {
    assert(read >= p->first && "Allow time to start the pull before the first read");
    Circuit c = p->circuit;
    Node n = {.time = p->release, .charge = p->full};
    double hz = 240 * p->rate;
    double onset = p->release + (read - p->first) / hz;
    advance(c, &n, light, (Load){.background = p->pull.background}, onset);
    p->clipped += light->count && n.clipped;
    if (n.charge <= p->threshold)
        return 0;
    for (unsigned k = 0; k < 10; k++) {
        advance(c, &n, light, p->pull, p->release + (read + k) / hz);
        if (n.charge <= p->threshold)
            return k;
    }
    return 10;
}

void prepare_pad(InstrumentPad *p, double rate, double gain, double start) {
    *p = (InstrumentPad){.rate = rate,
                         .release = start,
                         .next = start + 2.5 / rate,
                         .circuit = {3.3, 2, 1, gain},
                         .pull = {0, 0, 1000. / 45, 0}};
    p->full = charge(p->circuit, 3.3);
    p->threshold = charge(p->circuit, 1.65);
    p->reader.cadence = 2.5;
    p->first = 7;
    p->read = 548;
    p->cached = -1;
}

void use_joint(InstrumentPad *p, unsigned stride) {
    assert(!p->gates && stride >= 180 && stride <= 600);
    p->stride = stride;
    p->read = stride - 52;
    p->tune_count = quiet_span(stride, 1);
    assert(p->tune_count);
    p->next = p->release + stride / (240 * p->rate);
}

void load_specimen(InstrumentPad *p, int unit) {
    assert(!p->gates);
    if (unit) {
        p->circuit.fixed_pf = 4;
        p->circuit.sensitivity *= .045 / .055;
        p->pull.conductance = 1000. / 37;
        p->pull.background = .3;
        p->full = charge(p->circuit, 3.3);
        p->threshold = charge(p->circuit, 1.4);
    }
}

void prepare_specimen(InstrumentPad *p, int unit) {
    prepare_pad(p, 1, .055, 0);
    load_specimen(p, unit);
}

// Calibration is part of reception. Use only observed groups. Use the quiet run bound
// for the selected cadence, including when a stream is already present.
static void calibrate(InstrumentPad *p, int code) {
    if (code > p->peak)
        p->peak = code;
    if (++p->trials < (p->stride ? p->tune_count : 4))
        return;
    // The compact loop spends 18 slots packing its previous record.
    // The earlier instrument had a separate 63-slot delay bank.
    unsigned limit = p->stride ? p->stride - 80 : 70;
    if (p->peak == 10 && p->first + 10 <= limit)
        p->first += 10;
    else if (p->peak < 9 && p->first >= 7u + 9 - p->peak)
        p->first -= 9 - p->peak;
    else if (p->peak >= 3 && p->peak < 10)
        p->reader.quiet = p->peak;
    else if (p->peak == 10 && p->first < limit)
        p->first++;
    p->cached = -1;
    p->trials = p->peak = 0;
}

// Called once per continuous piece of illumination. A gate straddling
// local transmission is unavailable, even if its end would be visible.
int sample_pad(InstrumentPad *p, Span input, bool muted) {
    assert(input.end <= p->next);
    unsigned stride = p->stride ? p->stride : 600;
    if (muted) {
        p->turn = true;
        if (p->joint.cadence)
            joint_mute(&p->joint);
        p->reader.active = false;
        p->reader.used = 0;
        p->incident.count = 0;
        p->release = input.end;
        p->next = p->release + stride / (240 * p->rate);
        return G5_LISTEN;
    }
    if (input.from || input.to)
        illuminate(&p->incident, input);
    if (input.end < p->next)
        return G5_LISTEN;
    // An ideal reset makes repeated empty exposures identical. Cache
    // the circuit result only, never substitute the estimated background.
    int code;
    if (p->incident.count)
        code = pad_code(p, &p->incident, p->read);
    else {
        if (p->cached < 0 || p->cached_background != p->pull.background) {
            p->cached = pad_code(p, &p->incident, p->read);
            p->cached_background = p->pull.background;
        }
        code = p->cached;
    }
    p->gates++;
    p->incident.count = 0;
    double center = p->release * p->rate + (p->read + 4) / 480.;
    p->release = p->next;
    p->next += stride / (240 * p->rate);
    if (!p->reader.quiet) {
        if (!p->missed)
            calibrate(p, code);
        return G5_LISTEN;
    }
    p->last = (Sample){center, code, p->missed};
    if (p->stride) {
        if (!p->joint.cadence) {
            joint_begin(&p->joint, p->stride, p->reader.quiet, p->error);
            // The first local transmission may precede calibration.
            // As on later turns, assume listening begins before the reply.
            if (p->turn)
                joint_mute(&p->joint);
        }
        return joint_observe(&p->joint, p->last);
    }
    return observe(&p->reader, p->last);
}

int read_gate(InstrumentPad *p, Ray *r, bool muted) {
    double now = p->release, end = p->next;
    int got;
    do {
        double until = fmin(end, boundary(r, now));
        got = sample_pad(p, incident(r, &(Ray){0}, now, until), muted);
        now = until;
    } while (now < end);
    return got;
}

void score_burst(BurstScore *s, InstrumentPad *p, Emitter tx, const uint8_t *wire, unsigned size,
                 double power, double offset, bool carry) {
    Light l = {0};
    Ray r = {&l, 0};
    double start = 150 + offset;
    tx.intensity = power * .001;
    Transmission t = transmit(&l, (Path){1, 1}, tx, start, wire, size);
    int last = -1;
    while (p->next < t.end + 100) {
        double end = p->next;
        int got = read_gate(p, &r, false);
        if (!carry)
            p->joint.longest = 0;
        if (got < 0)
            continue;
        double pos = (end - start) * tx.baud / 1e7;
        int i = (int)lround(pos) - 1;
        if (i < 0 || i >= (int)size || i <= last || fabs(pos - i - 1) * 1e7 / tx.baud > 20)
            s->phantom++;
        else if (got != wire[i])
            s->wrong++;
        else
            s->right++;
        last = i;
    }
    s->rejected += p->reader.rejected + p->joint.rejected;
    s->unsupported += p->joint.unsupported;
    s->inconsistent += p->joint.inconsistent;
    s->carried += p->joint.borrowed;
    s->checked += p->joint.checked;
}
