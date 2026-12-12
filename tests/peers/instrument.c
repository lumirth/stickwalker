#include "instrument.h"
#include "stream.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void reset_search(Scope *p) {
    locate(&p->placement, p->scene.period);
    p->placement.split = p->scene.split;
    p->placement.tune = p->scene.tune;
    p->placement.one_phase = p->scene.one_phase;
    p->placement.assist = p->scene.assist;
    p->placement.bank = p->scene.bank;
}

Scope *instrument(Scene s, double rate, double gain, double start) {
    Scope *p = calloc(1, sizeof(*p));
    assert(p);
    p->hz = 240 * rate;
    p->change_at = INFINITY;
    p->release = start;
    p->next = start + s.period / p->hz;
    p->scene = s;
    p->node = (ReferenceNode){.volts = 3.3, .high = true};
    bool b = s.unit;
    p->board = (Board){
        .diode = {3.3, b ? 4 : 2, 1, gain * (b ? .045 / .055 : 1)},
        .threshold = (b ? 1.403 : 1.65) + s.mv * .001,
        .background = s.background,
        .pull_kohm = b ? 37 : 45,
        .drive_conductance = s.drive_us,
        .physics = {.step = s.step, .figure5 = true, .forward = true, .extra_forward_pf = 40}};
    p->board.physics.hysteresis = 1.914 - p->board.threshold;
    if (s.unit == 2) {
        assert(s.step && "Use voltage integration with the nonlinear pull and carrier tail");
        p->board.diode.fixed_pf = 5;
        p->board.threshold = 1.32;
        p->board.physics.hysteresis = 1.914 - 1.32;
        p->board.pull_kohm = 52;
        p->board.physics.nonlinear_pull = true;
        p->board.physics.bias_gain = true;
        p->board.physics.tail_us = .035;
    }
    reset_search(p);
    listen_begin(&p->rx, s.period, s.contrast, s.motion);
    return p;
}
void sending(Scope *p, Emitter tx, double start, const uint8_t *wire, unsigned n) {
    // Counterfactual shadow or board load changing with the first long send.
    if (n > 1 && !p->turns++)
        p->change_at = start;
    p->local.count = 0;
    tx.intensity = p->scene.echo * .001;
    transmit(&p->local, (Path){1, 1}, tx, start, wire, n);
    p->reflection = (Ray){&p->local, 0};
}

