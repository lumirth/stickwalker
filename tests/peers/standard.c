// Original and substituted pairs. See infrared/standard.md for what each comparison means.
#include "world.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    double cm, lateral, yaw, throughput;
    double drive[2];       // Independent optical output factors, not battery voltages
    double sensitivity[2]; // Independent threshold factors
    double dc, khz, drift, alternate;
    bool filtered, broad;
    int width_limit; // -1 short, +1 long, 0 typical
    double latency[2], multiple;
    RecoveryOrigin origin;
    unsigned work;
    Sends *history;
    double stagger;
    unsigned id;
} Trial;

typedef struct {
    bool complete;
    unsigned retries;
    double linked, elapsed;
} Result;

static const Trial facing = {.cm = 5,
                             .throughput = 1,
                             .drive = {1, 1},
                             .sensitivity = {1, 1},
                             .latency = {60, 60},
                             .multiple = INFINITY,
                             .stagger = 1000,
                             .id = 2};

// Smooth alternatives through the candidate sheets' half-response points.
// Receiver angular response includes projection. Do not multiply by cos twice.
static double lobe(double radians, double half_degrees) {
    const double degree = acos(-1.) / 180;
    return pow(fmax(0, cos(radians)), log(.5) / log(cos(half_degrees * degree)));
}

static void configure(Endpoint *e, Trial t, int side) {
    double angle = atan2(t.lateral, t.cm), yaw = t.yaw * acos(-1.) / 180;
    double tx = angle + (side ? yaw : 0), rx = angle + (side ? 0 : yaw);
    double gain = lobe(tx, t.broad ? 30 : 15) * lobe(rx, 15);
    e->path = (Path){hypot(t.cm, t.lateral), gain * t.throughput};
    if (t.width_limit)
        e->detector.rxd_width = pulse_limit(&e->part, t.width_limit);
    e->part.tx.intensity *= t.drive[side];
    e->part.tx.baud *= 1 + (side ? t.drift : -t.drift);
    e->clock.baud = e->part.tx.baud;
    e->detector.bandpass = t.filtered;
    e->detector.decision *= t.sensitivity[side] * (t.filtered ? .5 : 1);
    e->front = settled(t.dc);
    if (t.khz) {
        e->half_period = 500 / t.khz;
        e->modulation = .3;
    }
    e->part.recovery = t.latency[side];
    e->initial_multiple = t.multiple;
    e->recovery_from = t.origin;
}

static bool accepted(Walker *w, Walker *other) {
    bool ok = w->done && w->state.irResult == IR_RESULT_NONE;
    check_gift(w, ok);
    if (ok) {
        assert(!memcmp(w->image + EEPROM_PEER_RECORDS, other->image + EEPROM_OWN_RECORDS,
                       sizeof(PeerRecords)) &&
               "Reject a completed trade with incorrect history");
        size_t icon = EEPROM_COURSE + offsetof(CourseResources, pokemonImage);
        assert(!memcmp(w->image + EEPROM_PEER_IMAGE, other->image + icon,
                       sizeof(((CourseResources *)0)->pokemonImage)));
        assert(w->work.irc.work.sessionToken == other->work.irc.work.sessionToken);
    }
    return ok;
}

// The terminal range stays in the cartridge FIFO after the count clears.
// Check every accepted payload byte against the provisioned fixture, even
// if the walker misses the refusal. Offsets here are on the wire.
static void check_status(const Cartridge *c) {
    uint8_t expected[104] = {[91] = 3, [92] = 1, [101] = 1, [102] = 0x23, [103] = 0x45};
    memset(expected + 16, 1, 40);
    for (size_t i = 0; i < sizeof(expected); i++)
        assert((c->fifo[8 + i] ^ 0xaa) == expected[i] &&
               "Check the complete HGSS status payload, including ID, flags and step order");
    assert(c->game.steps == 0x012345);
}

typedef struct {
    unsigned stride, unsupported, inconsistent, borrowed, loaded;
    double boost;
    unsigned mask; // bit 0 left, bit 1 right
    double response, service;
    unsigned n, passed, wrong, phantom, rejected, received, retries;
    double max_delta, request_delay;
    Scene scene[2];
    unsigned later, uncertain, invalid, borrowed_train, searches;
    unsigned accepted, triple, independent, faint, flashes, peak;
    int needed, single, multiple;
    char requester;
    bool verbose;
} Comparison;

