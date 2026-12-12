#include "hgss.h"
#include "peer.h"
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *label[] = {"level", "edge", "sweep", "voltage", "balanced"};
static const char *mode[] = {"fixed", "locked", "guarded"};

typedef enum { MATCH, AMBIGUOUS, QUIET, MISMATCH, WRONG, UNSTABLE, OUTCOMES } Outcome;
typedef struct {
    unsigned n[OUTCOMES];
} Counts;
static Outcome score(Estimate e, const uint8_t *sent, unsigned n) {
    if (!e.calibrated)
        return UNSTABLE;
    if (!e.activity)
        return QUIET;
    if (!e.explanations && !e.pending)
        return MISMATCH;
    if (!resolved(&e))
        return AMBIGUOUS;
    return e.min_bytes == n && !memcmp(e.wire, sent, n) ? MATCH : WRONG;
}

static void report(const char *name, Counts c) {
    printf("%-24s", name);
    for (unsigned j = 0; j < OUTCOMES; j++)
        printf(" %6u", c.n[j]);
    puts("");
}

static SamplingTrial fast(void) {
    SamplingTrial b = ideal;
    b.window = 2.5;
    return b;
}

static double trial(Capture *c, SamplingTrial b, Instrument k, Policy p, Emitter tx, double cm,
                    double start, const uint8_t *wire, unsigned n) {
    Light l = {0};
    Transmission t = transmit(&l, (Path){cm, 1}, tx, start, wire, n);
    acquire(c, &l, b, k, p, t.end + 200);
    return t.end;
}

static Outcome judge(const Capture *c, double deadline, const uint8_t *wire, unsigned n) {
    return score(infer(c->gates, c->count, deadline, .25, STATIONARY), wire, n);
}

static Counts probes(SamplingTrial b, Instrument k, Policy p, Emitter tx, double cm) {
    Counts result = {0};
    double cadence = k == VOLTAGE ? b.conversion : b.window + b.reset;
    if (p != FIXED)
        cadence = fmax(cadence, b.window + b.delivery + b.action);
    for (int i = 0; i < 16; i++) {
        Capture c;
        uint8_t byte = 0x56;
        double end = trial(&c, b, k, p, tx, cm, 76 + cadence * i / 16, &byte, 1);
        result.n[judge(&c, end + 110, &byte, 1)]++;
    }
    return result;
}

static void compare(void) {
    for (int cm = 5; cm <= 10; cm += 5)
        for (int k = 0; k <= BALANCED; k++)
            for (int p = 0; p <= (k == BALANCED ? GUARDED : FIXED); p++) {
                char name[64];
                snprintf(name, sizeof(name), "%dcm %s %s", cm, label[k], mode[p]);
                Counts r = probes(ideal, k, p, koi6002ae.tx, cm);
                assert(!r.n[WRONG] && "Resolve support gaps before committing a byte");
                if (cm == 10 && (k == LEVEL || k == EDGE))
                    assert(r.n[QUIET] == 16 &&
                           "A threshold that never crosses cannot supply an edge");
                report(name, r);
            }
}

