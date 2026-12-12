#include "instrument.h"
#include "stream.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
        observe_bank(&p->node, p->board, &p->input, p->placement.setting, p->hz, p->voltage);
    int q = observe_bank(&p->node, p->board, &p->input, p->placement.setting, p->hz, p->voltage);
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
            int drop = q - observe_bank(&p->node, p->board, &p->input, p->placement.setting, p->hz,
                                        p->voltage);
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
               .assist = mode >= 3 ? UP_TWO_TICKS : NO_UP,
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
typedef struct {
    int assisted, extra_gates;
    double latest;
} Timing;
static int twin(Scene s, bool data, uint8_t record[WORDS], Timing *timing) {
    Scope *p = instrument(s, 1, .055, 0);
    Light l = {0};
    Emitter tx = koi6002ae.tx;
    tx.intensity = .009;
    uint8_t wire[8] = {255, 255, 255, data ? 254 : 255, 255, 255, 255, 255};
    double start = 210.1 + (timing ? timing->extra_gates : 0) * s.period / p->hz;
    transmit(&l, (Path){1, 1}, tx, start, wire, 8);
    Ray ray = {&l, 0};
    Frontend f = settled(s.background / .045);
    Serial serial = {0};
    unsigned decoded = 0;
    double at = 0;
    while (p->gates < WORDS) {
        double end = fmin(p->next, boundary(&ray, at));
        Span x = incident(&ray, &(Ray){0}, at, end);
        Pulse pulse = detect(&f, (Detector){FILTER_DECISION, 2.2, true}, x, (Recovery){0});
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
    assert(p->placement.ready && p->ready < start &&
           "Finish quiet calibration before comparing flashes");
    assert(
        (!p->pending || (p->pending == sizeof(wire) && !memcmp(wire, p->packet, sizeof(wire)))) &&
        "Check both entire messages before reporting recovery");
    if (timing && !data) {
        timing->assisted += p->placement.setting.up != 0;
        timing->latest = fmax(timing->latest, p->ready);
    }
    int result = p->pending == 8 ? p->packet[3] : -1;
    free(p);
    return result;
}

// Sweep continuously across a quantization boundary, changing only
// the falling threshold. Distinguish information loss from abstention.
static int distinguish(Scene s, bool report, Timing *timing) {
    uint8_t first[WORDS], second[WORDS];
    int a = twin(s, false, first, timing), b = twin(s, true, second, timing);
    int changed = 0;
    for (int j = 0; j < WORDS; j++)
        changed += first[j] != second[j];
    if (report)
        printf("twins %g %g %g %d %d %d %d\n", s.reset_conductance, s.background, s.mv, s.assist,
               changed, a, b);
    assert((a == -1 || a == 255) && (b == -1 || b == 254) &&
           "Compare both accepted messages to the original bytes");
    if (!changed)
        assert(a == -1 && b == -1 && "Identical records require the same decision");
    return !changed ? 0 : a == 255 && b == 254 ? 2 : 1;
}

// Bound every possible waveform between darkness and continuous peak.
// Fixed schedule, scalar node, no optical tail. At the quiet fixed point,
// adding current can only lower V. The illuminated fixed point is a lower
// bound by the same ordering, including through the recharge.
static bool blind(Scene s, double peak) {
    Scope *p = instrument(s, 1, .055, 0);
    for (int i = 0; i < 300; i++)
        sample_scope(p, (Span){p->release, p->next, 0, 0}, false);
    assert(p->placement.ready && !p->board.physics.tail_us && !p->board.physics.bias_gain);
    Setting setting = p->placement.setting;
    int code[2];
    double quiet = p->node.volts;
    for (int k = 0; k < 2; k++) {
        double start = 0;
        for (int j = 0; j < 12; j++) {
            start = p->node.volts;
            code[k] = observe_bank(&p->node, p->board, &p->input, setting, p->hz, p->voltage);
        }
        assert(p->node.high && p->node.volts == start && start <= quiet &&
               "Settle both voltage bounds before comparing their words");
        p->board.background += peak * p->board.diode.sensitivity;
    }
    free(p);
    return code[0] == code[1];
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
        s.reset_conductance = 500;
        assert(distinguish(s, false, NULL) == 0 &&
               "Retain the deliberately weak 2 kOhm reset control");
        s.reset_conductance = 0;
        assert(distinguish(s, false, NULL) == 1 &&
               "Check whether the G5 drive preserves the flash");
        assert(!blind(s, 9) && "A moving word must lie between distinct endpoint words");
        s.mv = -8;
        assert(blind(s, 9) && "Check continuous peak before attributing erasure to phase");
        assert(distinguish(s, false, NULL) == 0 &&
               "Look on both sides of the quiet quantizer boundary");
        s.mv = -5;
        s.assist = UP_TWO_TICKS;
        assert(distinguish(s, false, NULL) == 2 && "Place the late pull-up before decoding");
        s.assist = NO_UP;
    }
    // Same arrival phase, entirely different time left for the reader.
    s.pull_up_kohm = 43;
    s.mv = -8;
    s.assist = UP_TWO_TICKS;
    assert(distinguish(s, false, NULL) == 0 &&
           "Check reach of the first load near current balance");
    s.assist = UP_ADAPT;
    Timing late = {.extra_gates = 100};
    assert(distinguish(s, false, NULL) == 1 && distinguish(s, false, &late) == 2 &&
           "Preserve the eight-slot guard after a long calibration");
    s.assist = UP_WORD;
    Timing fast = {0};
    assert(distinguish(s, false, &fast) == 2 && fast.latest < late.latest &&
           "Use all nine quiet bits to center earlier without borrowing the sender's clock");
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
    int erased = 0;
    for (int i = -16; i <= 16; i++) {
        s.mv = i;
        for (int j = 0; j < 3; j++) {
            s.assist = j == 2 ? UP_TWO_TICKS : NO_UP;
            s.reset_conductance = j == 0 ? 500 : 0;
            int outcome = distinguish(s, true, NULL);
            if (j == 1 && blind(s, 9)) {
                assert(!outcome && "Peak and quiet agree, check waveform bounds");
                erased++;
            }
        }
    }
    printf("Free discharge blind at every phase: %d of 33 offsets\n", erased);
    s.reset_conductance = 0;
    // Keep the calibrated unit and the falling threshold sweep. Change
    // only its pull-up, crossing the balance at (3.3 - 1.403) / 45 µA.
    for (int policy = UP_TWO_TICKS; policy <= UP_WORD; policy++)
        for (unsigned k = 0; k < 5; k++) {
            s.assist = (enum Assistance)policy;
            s.pull_up_kohm = (double[]){37, 42, 43, 45, 52}[k];
            int results[3] = {0};
            Timing timing = {0};
            for (int i = -16; i <= 16; i++) {
                s.mv = i;
                results[distinguish(s, false, &timing)]++;
            }
            const char *mode =
                (const char *[]){"off", "two", "one", "last", "adaptive", "word"}[policy];
            printf("assisted %s %.0f kOhm: %d placed by %.2f us, %d identical, %d undecided, %d "
                   "both correct\n",
                   mode, s.pull_up_kohm, timing.assisted, timing.latest, results[0], results[1],
                   results[2]);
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