static Result trial(bool report, const char *name, bool ds, Trial t, Comparison *compare) {
    Walker a, b;
    provision(&a, 1);
    a.packet_delay = t.work;
    Cartridge cart = {.period = 4000, .pause = 1000, .write_gap = 100, .game.token = 0xabcdef01};
    Endpoint *left = station(koi6002ae, 0);
    Endpoint *right = station(ds ? koi6713bt : koi6002ae, ds ? 0 : t.stagger);
    if (t.history) {
        left->observer = t.history;
        right->observer = t.history + 1;
    }
    left->walker = &a;
    if (ds) {
        right->cart = &cart;
        right->next = cart.period;
    } else {
        provision(&b, t.id);
        b.packet_delay = t.work;
        right->walker = &b;
    }
    configure(left, t, 0);
    configure(right, t, 1);
    right->alternate = t.alternate;
    if (compare) {
        // Recompute both paths. 2.1 mW/sr, 10 degree outgoing half-angle.
        // The receiver response to 940 nm is an independent scenario.
        Endpoint *ends[] = {left, right};
        for (unsigned side = 0; side < 2; side++) {
            Endpoint *e = ends[side];
            bool stick = compare->mask & (1u << side);
            bool target = compare->mask & (1u << (side ^ 1));
            double angle = atan2(t.lateral, t.cm), yaw = t.yaw * acos(-1.) / 180;
            double tx = angle + (side ? yaw : 0), rx = angle + (side ? 0 : yaw);
            e->path.transmission =
                t.throughput * lobe(tx, stick ? 10 : 15) * lobe(rx, target ? 20 : 15);
            if (stick) {
                assert(e->walker);
                e->part.tx.intensity = 2.1 * (side && compare->boost ? compare->boost : 1);
                e->part.tx.width = 3e6 / (16 * e->part.tx.baud);
                if (!target)
                    e->path.transmission *= compare->response;
                if (compare->scene[side].period) {
                    double rate = e->clock.baud / 115200.;
                    Scene scene = compare->scene[side];
                    scene.background += t.dc * (scene.unit ? .045 : .055);
                    e->scope = instrument(scene, rate, target ? .060 : .055, e->start);
                    e->delivery = compare->service / rate;
                    continue;
                }
                e->pad = calloc(1, sizeof(*e->pad));
                assert(e->pad);
                prepare_pad(e->pad, e->clock.baud / 115200., target ? .060 : .055, e->start);
                load_specimen(e->pad, compare->loaded & (1u << side));
                if (compare->stride)
                    use_joint(e->pad, compare->stride);
                e->pad->service = compare->service;
            }
        }
    }
    double start = right->start;
    double horizon = start + 3000000;
    simulate(left, right, horizon);
    bool l, r;
    if (ds) {
        l = a.done && a.state.irResult == IR_RESULT_REJECTED;
        r = cart.game.state == REGISTERED;
        if (r)
            check_status(&cart);
        check_gift(&a, false);
    } else {
        l = accepted(&a, &b);
        r = accepted(&b, &a);
    }
    double done = a.done ? a.now / left->ticks_per_us : horizon;
    if (!ds)
        done = fmax(done, b.done ? start + b.now / right->ticks_per_us : horizon);
    double request = left->first_request;
    if (right->first_request && (!request || right->first_request < request))
        request = right->first_request;
    unsigned attempts = left->probes + right->probes;
    unsigned initial = ds ? 1 : 2;
    assert(attempts >= initial && "Both walkers must start within the trial");
    Result out = {l && r, attempts - initial, request ? request - start : -1, done - start};
    assert(!left->front.overload && !right->front.overload);
    if (report) {
        printf("%s,%s,%.3f,%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
               "%.4f,%u,%u,%u,%u,%d,%d,%d,%d,%u,",
               ds ? "HGSS" : "trade", name, t.cm, t.lateral, t.yaw,
               irradiance(left->path, left->part.tx.intensity),
               irradiance(right->path, right->part.tx.intensity), t.latency[0], t.latency[1],
               t.multiple, t.work / 7.3728, t.khz, start, out.linked, out.elapsed, t.drift,
               ds ? 0 : t.id, left->received, right->received, out.retries, l, r, a.done,
               ds ? !!isinf(right->next) : b.done, left->serial.errors + right->serial.errors);
        printf("%.3f,%u,%.4g,%.4g,%.3f,%.3f,%.1f,%d,%s,%d\n", t.throughput, t.broad ? 30u : 15u,
               t.drive[0], t.drive[1], left->detector.decision, right->detector.decision, t.dc,
               t.filtered, t.origin == STOP_END ? "stop" : "light", t.width_limit);
    }
    if (compare) {
        compare->requester = !request ? '-' : request == left->first_request ? 'L' : 'R';
        Endpoint *ends[] = {left, right};
        for (unsigned i = 0; i < 2; i++) {
            Endpoint *e = ends[i];
            if (e->scope) {
                Scope *p = e->scope;
                Listener *q = &p->rx;
                listen_break(q);
                compare->received += e->decoded;
                compare->wrong += e->wrong;
                compare->phantom += e->phantom;
                compare->rejected += q->refused;
                compare->later += q->later;
                if (q->needed > compare->needed)
                    compare->needed = q->needed;
                if (q->accepted && (!compare->accepted || q->single < compare->single))
                    compare->single = q->single;
                if (q->accepted && (!compare->accepted || q->multiple < compare->multiple))
                    compare->multiple = q->multiple;
                compare->accepted += q->accepted;
                if (q->peak > compare->peak)
                    compare->peak = q->peak;
                compare->triple += q->triple;
                compare->independent += q->independent;
                compare->faint += q->faint;
                compare->flashes += q->flashes;
                compare->uncertain += q->uncertain;
                compare->searches += p->searches;
                compare->invalid += q->invalid;
                compare->borrowed_train += q->borrowed;
                assert(!e->serial.overruns);
                if (compare->verbose) {
                    printf("  %u placed %.1f early %d pull %d up %d read %d, %u gates %u tx %u "
                           "saturated, %u "
                           "trains %u eager %u withheld %u invalid %u late %u borrowed %u "
                           "wrong %u phantom\n",
                           i, p->ready, p->placement.setting.early, p->placement.setting.pull,
                           p->placement.setting.up, p->placement.setting.read, p->gates,
                           p->tx_gates, p->saturated, q->trains, q->decided, q->refused, q->invalid,
                           q->later, q->borrowed, e->wrong, e->phantom);
                }
                free(p);
                continue;
            }
            if (!e->pad)
                continue;
            compare->wrong += e->wrong;
            compare->phantom += e->phantom;
            compare->received += e->decoded;
            compare->rejected += e->pad->reader.rejected + e->pad->joint.rejected;
            compare->unsupported += e->pad->joint.unsupported;
            compare->inconsistent += e->pad->joint.inconsistent;
            compare->borrowed += e->pad->joint.borrowed;
            free(e->pad);
        }
    }
    free(left);
    free(right);
    return out;
}