static void challenge(bool sweep) {
    SamplingTrial b = fast();
    Counts all = {0}, longer = {0};
    unsigned phases = sweep ? 16 : 1;
    for (unsigned j = 0; j < phases; j++)
        for (unsigned i = 0; i < 256; i++) {
            Capture c;
            uint8_t byte = i;
            double start = 76 + (b.window + b.reset) * ((i + j) % 16) / 16;
            double end = trial(&c, b, BALANCED, FIXED, koi6002ae.tx, 10, start, &byte, 1);
            Estimate e = infer(c.gates, c.count, end + 110, .25, STATIONARY);
            all.n[score(e, &byte, 1)]++;
            assert(e.explanations && e.min_bytes <= 1 && e.max_bytes >= 1 &&
                   ((e.wire[0] ^ byte) & ~e.unknown[0]) == 0 &&
                   "Check that the true wire byte survives before counting ambiguity");
        }
    report("every wire byte", all);
    assert(!all.n[WRONG] && all.n[MATCH] + all.n[AMBIGUOUS] == 256 * phases &&
           "Check the complete byte alphabet and preserve unresolved bit positions");
    Part parts[] = {koi6002a, koi6002ae, koi6713bt};
    for (unsigned j = 0; j < 3; j++)
        for (int sign = -2; sign <= 2; sign++)
            for (unsigned i = 0; i < 4; i++) {
                Hgss h = {.token = 0xabcd1234 + i};
                read_range(&h, 4000, 1, (uint8_t[]){0x56});
                assert(h.writes == 1 && h.wire[0][0] == (0xfa ^ 0xaa));
                Capture c;
                Emitter tx = parts[j].tx;
                tx.baud *= 1 + sign * (abs(sign) == 1 ? .0087 : .00113);
                double end = trial(&c, b, BALANCED, FIXED, tx, 10, 75 + i * .75, h.wire[0], 8);
                longer.n[judge(&c, end + 110, h.wire[0], 8)]++;
            }
    report("headers", longer);
    assert(longer.n[MATCH] == 60 &&
           "Verify every header with arbitrary tokens and off-grid clocks");
    uint8_t seq[MAX_WIRE];
    for (unsigned i = 0; i < MAX_WIRE; i++)
        seq[i] = 37 * i;
    Capture c;
    Emitter off = koi6002ae.tx;
    off.baud *= 1.00317;
    double end = trial(&c, b, BALANCED, FIXED, off, 10, 76, seq, MAX_WIRE);
    assert(judge(&c, end + 110, seq, MAX_WIRE) == MATCH &&
           "Fit drift from the readings over 136 bytes");
}
static void variation(void) {
    for (unsigned t = 1; t <= 4; t++) {
        SamplingTrial b = fast();
        b.tick = .0125 * t;
        char name[64];
        snprintf(name, sizeof(name), "%.1f ns 10cm", b.tick * 1000);
        Counts c = probes(b, BALANCED, FIXED, koi6002ae.tx, 10);
        report(name, c);
        assert(!c.n[WRONG]);
    }
    for (unsigned i = 0; i < 10; i++) {
        SamplingTrial b = fast();
        const char *names[] = {"dimmer",           "changed pad",     "steady",      "20 kHz steps",
                               "finite drive",     "one tick jitter", "coarse pull", "late action",
                               "reserve + jitter", "reserve 5cm"};
        double cm = 10;
        Policy p = FIXED;
        switch (i) {
        case 0:
            cm = sqrt(200);
            break;
        case 1:
            b.board.diode.fixed_pf = 5.3;
            b.board.diode.sensitivity = .05;
            b.board.threshold = 1.21;
            b.board.pull_kohm = 35;
            break;
        case 2:
            b.board.background = .3;
            break;
        case 3:
            b.board.background = .3;
            b.ripple = .0165;
            break;
        case 4:
            b.board.drive_conductance = 500;
            break;
        case 5:
            b.jitter = .0125;
            break;
        case 6:
            b.tick = .1;
            break;
        case 7:
            b.action = 2;
            p = GUARDED;
            break;
        case 8:
            b.reserve = 1;
            b.jitter = .0125;
            break;
        case 9:
            b.reserve = 1;
            b.jitter = .0125;
            cm = 5;
            break;
        }
        Counts r = probes(b, BALANCED, p, koi6002ae.tx, cm);
        if (i == 5)
            assert(r.n[UNSTABLE] == 16 &&
                   "Reject an unstable reference instead of reporting silence");
        report(names[i], r);
    }
}

static void timing_errors(void) {
    for (int i = 0; i < 4; i++) {
        SamplingTrial b = fast();
        b.window -= .5 * i;
        Counts plain = {0}, guard = {0};
        for (unsigned j = 0; j < 16; j++) {
            Capture c;
            uint8_t probe = 0x56;
            double end = trial(&c, b, BALANCED, FIXED, koi6002ae.tx, 10,
                               76 + j * (b.window + b.reset) / 16, &probe, 1);
            plain.n[judge(&c, end + 110, &probe, 1)]++;
            guard.n[score(infer(c.gates, c.count, end + 110, .25, ONE_FALSE_HIT), &probe, 1)]++;
        }
        printf("%.2f us cadence, 10 cm. Resolved %u/16, allowing a false hit %u/16\n",
               b.window + b.reset, plain.n[MATCH], guard.n[MATCH]);
        assert(!plain.n[WRONG] && !guard.n[WRONG]);
    }
}