// Fast independent foil: a lumped capacitance and a linear resistor.
// Exact segment solution for a linearly changing source absent clipping.
// Extend the near-rail slope through the entire reset in this foil.
static void linear(Scope *p, Load load, double end) {
    ReferenceNode *v = &p->node;
    Board b = p->board;
    double cap = b.diode.fixed_pf + 5;
    while (v->time < end) {
        while (v->span < p->input.count && p->input.spans[v->span].end <= v->time)
            v->span++;
        double stop = end, x = 0, rate = 0;
        if (v->span < p->input.count) {
            Span a = p->input.spans[v->span];
            if (v->time < a.start)
                stop = fmin(stop, a.start);
            else {
                stop = fmin(stop, a.end);
                rate = (a.to - a.from) / (a.end - a.start);
                x = a.from + (v->time - a.start) * rate;
            }
        }
        double dt = stop - v->time, g = load.conductance;
        double i = load.background + x * b.diode.sensitivity;
        rate *= b.diode.sensitivity;
        if (!g)
            v->volts -= dt * (i + rate * dt * .5) / cap;
        else {
            double a = -expm1(-dt * g / cap);
            v->volts += a * (load.bias - v->volts - i / g) - rate / g * (dt - cap * a / g);
        }
        if (v->volts < 0) {
            v->volts = 0;
            v->below_zero = true;
        }
        if (v->volts <= b.threshold)
            v->high = false;
        else if (v->volts > b.threshold + b.physics.hysteresis)
            v->high = true;
        v->time = stop;
    }
}
static void step(Scope *p, Load l, int t) {
    double end = t / p->hz;
    if (p->scene.step)
        evolve(&p->node, p->board, &p->input, l, end);
    else
        linear(p, l, end);
}
static int measure(Scope *p) {
    Setting s = p->placement.setting;
    double bias = p->board.background;
    Load floating = {bias, 0, 0, 0}, down = {bias, 0, 1000. / p->board.pull_kohm, 0};
    p->node.time = 0;
    p->node.span = 0;
    p->node.below_zero = false;
    if (s.early) {
        step(p, floating, 12);
        step(p, down, 12 + s.early);
    }
    if (s.pull)
        step(p, floating, s.pull);
    Load sense = s.pull ? down : floating;
    if (s.up) {
        step(p, floating, s.up);
        sense = (Load){bias, 3.3, 1000. / 45, 0};
    }
    int code = 0;
    for (int i = 0; i < 9; i++) {
        step(p, sense, s.read + i + (i - 4) * s.extra);
        p->voltage[i] = p->node.volts;
        if (p->node.high) {
            assert(code == i && "Retain raw bits if the node rises again");
            code++;
        }
    }
    step(p, sense, s.period - 39);
    step(p, floating, s.period - 30);
    step(p, drive_high(bias, 3.3, p->board.drive_conductance), s.period);
    p->saturated += p->node.below_zero;
    return code;
}
int sample_scope(Scope *p, Span x, bool tx) {
    p->sending |= tx;
    bool done = x.end == p->next;
    if (x.from || x.to) {
        x.start -= p->release;
        x.end -= p->release;
        illuminate(&p->input, x);
    }
    if (!done)
        return G5_LISTEN;
    if (p->release >= p->change_at) {
        p->board.background += p->scene.shift;
        p->change_at = INFINITY;
    }
    // Alternating threshold at the same amplitude as a static unit offset.
    // Preserve the exact nominal level for the following gate.
    double nominal = p->board.threshold;
    unsigned half = p->scene.half_wave ? p->scene.half_wave : 1;
    p->board.threshold += .001 * p->scene.ripple * ((p->gates / half) % 2 ? 1 : -1);
    int code;
    Quiet *cache = &p->rest[(p->gates / half) % 2];
    ReferenceNode x0 = p->node;
    Setting s = p->placement.setting;
    if (!p->input.count && cache->cached && cache->threshold == p->board.threshold &&
        cache->background == p->board.background && cache->setting.up == s.up &&
        cache->setting.pull == s.pull && cache->setting.early == s.early &&
        cache->setting.extra == s.extra && cache->setting.read == s.read &&
        x0.volts == cache->fixed.volts && x0.high == cache->fixed.high &&
        x0.flux == cache->fixed.flux) {
        code = cache->code;
        p->node = cache->fixed;
        p->saturated += p->node.below_zero;
    } else {
        code = measure(p);
        if (!p->input.count && x0.volts == p->node.volts && x0.high == p->node.high &&
            x0.flux == p->node.flux) {
            cache->cached = true;
            cache->fixed = p->node;
            cache->code = code;
            cache->setting = s;
            cache->background = p->board.background;
            cache->threshold = p->board.threshold;
        }
    }
    p->last_code = code;
    p->board.threshold = nominal;
    p->input.count = 0;
    p->release = p->next;
    p->next += p->scene.period / p->hz;
    p->gates++;
    bool own = p->sending;
    p->sending = false;
    p->tx_gates += own;
    if (!p->placement.ready) {
        if (!p->placement.failed)
            answer(&p->placement, code);
        if (p->placement.ready)
            p->ready = p->gates * p->scene.period / p->hz;
        return G5_LISTEN;
    }
    if (own) {
        listen_break(&p->rx);
        // Four consecutive clipped looks, longer than an ordinary flash.
        if (code > 0 && code < 9)
            p->clipped = 0;
        else if (p->scene.adapt && ++p->clipped == 4) {
            reset_search(p);
            p->searches++;
            p->clipped = 0;
        }
        return G5_LISTEN;
    }
    p->clipped = 0;
    // Binary foil. Preserve only the chosen read, mapping its two
    // states to neighboring counts for the same local comparison.
    listen_count(&p->rx, p->scene.binary ? (code >= p->scene.binary ? 5 : 4) : code);
    if (!p->rx.sealed)
        return G5_LISTEN;
    assert(!p->pending && "Finish the previous train before publishing the next");
    p->pending = p->rx.sealed;
    for (unsigned i = 0; i < p->pending; i++)
        p->packet[i] = p->rx.bytes[i];
    return p->packet[p->pending - 1];
}