static Result run(bool report, const char *name, bool ds, Trial t) {
    return trial(report, name, ds, t, NULL);
}

// Comparisons use the same two peers and vary only the named conditions.
// Keep the common-use rows in the fast suite as well as the CSV.
static Result ordinary(bool ds, bool report, Trial t, Comparison *c) {
    Result r = run(report, "ordinary", ds, t);
    assert(r.complete && !r.retries && r.linked > 0 && r.elapsed > r.linked &&
           "Check both original outcomes and first-attempt timing before changing the standard");
    if (c) {
        Result v = trial(false, "substitute", ds, t, c);
        if (c->stride && !c->n)
            assert(v.complete && !v.retries &&
                   "Preserve a local turn through calibration and check first-reply timing");
        c->n++;
        c->passed += v.complete && !v.retries;
        c->retries += v.retries;
        if (v.complete) {
            c->request_delay = fmax(c->request_delay, v.linked - r.linked);
            c->max_delta = fmax(c->max_delta, v.elapsed - r.elapsed);
        }
        if (!v.complete || v.retries)
            printf("  row %u: %s retries=%u drift=%g cm=%g yaw=%g\n", c->n,
                   v.complete ? "complete" : "failed", v.retries, t.drift, t.cm, t.yaw);
    }
    return r;
}

