// Original pairs only. See infrared/standard.md for what each comparison means.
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
    double dc, khz, drift;
    bool filtered, broad;
    int width_limit; // -1 short, +1 long, 0 typical
    double latency[2], multiple;
    RecoveryOrigin origin;
    unsigned work;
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
    if (t.width_limit) {
        e->part.tx.width = t.width_limit < 0 ? 1.5 : (e->cart ? 2 : 1.8);
        e->part.tx.rise = e->cart ? .6 : .1;
        e->part.tx.fall = e->cart ? .6 : .15;
        e->detector.rxd_width = t.width_limit < 0 ? 1.4 : (e->cart ? 3 : 4);
    }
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

static Result run(bool report, const char *name, bool ds, Trial t) {
    Walker a, b;
    provision(&a, 1);
    a.packet_delay = t.work;
    Cartridge cart = {.period = 4000, .pause = 1000, .write_gap = 100, .game.token = 0xabcdef01};
    Endpoint *left = station(koi6002ae, 0);
    Endpoint *right = station(ds ? koi6713 : koi6002ae, ds ? 0 : t.stagger);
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
    free(left);
    free(right);
    return out;
}

// Comparisons use the same two peers and vary only the named conditions.
// Keep the common-use rows in the fast suite as well as the CSV.
static Result ordinary(bool ds, bool report, Trial t) {
    Result r = run(report, "ordinary", ds, t);
    assert(r.complete && !r.retries && r.linked > 0 && r.elapsed > r.linked &&
           "Check both original outcomes and first-attempt timing before changing the standard");
    return r;
}

static void study(bool ds, bool report) {
    Result center = ordinary(ds, report, facing);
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
        ordinary(ds, report, t);
    }
    t = facing;
    t.throughput = .25;
    ordinary(ds, report, t);
    t.lateral = .51;
    ordinary(ds, report, t);
    t.lateral = 0;
    t.yaw = 15;
    ordinary(ds, report, t);
    t = facing;
    t.filtered = true;
    ordinary(ds, report, t);
    t.dc = 490;
    Result steady = run(report, "steady", ds, t);
    assert(steady.complete && "Initialize the filter at the settled background");
    t.dc = 0;
    for (unsigned i = 20; i <= 200; i *= 10) {
        t.khz = i;
        ordinary(ds, report, t);
    }
    for (int sign = -1; sign <= 1; sign += 2) {
        t = facing;
        t.drift = sign * .0087;
        ordinary(ds, report, t);
    }
    if (!ds) {
        t = facing;
        t.stagger = 50000;
        ordinary(ds, report, t);
    }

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
    study(false, expanded);
    study(true, expanded);
}