// Sweep an isolated discovery byte one CPU cycle at a time. Start each
// phase from the same settled state, without any TX or protocol feedback.
void probe_phases(Scene s, Path path) {
    assert(!s.binary && "Replay exactly the same nine-read counts in both listeners");
    Scope *base = instrument(s, 1, .055, 0), *p = malloc(sizeof(*p));
    assert(p);
    for (int i = 0; i < 300; i++)
        sample_scope(base, (Span){base->release, base->next, 0, 0}, false);
    assert(base->placement.ready && !base->pending &&
           "Check quiet calibration before sweeping phase");
    for (unsigned byte = 0x56; byte <= 0x57; byte++) {
        int accepted = 0, complete = 0, exact = 0, margin = s.period;
        for (int phase = 0; phase < s.period; phase++) {
            *p = *base;
            Listener rigid = p->rx;
            rigid.motion = 0;
            Light l = {0};
            double at = p->release;
            transmit(&l, path, koi6002ae.tx, at + (phase + .5) / p->hz, (uint8_t[]){byte}, 1);
            Ray ray = {&l, 0};
            unsigned marks = 0;
            bool replayed = false;
            while (p->next <= base->release + 130) {
                double end = fmin(p->next, boundary(&ray, at));
                unsigned before = p->gates;
                sample_scope(p, incident(&ray, &(Ray){0}, at, end), false);
                if (before != p->gates) {
                    if (p->rx.used)
                        marks = p->rx.used;
                    listen_count(&rigid, p->last_code);
                    if (rigid.sealed) {
                        assert(rigid.sealed == 1 && rigid.bytes[0] == byte &&
                               "Check even the fixed-edge diagnostic against the wire");
                        assert(!replayed && "An isolated byte must yield at most one train");
                        replayed = true;
                        if (rigid.single < margin)
                            margin = rigid.single;
                        exact++;
                    }
                }
                at = end;
            }
            assert((!p->pending || (p->pending == 1 && p->packet[0] == byte)) &&
                   "Compare each isolated publication with the transmitted byte");
            if (replayed)
                assert((rigid.single >= s.motion) == !!p->pending &&
                       "Check the inferred movement budget against the live listener");
            accepted += p->pending;
            complete += marks == (byte == 0x56 ? 5 : 4);
        }
        printf("  isolated %02x of %d phases by 130 us: expected marks %d, accepted %d, "
               "rigid %d, common movement budget %d cycles\n",
               byte, s.period, complete, accepted, exact, exact == s.period ? margin : -1);
    }
    free(p);
    free(base);
}

typedef struct {
    int single, deep, dark, hits;
    double quiet, reserve[3];
} Coverage;

// Observer only. Change pulse phase on an already running instrument.
// Compare the last three highs on the steady quiet reading.
// Compare the voltage at that index, even on gates that cross much earlier.
static void sensitivity(Scene s, double peak, Emitter tx, Coverage *out, int phases) {
    Scope *p = instrument(s, 1, .055, 0);
    while (!p->placement.ready && !p->placement.failed && p->gates < 300)
        sample_scope(p, (Span){p->release, p->next, 0, 0}, false);
    if (!p->placement.ready) {
        out->dark++;
        free(p);
        return;
    }
    for (int i = 0; i < 12; i++)
        measure(p);
    int q = measure(p);
    if (!q || q == 9) {
        out->dark++;
        free(p);
        return;
    }
    double trip = p->board.threshold;
    out->quiet = 1000 * (p->voltage[q - 1] - trip);
    for (int d = 0; d < 3; d++)
        out->reserve[d] = q > d ? 1000 * (p->voltage[q - 1 - d] - trip) : -INFINITY;
    ReferenceNode rest = p->node;
    tx.intensity = peak / 1000;
    Light l = {0};
    for (int j = 0; j < phases; j++) {
        p->node = rest;
        double g = s.period / 240.;
        double start = (1 + j / (double)phases) * g;
        l.count = 0;
        transmit(&l, (Path){1, 1}, tx, start, (uint8_t[]){255}, 1);
        Ray ray = {&l, 0};
        int best = 0;
        double margin[3] = {-INFINITY, -INFINITY, -INFINITY};
        for (int k = 0; k < 9; k++) {
            p->input.count = 0;
            double at = k * g;
            while (at < (k + 1) * g) {
                double end = fmin(boundary(&ray, at), (k + 1) * g);
                Span x = incident(&ray, &(Ray){0}, at, end);
                if (x.from || x.to)
                    illuminate(&p->input,
                               (Span){at == k * g ? 0 : at - k * g, end - k * g, x.from, x.to});
                at = end;
            }
            int drop = q - measure(p);
            if (drop > best)
                best = drop;
            for (int d = 0; d < 3 && d < q; d++)
                margin[d] = fmax(margin[d], 1000 * (trip - p->voltage[q - 1 - d]));
            out->hits += drop > 0;
        }
        out->single += best > 0;
        out->deep += best >= 2;
        for (int d = 0; d < 3; d++)
            out->reserve[d] = fmin(out->reserve[d], margin[d]);
    }
    free(p);
}