static void study(bool ds, bool report, Comparison *c) {
    Result center = ordinary(ds, report, facing, c);
    // A change of an entire watch tick warrants rechecking the reference.
    const double tick = COUNT / 7.3728;
    assert(fabs(center.linked - (ds ? 8000 : 1868.65)) < tick &&
           fabs(center.elapsed - (ds ? 20812.99 : 291205.81)) < tick &&
           "Re-derive the reference timing in infrared/standard.md");
    Trial t = facing;
    for (int i = 1; i <= 4; i++) {
        if (i == 2)
            continue;
        t.cm = 2.5 * i;
        ordinary(ds, report, t, c);
    }
    t = facing;
    t.throughput = .25;
    ordinary(ds, report, t, c);
    t.lateral = .51;
    ordinary(ds, report, t, c);
    t.lateral = 0;
    t.yaw = 15;
    ordinary(ds, report, t, c);
    t = facing;
    t.filtered = true;
    ordinary(ds, report, t, c);
    t.dc = 490;
    Result steady = run(report, "steady", ds, t);
    assert(steady.complete && "Initialize the filter at the settled background");
    t.dc = 0;
    for (unsigned i = 20; i <= 200; i *= 10) {
        t.khz = i;
        ordinary(ds, report, t, c);
    }
    for (int sign = -1; sign <= 1; sign += 2) {
        t = facing;
        t.drift = sign * .0087;
        ordinary(ds, report, t, c);
    }
    if (!ds) {
        t = facing;
        t.stagger = 50000;
        ordinary(ds, report, t, c);
    }

    if (c)
        return;
    t = facing;
    t.latency[0] = t.latency[1] = 200;
    Result hard = run(report, "mute", ds, t);
    t.multiple = 16;
    Result strong = run(report, "recover", ds, t);
    t.throughput = .25;
    Result weak = run(report, "recover-dim", ds, t);
    t.multiple = 4;
    Result shallow = run(report, "recover-shallow", ds, t);
    assert(!hard.complete && strong.complete && !weak.complete && shallow.complete &&
           "Separate hard muting from signal-dependent recovery at the same latency");
    t = facing;
    t.latency[0] = t.latency[1] = 200;
    for (unsigned i = 1; i <= 4; i++) {
        t.work = COUNT * i;
        Result r = run(report, "work", ds, t);
        assert(r.complete == (i >= 3) && "Check packet preparation against the reply window");
    }
    if (!report) {
        printf("%s: request %.3f ms, complete %.3f ms. Recovery and timing controls passed.\n",
               ds ? "HGSS" : "Trade", center.linked / 1000, center.elapsed / 1000);
        return;
    }
    t.work = 0;
    t.origin = PULSE_END;
    run(true, "last-light", ds, t);
    for (unsigned i = 0; i < 2; i++) {
        t = facing;
        for (unsigned us = 150; us <= 200; us += 50) {
            t.latency[i] = us;
            Result one = run(true, i ? "right-mute" : "left-mute", ds, t);
            assert(one.complete == (ds && !i) && "Recheck which endpoint misses the fast reply");
        }
    }
    const double distances[] = {1, 2.5, 5, 7.5, 10, 12.5, 15, 20, 21, 30, 60, 61};
    for (unsigned i = 0; i < sizeof(distances) / sizeof(*distances); i++) {
        t = facing;
        t.cm = distances[i];
        run(true, "range", ds, t);
        t.throughput = .25;
        run(true, "quarter", ds, t);
        t.throughput = 1;
        t.drive[0] = t.drive[1] = 9;
        run(true, "bright", ds, t);
        t.drive[0] = t.drive[1] = 1;
        t.lateral = .51;
        run(true, "offset", ds, t);
        t.broad = true;
        run(true, "broad", ds, t);
    }
    t = facing;
    t.cm = 1;
    t.lateral = .51;
    t.throughput = .25;
    Result near = run(true, "close", ds, t);
    t.broad = true;
    Result wide = run(true, "close", ds, t);
    assert(!near.complete && wide.complete && "Check the two off-axis lobes at short range");
    for (int i = 0; i <= 6; i++) {
        t = facing;
        t.throughput = .25;
        t.yaw = i * 5;
        run(true, "aim", ds, t);
    }
    for (unsigned i = 0; i < 2; i++) {
        t = facing;
        t.drive[i] = 1. / 20;
        Result faint = run(true, i ? "right-tx" : "left-tx", ds, t);
        t.sensitivity[1 - i] = .75;
        Result lower = run(true, i ? "left-rx" : "right-rx", ds, t);
        assert(!faint.complete && lower.complete &&
               "Pair each transmitter with the opposite detector");
    }
    for (int limit = -1; limit <= 1; limit += 2) {
        t = facing;
        t.width_limit = limit;
        run(true, "pulse", ds, t);
    }
    // Same settled port background as the G5 passive discharge study.
    // Give both original peers the same incident pulse peak.
    for (int cm = 10; cm <= 20; cm += 10) {
        t = facing;
        t.cm = cm;
        t.dc = 490;
        t.filtered = true;
        run(true, "steady", ds, t);
    }
    // Hold the optical signal fixed near the filtered decision boundary.
    // Static changes of threshold bound a sensitivity experiment, not a
    // stochastic simulation of background noise.
    for (unsigned cm = 23; cm <= 25; cm++) {
        t = facing;
        t.cm = cm;
        t.filtered = true;
        t.dc = 490;
        for (int sign = -1; sign <= 1; sign++) {
            t.sensitivity[0] = t.sensitivity[1] = 1 + sign * 3 * noise_rms(t.dc) / 4.5;
            run(true, "background", ds, t);
        }
    }
    // Counterfactual resistive drive with fixed 1.5 V drop. Change only
    // the left walker, holding its receiver and the other unit constant.
    for (int i = 0; i < 3; i++) {
        t = facing;
        t.throughput = .25;
        t.drive[0] = (3.0 - .3 * i - 1.5) / 1.5;
        run(true, "supply", ds, t);
        t.cm = 8.5;
        run(true, "supply", ds, t);
    }
    if (!ds) {
        double delays[] = {0, 50, 100, 145, 150, 160, 200, 1000, 50000, 100000};
        for (unsigned i = 0; i < sizeof(delays) / sizeof(*delays); i++) {
            t = facing;
            t.stagger = delays[i];
            run(true, "stagger", false, t);
            t.id = 22;
            run(true, "stagger", false, t);
        }
    }
}