static void evidence(void) {
    Capture a, b;
    uint8_t probe = 0x56, other = 0x57;
    SamplingTrial board = fast();
    double end = trial(&a, board, BALANCED, FIXED, koi6002ae.tx, 10, 76, &probe, 1);
    trial(&b, board, BALANCED, FIXED, koi6002ae.tx, 10, 76, &other, 1);
    assert(judge(&a, end + 110, &probe, 1) == MATCH);
    assert(judge(&b, end + 110, &other, 1) == MATCH);
    unsigned diff = 0;
    for (unsigned i = 0; i < a.count; i++)
        if (a.gates[i].code != b.gates[i].code) {
            a.gates[i].missing = true;
            diff++;
        }
    assert(diff == 1 && "Keep the distinguishing 56/57 gate visible");
    Estimate hidden = infer(a.gates, a.count, end + 110, .25, STATIONARY);
    assert(!resolved(&hidden) && (hidden.unknown[0] & 1) &&
           "A lost gate must leave both 56 and 57 possible");
    // Advance pull onset on the 84.65 µs gate by one tick. The resulting
    // readings are identical even though the input differs.
    for (unsigned i = 0; i < a.count; i++)
        a.gates[i].missing = false;
    SamplingTrial disturbed = board;
    disturbed.jitter = .0125;
    disturbed.jitter_from = 84;
    disturbed.jitter_until = 85;
    trial(&b, disturbed, BALANCED, FIXED, koi6002ae.tx, 10, 76, &other, 1);
    assert(a.count == b.count);
    for (unsigned i = 0; i < a.count; i++) {
        Gate x = a.gates[i], y = b.gates[i];
        assert(x.release == y.release && x.ready == y.ready && x.code == y.code &&
               "Recheck whether one unobserved pull timing error can counterfeit a pulse");
    }
    Estimate ambiguous = infer(b.gates, b.count, end + 110, .25, ONE_FALSE_HIT);
    assert(!resolved(&ambiguous) && ambiguous.fragile &&
           "Retain both explanations when a single early pull could invent the missing pulse");
    puts("Counterexample: one pull tick turns 57 into the same observations as 56.");
    disturbed.reserve = 1;
    trial(&b, disturbed, BALANCED, FIXED, koi6002ae.tx, 10, 76, &other, 1);
    assert(judge(&b, end + 110, &other, 1) != WRONG &&
           "Retest the one-tick reserve against the alias");
    Light off = {0};
    acquire(&a, &off, board, BALANCED, FIXED, 300);
    Estimate silent = infer(a.gates, a.count, 300, .25, STATIONARY);
    assert(!silent.activity && !resolved(&silent) && "Silence cannot confirm a predicted probe");

    Hgss h = {.token = 0x45a93c10};
    read_range(&h, 4000, 1, &probe);
    // The observer hands a modified byte to the world with its old checksum.
    // The decoder should return the corruption as received.
    h.wire[0][1] ^= 1;
    end = trial(&a, board, BALANCED, FIXED, koi6713bt.tx, 5, 76, h.wire[0], 8);
    assert(judge(&a, end + 110, h.wire[0], 8) == MATCH);
    assert(judge(&a, end + 200, h.wire[0], 8) == MATCH);
    assert(judge(&a, end - 100, h.wire[0], 8) != MATCH);
    for (unsigned i = 0; i < a.count; i++)
        if (a.gates[i].ready > end + 110)
            a.gates[i].code ^= 1;
    assert(judge(&a, end + 110, h.wire[0], 8) == MATCH &&
           "Ignore all observations after the deadline");

    // A second character can begin before the decoder sees another release.
    // Ending after one byte and continuing share an identical early prefix.
    const uint8_t two[] = {0x56, 0x00};
    trial(&a, board, BALANCED, FIXED, koi6002ae.tx, 10, 76, two, 2);
    trial(&b, board, BALANCED, FIXED, koi6002ae.tx, 10, 76, two, 1);
    double cut = 76 + 1e7 / 115200;
    Estimate early = infer(a.gates, a.count, cut, .25, STATIONARY);
    assert(early.pending && !resolved(&early));
    assert(judge(&a, cut + 110, two, 2) == MATCH && judge(&b, cut + 110, two, 1) == MATCH);
}

static unsigned differences(const Capture *a, const Capture *b) {
    assert(a->count == b->count);
    unsigned different = 0;
    for (unsigned i = 0; i < a->count; i++) {
        assert(fabs(a->gates[i].release - b->gates[i].release) < 1e-7);
        different += a->gates[i].code != b->gates[i].code;
    }
    return different;
}