static void scan(int b, double bg, double peak, int mode, int g, Emitter tx, const char *name) {
    enum { PHASES = 48 };
    Scene s = {.unit = b,
               .period = g,
               .contrast = 2,
               .motion = 60,
               .split = mode != 0,
               .tune = mode >= 2,
               .assist = mode >= 3,
               .bank = mode == 3   ? TIGHT_BANK
                       : mode == 4 ? WIDE_BANK
                                   : AUTO_BANK,
               .background = bg,
               .step = .001};
    int count = 0, missing = 0, deep = 0, thin = 0, robust[3] = {0}, clipped = 0;
    double floor = INFINITY, base = 0, margin[3] = {0}, quiet = 0;
    for (int mv = -16; mv <= 16; mv++) {
        s.mv = mv;
        Coverage c = {0};
        sensitivity(s, peak, tx, &c, PHASES);
        double w = c.hits * g / (double)PHASES - g;
        floor = fmin(floor, w);
        count += w > 120;
        deep += c.deep;
        missing += PHASES - c.single;
        clipped += c.dark;
        thin += c.quiet < 1;
        for (int d = 0; d < 3; d++)
            robust[d] += c.reserve[d] >= 1;
        if (!mv) {
            base = w;
            memcpy(margin, c.reserve, sizeof(margin));
            quiet = c.quiet;
        }
    }
    printf("%s %d %g %g %d %d %.1f %.1f %d %d %d %d %d %d %d %d %.3f %.3f %.3f %.3f\n", name, b, bg,
           peak, g, mode, floor, base, count, missing, deep, clipped, thin, robust[0], robust[1],
           robust[2], quiet, margin[0], margin[1], margin[2]);
    fflush(stdout);
}

// Does a correct original byte survive substitution? Hold every other
// pulse fixed. The observer sees all nine bits through the monotonic count.
enum { WORDS = 1150 };
static int twin(Scene s, bool data, uint8_t record[WORDS]) {
    Scope *p = instrument(s, 1, .055, 0);
    Light l = {0};
    Emitter tx = koi6002ae.tx;
    tx.intensity = .009;
    uint8_t wire[8] = {255, 255, 255, data ? 254 : 255, 255, 255, 255, 255};
    transmit(&l, (Path){1, 1}, tx, 210.1, wire, 8);
    Ray ray = {&l, 0};
    Frontend f = settled(s.background / .045);
    Serial serial = {0};
    unsigned decoded = 0;
    double at = 0;
    while (p->gates < WORDS) {
        double end = fmin(p->next, boundary(&ray, at));
        Span x = incident(&ray, &(Ray){0}, at, end);
        Pulse pulse = detect(&f, (Detector){4.5, 2.2, true}, x, (Recovery){0});
        if (pulse.end > pulse.start)
            edge(&serial, (Clock){115200, 0, true}, pulse);
        latch(&serial, end);
        if (serial.full) {
            int byte = read_data(&serial);
            assert(decoded < 8 && byte == wire[decoded] &&
                   "Require both originals to resolve the data flash");
            decoded++;
        }
        unsigned i = p->gates;
        sample_scope(p, x, false);
        if (i != p->gates)
            record[i] = p->last_code;
        at = end;
    }
    assert(decoded == 8 && !serial.errors && !serial.overruns);
    int result = p->pending == 8 ? p->packet[3] : -1;
    free(p);
    return result;
}