void standard(bool expanded) {
    if (expanded)
        puts("pair,trial,cm,offset_cm,yaw_deg,left_tx_uW_cm2,right_tx_uW_cm2,left_recovery_us,"
             "right_recovery_us,"
             "initial_multiple,work_us,kHz,stagger_us,request_us,elapsed_us,drift,id,"
             "left_bytes,right_bytes,reprobes,left_ok,right_ok,left_done,right_done,serial_errors,"
             "throughput,tx_half_deg,left_drive,right_drive,left_threshold_uW_cm2,"
             "right_threshold_uW_cm2,dc_uW_cm2,filtered,origin,width_limit");
    study(false, expanded, NULL);
    study(true, expanded, NULL);
}

void substitute(unsigned stride) {
    for (unsigned row = 1; row <= (stride ? 6u : 4u); row++) {
        unsigned mask = row > 4 ? 3 : row;
        Comparison c = {.loaded = row > 4 ? row - 4 : 0,
                        .stride = stride,
                        .mask = mask == 4 ? 1 : mask,
                        .response = 1,
                        .service = 10};
        study(mask == 4, false, &c);
        printf("%s mask %u: %u/%u first try, %u retries, %u G5 bytes, %u wrong, %u phantom, %u "
               "refusals, max delay %.2f us\n",
               mask == 4 ? "HGSS" : "trade", c.mask, c.passed, c.n, c.retries, c.received, c.wrong,
               c.phantom, c.rejected, c.max_delta);
        if (stride) {
            printf("  %u cycles, B mask %u, %u without coverage, %u inconsistent, %u carried\n",
                   stride, c.loaded, c.unsupported, c.inconsistent, c.borrowed);
            assert(!c.wrong && !c.phantom &&
                   "Examine every delivered byte before counting completions");
        }
        fflush(stdout);
        assert(c.received &&
               "Confirm the substituted endpoint received data before comparing outcomes");
    }
    if (stride) {
        Trial t = facing;
        t.throughput = .25;
        t.yaw = 15;
        for (unsigned mask = 2; mask <= 3; mask++)
            for (int f = 1; f <= 3; f++) {
                Comparison c = {
                    .stride = stride, .mask = mask, .response = 1, .service = 10, .boost = f};
                Result r = trial(false, "direction", false, t, &c);
                printf("yaw mask %u right light x%d: complete %u retries %u decisions %u wrong %u "
                       "phantom %u refused %u\n",
                       mask, f, r.complete, r.retries, c.received, c.wrong, c.phantom, c.rejected);
            }
    }
    for (unsigned i = 0; i < 4; i++) {
        const double us[] = {0, 10, 40, 80};
        Comparison c = {.stride = stride, .mask = 1, .response = 1, .service = us[i]};
        Result a = trial(false, "service", false, facing, &c);
        Result b = trial(false, "service", true, facing, &c);
        printf("delivery %.0f us: trade %d HGSS %d, %u wrong %u phantom\n", us[i], a.complete,
               b.complete, c.wrong, c.phantom);
    }
    for (int ds = 0; ds < 2; ds++) {
        Comparison c = {.stride = stride, .mask = 1, .response = .1, .service = 10};
        Result a = trial(false, "spectral", ds, facing, &c);
        printf("10%% return response: %s completion %d\n", ds ? "HGSS" : "trade", a.complete);
    }
}