static void physics(void) {
    // Compare the same physical inputs. Each unit recalibrates independently.
    const char *names[] = {"same equations", "forward",           "extra storage", "tail 35 ns",
                           "C(V) fit",       "bias gain",         "pull shape",    "combined",
                           "figure 5",       "figure 5 + reserve"};
    // Calculate each charge-domain baseline just once.
    Capture *base = calloc(16, sizeof(*base));
    assert(base);
    for (unsigned j = 0; j < 10; j++) {
        SamplingTrial b = fast();
        Physics *p = &b.board.physics;
        p->step = .001;
        p->forward = j > 0;
        p->figure5 = j >= 8;
        if (j == 9)
            b.reserve = 1;
        if (j == 2 || j == 7)
            p->extra_forward_pf = 40;
        if (j == 3 || j == 7)
            p->tail_us = .035;
        p->smooth_cap = j == 4 || j == 7;
        p->bias_gain = j == 5 || j == 7;
        p->nonlinear_pull = j == 6 || j == 7;
        if (j == 7)
            p->hysteresis = .2;
        Counts result = {0};
        unsigned clipped = 0, changed = 0;
        for (unsigned d = 1; d <= 4; d++)
            for (unsigned i = 0; i < 4; i++) {
                uint8_t byte = 0x56;
                Capture *a = &base[(d - 1) * 4 + i], c;
                SamplingTrial basic = fast();
                basic.board.drive_conductance = b.board.drive_conductance = 500;
                double start = 76 + i * .625;
                if (j == 0)
                    trial(a, basic, BALANCED, FIXED, koi6002ae.tx, d * 2.5, start, &byte, 1);
                double end = trial(&c, b, BALANCED, FIXED, koi6002ae.tx, d * 2.5, start, &byte, 1);
                if (a->below_zero)
                    clipped++;
                if (j == 0)
                    assert(a->below_zero == c.below_zero && a->pull_ticks == c.pull_ticks &&
                           !differences(a, &c) &&
                           "Check the two solvers before comparing different physical assumptions");
                if (differences(a, &c))
                    changed++;
                result.n[judge(&c, end + 110, &byte, 1)]++;
            }
        report(names[j], result);
        printf("  %u charge-model excursions, %u changed sequences\n", clipped, changed);
        assert(clipped == 4 && "Include close-range pulses that exhaust the reverse bias");
    }
    free(base);
}

static void recharge(void) {
    // Hold release spacing and sight line fixed. Keep the remainder of
    // each exposure floating for longer as active recharge shrinks.
    const double resets[] = {.25, .1, .05, .025};
    for (unsigned i = 0; i < 4; i++) {
        SamplingTrial b = fast();
        b.reset = resets[i];
        b.window = 2.75 - b.reset;
        b.board.drive_conductance = 500;
        b.board.physics.step = .001;
        unsigned changed = 0, correct = 0;
        for (unsigned j = 0; j < 4; j++) {
            uint8_t byte = 0x56;
            Capture a, c;
            double start = 76 + j * .625;
            b.board.physics.forward = false;
            b.board.physics.extra_forward_pf = 0;
            trial(&a, b, BALANCED, FIXED, koi6002ae.tx, 2.5, start, &byte, 1);
            b.board.physics.forward = true;
            b.board.physics.extra_forward_pf = 40;
            double end = trial(&c, b, BALANCED, FIXED, koi6002ae.tx, 2.5, start, &byte, 1);
            correct += judge(&c, end + 110, &byte, 1) == MATCH;
            changed += differences(&a, &c);
        }
        printf("%.0f ns recharge: %u changed readings, %u/4 resolved correctly\n", 1000 * b.reset,
               changed, correct);
    }
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--edges")) {
        edge_trials(true);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--headroom")) {
        electrical_margin(true);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--joint")) {
        joint_trials();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--map")) {
        explore(true);
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--cadence")) {
        cadences();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--shape")) {
        shaping();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--oscillator")) {
        oscillator();
        return 0;
    }
    if (argc == 2 && !strcmp(argv[1], "--feedback")) {
        feedback(true);
        return 0;
    }
    bool sweep = argc == 2 && !strcmp(argv[1], "--sweep");
    assert(argc == 1 || sweep);
    puts("                         match  ambig  quiet no-fit  wrong uncal.");
    verify_physics();
    compare();
    variation();
    challenge(sweep);
    evidence();
    timing_errors();
    if (sweep) {
        recharge();
        physics();
        margins();
        explore(false);
        shaping();
        feedback(false);
        oscillator();
        cadences();
        joint_trials();
        electrical_margin(false);
        edge_trials(false);
    }
}