// Sweep continuously across a quantization boundary, changing only
// the falling threshold. Distinguish information loss from abstention.
static int distinguish(Scene s, bool report) {
    uint8_t first[WORDS], second[WORDS];
    int a = twin(s, false, first), b = twin(s, true, second);
    int changed = 0;
    for (int j = 0; j < WORDS; j++)
        changed += first[j] != second[j];
    if (report)
        printf("twins %g %g %g %d %d %d %d\n", s.drive_us, s.background, s.mv, s.assist, changed, a,
               b);
    assert((a == -1 || a == 255) && (b == -1 || b == 254) &&
           "Compare both accepted messages to the original bytes");
    if (!changed)
        assert(a == -1 && b == -1 && "Identical records require the same decision");
    return !changed ? 0 : a == 255 && b == 254 ? 2 : 1;
}

void check_twins(void) {
    Scene s = {.unit = 1,
               .background = 45,
               .mv = -5,
               .period = 249,
               .step = .001,
               .contrast = 2,
               .motion = 60,
               .split = true,
               .tune = true};
    for (int half = 1; half <= 2; half++) {
        s.step = .001 / half;
        s.drive_us = 500;
        assert(distinguish(s, false) == 0 && "Retain the deliberately weak 2 kOhm reset control");
        s.drive_us = 0;
        assert(distinguish(s, false) == 1 && "Check whether the G5 drive preserves the flash");
        s.mv = -8;
        assert(distinguish(s, false) == 0 && "Look on both sides of the quiet quantizer boundary");
        s.mv = -5;
        s.assist = true;
        assert(distinguish(s, false) == 2 && "Place the late pull-up before decoding");
        s.assist = false;
    }
}

static void quantization(void) {
    puts("twins reset_override_uS background_uA offset_mV assisted changed fourth_FF fourth_FE");
    Scene s = {.unit = 1,
               .background = 45,
               .period = 249,
               .step = .001,
               .contrast = 2,
               .motion = 60,
               .split = true,
               .tune = true};
    for (int i = -16; i <= 16; i++) {
        s.mv = i;
        for (int j = 0; j < 3; j++) {
            s.assist = j == 2;
            s.drive_us = j == 0 ? 500 : 0;
            distinguish(s, true);
        }
    }
}

void frontier(void) {
    check_twins();
    quantization();

    puts("source unit bg power G mode min_width-G center-G above120 missing deep clipped thin "
         "safe_last safe_prior safe_third quiet_mV last_mV prior_mV third_mV");
    for (int b = 0; b < 2; b++) {
        for (int j = 0; j < 3; j++)
            for (int k = 0; k < 3; k++)
                scan(b, (double[]){0, .3, 5}[j], 9, k, 249, koi6002ae.tx, "AE");
        double bg = b ? .3 : 0;
        for (int g = 201; g <= 297; g += 96)
            scan(b, bg, 9, 2, g, koi6002ae.tx, "AE");
        scan(b, bg, 4.5, 2, 249, koi6002ae.tx, "AE");
        scan(b, bg, 9, 2, 249, koi6002a.tx, "A");
        scan(b, bg, 9, 2, 249, koi6713bt.tx, "BT");
        Part short_tx = koi6002ae;
        pulse_limit(&short_tx, -1);
        scan(b, bg, 7.2, 2, 249, short_tx.tx, "short");
        scan(b, 22.05, 9, 2, 249, koi6002ae.tx, "AE");
        scan(b, 45, 9, 2, 249, koi6002ae.tx, "AE");
        scan(b, 45, 9, 3, 249, koi6002ae.tx, "AE");
        scan(b, 45, 9, 4, 249, koi6002ae.tx, "AE");
    }
}