// Programmed light on a hypothetical 3/16 Stick at the same baud.
// Preserve actual clock phases, scheduling and outcomes on the originals.
static double tail(const Sent *s) {
    double bit = (s->end - s->start) / (10 * s->count);
    unsigned blank = 1;
    uint8_t last = s->wire[s->count - 1];
    for (unsigned mask = 0x80; mask && (last & mask); mask >>= 1)
        blank++;
    return (1 + blank - 3. / 16) * bit;
}

// Compare memory on the scale of one character, one header and one
// page. Normalized to a sustained high. No rail coupling is assumed.
typedef struct {
    double at;
    double level[3];
} History;
static const double bytes[] = {1, 8, 136};
static void hold(History *h, double until, double target) {
    assert(until >= h->at);
    for (int j = 0; j < 3; j++)
        h->level[j] +=
            (target - h->level[j]) * -expm1(-(until - h->at) / (bytes[j] * 1e7 / 115200));
    h->at = until;
}

static unsigned light_train(History *h, const Sent *s) {
    unsigned n = 0;
    double bit = (s->end - s->start) / (10 * s->count);
    for (unsigned j = 0; j < s->count; j++)
        for (unsigned b = 0; b < 9; b++)
            if (!((s->wire[j] * 2) & (1u << b))) {
                double t = s->start + (10 * j + b) * bit;
                hold(h, t, 0);
                hold(h, t + 3 * bit / 16, 1);
                n++;
            }
    assert(fabs(s->end - h->at - tail(s)) < 1e-6 &&
           "Count the final stop and every trailing one after the last transmitted pulse");
    return n;
}

static void chronology(const char *name, Trial t, bool ds) {
    Sends log[2] = {0};
    t.history = log;
    Result r = trial(false, name, ds, t, NULL);
    assert(r.complete && !r.retries && "Check original outcomes before using these turn times");
    printf("%s complete %d retries %u\n", name, r.complete, r.retries);
    for (int side = 0; side < (ds ? 1 : 2); side++) {
        History state = {0};
        Sends *local = &log[side], *peer = &log[side ^ 1];
        for (unsigned i = 0; i < local->count; i++) {
            const Sent *s = &local->entries[i];
            unsigned pulses = light_train(&state, s);
            unsigned k = 0;
            while (k < peer->count && peer->entries[k].start < s->start)
                k++;
            const Sent *next = k < peer->count ? &peer->entries[k] : NULL;
            if (next && i + 1 < local->count && next->start >= local->entries[i + 1].start)
                next = NULL;
            printf("%s %d %02x %3u %4u %10.2f %9.2f %6.2f %6.2f", name, side, s->wire[0] ^ 0xaa,
                   s->count, pulses, s->start, s->end - s->start, s->end - s->last_off, tail(s));
            if (next) {
                hold(&state, next->start, 0);
                printf(" %02x %9.2f %9.2f", next->wire[0] ^ 0xaa, next->start - s->end,
                       next->start - s->end + tail(s));
                for (int j = 0; j < 3; j++)
                    printf(" %.5f", state.level[j]);
            }
            if (s->count == 8 && i < 2) {
                printf(" wire ");
                for (unsigned j = 0; j < s->count; j++)
                    printf("%02x", s->wire[j]);
            }
            putchar('\n');
        }
    }
}

void turns(void) {
    puts("scenario side command bytes pulses start duration original_tail 3/16_tail next stop_gap "
         "off_gap (us) residual_1B 8B 136B");
    chronology("trade", facing, false);
    chronology("HGSS", facing, true);
    Trial t = facing;
    t.stagger = 150;
    chronology("close", t, false);
    t = facing;
    t.drift = .0087;
    chronology("drift", t, false);
}

static void summary(const char *name, Comparison c) {
    printf("%-18s %u/%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %d %d %d\n", name, c.passed,
           c.n, c.received, c.wrong, c.phantom, c.rejected, c.uncertain, c.later, c.invalid,
           c.borrowed_train, c.searches, c.triple, c.independent, c.accepted, c.faint, c.flashes,
           c.peak, c.needed, c.single, c.multiple);
    fflush(stdout);
    assert(!c.wrong && !c.phantom &&
           "Inspect the whole wire train before relying on a completed conversation");
}
static bool paired(const char *name, bool ds, Trial t, Comparison c) {
    Result original = run(false, name, ds, t);
    Result sub = trial(false, name, ds, t, &c);
    printf("original=%d sub=%d retries=%u/%u request=%c ", original.complete, sub.complete,
           original.retries, sub.retries, c.requester);
    if (original.complete && sub.complete)
        printf("extra_us=%.1f/%.1f ", sub.linked - original.linked, sub.elapsed - original.elapsed);
    c.passed = sub.complete && !sub.retries;
    c.n = 1;
    summary(name, c);
    return c.passed;
}
void conversations(bool nonlinear) {
    Scene a = {.period = 249,
               .contrast = 2,
               .motion = 60,
               .split = true,
               .tune = true,
               .assist = true,
               .adapt = true,
               .step = nonlinear ? .001 : 0};
    Scene b = a;
    b.unit = 1;
    b.background = .3;
    Comparison c = {.scene = {a, b}, .response = 1, .service = 10, .mask = 1, .verbose = nonlinear};
    puts("trial first bytes wrong unmatched withheld uncertain rescued invalid borrow searches "
         "triple flexible sealed weak flashes peak needed single multiple");
    if (!nonlinear) {
        for (int i = 0; i < 4; i++) {
            Comparison ordinary = c;
            ordinary.mask = i == 3 ? 1 : i + 1;
            study(i == 3, false, &ordinary);
            summary((const char *[]){"left", "right", "both", "HGSS"}[i], ordinary);
            printf("  max added time among completions (us) request %.1f finish %.1f\n",
                   ordinary.request_delay, ordinary.max_delta);
        }
        // Two bus edges on either side, holding the edge allowance
        // fixed just beyond the single-character ambiguity at 249.
        for (int g = 243; g <= 255; g += 6) {
            Comparison both = c;
            both.mask = 3;
            both.scene[0].motion = both.scene[1].motion = 63;
            both.scene[0].period = both.scene[1].period = g;
            study(false, false, &both);
            printf("G=%d extra_us=%.1f/%.1f ", g, both.request_delay, both.max_delta);
            summary("both allow 63", both);
        }
        Trial yaw = facing;
        yaw.throughput = .25;
        yaw.yaw = 15;
        Comparison right = c;
        right.mask = 2;
        right.boost = 3;
        paired("yaw TX x3", false, yaw, right);
        right = c;
        right.response = .1;
        paired("940 gain .1", false, facing, right);
    }
    Trial dim = facing;
    dim.drive[1] = 1. / 16;
    c.scene[0] = b;
    c.scene[0].echo = 1500;
    bool weak = paired("weak walker", false, dim, c);
    assert(weak && "Recheck split placement and turn timing at the original's direct threshold");
    Trial mixed = dim;
    mixed.filtered = true;
    mixed.alternate = .8;
    paired("alternating", false, mixed, c);
    Comparison shift = c;
    shift.scene[0].mv = 2;
    paired("static 2mV", false, dim, shift);
    if (nonlinear) {
        Comparison wider = shift;
        wider.scene[0].motion = 63;
        paired("allow 63", false, dim, wider);
        wider.scene[0].motion = 66;
        paired("allow 66", false, dim, wider);
    }
    shift.scene[0].mv = 0;
    shift.scene[0].ripple = 2;
    bool two = paired("alternating 2mV", false, dim, shift);
    shift.scene[0].one_phase = true;
    bool one = paired("one phase", false, dim, shift);
    assert(two != one && two == nonlinear &&
           "Check both quiet phases and compare both circuit models");
    shift.scene[0].one_phase = false;
    shift.scene[0].contrast = 3;
    paired("contrast 3", false, dim, shift);
    if (nonlinear) {
        Trial hot = dim;
        hot.filtered = true;
        hot.dc = 1000;
        Comparison sun = c;
        sun.scene[0].background = 0;
        sun.scene[0].mv = -5;
        paired("bright weak", false, hot, sun);
        sun.scene[0].bank = TIGHT_BANK;
        sun.scene[0].contrast = 5;
        paired("bright deep", false, hot, sun);
        sun.scene[0].ripple = 2;
        sun.scene[0].half_wave = 3;
        sun.scene[0].bank = AUTO_BANK;
        sun.scene[0].contrast = 3;
        paired("recenter deep", false, hot, sun);
        sun.scene[0].contrast = 2;
        bool recentered = paired("recenter shallow", false, hot, sun);
        sun.scene[0].binary = 4;
        bool earlier = paired("recenter fourth", false, hot, sun);
        assert(recentered && !earlier && "Compare margins after moving the read bank");
        sun.scene[0].binary = 0;
        sun.scene[0].bank = WIDE_BANK;
        sun.scene[0].contrast = 3;
        paired("bright varying", false, hot, sun);
        sun.scene[0].contrast = 2;
        paired("bright shallow", false, hot, sun);
        sun.scene[0].binary = 4;
        bool fourth = paired("fourth read", false, hot, sun);
        assert(fourth && "Check the earlier quiet high under the delayed pull-up");
        sun.scene[0].binary = 3;
        paired("third read", false, hot, sun);
        paired("HGSS", true, facing, c);
        Trial warm = facing;
        warm.filtered = true;
        warm.dc = 490;
        paired("background", false, warm, c);
        c.scene[0] = a;
        c.scene[0].unit = 2;
        c.scene[0].drive = 4;
        c.scene[0].background = .1;
        paired("tail", false, facing, c);
        c.scene[0] = a;
        c.mask = 3;
        paired("unlike", false, facing, c);
        return;
    }
    Comparison slow = c;
    slow.service = 100;
    paired("100us service", false, facing, slow);
    slow.service = 600;
    paired("600us service", false, facing, slow);
    dim.width_limit = -1;
    paired("short weak", false, dim, c);
    dim.width_limit = 0;
    dim.drive[1] = 1. / 20;
    dim.filtered = true;
    paired("filtered weak", false, dim, c);
    dim.drive[1] = 1. / 16;
    dim.dc = 490;
    paired("warm weak", false, dim, c);
    c.scene[0].shift = 5;
    bool adjusted = paired("changed", false, facing, c);
    c.scene[0].adapt = false;
    bool fixed = paired("fixed", false, facing, c);
    assert(adjusted && !fixed && "Test a fresh placement during local transmission after clipping");
}
