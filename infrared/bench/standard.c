#include "pair.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Comparisons use the same two peers and vary only the named conditions.
// Keep the common-use rows in the fast suite as well as the CSV.
static Result ordinary(bool ds, bool report, Trial t, Comparison *c) {
    Result r = run(report, "ordinary", ds, t);
    assert(r.complete && !r.retries && r.linked > 0 && r.elapsed > r.linked &&
           "Check both original outcomes and first-attempt timing before changing the standard");
    if (c) {
        Result v = trial(false, "substitute", ds, t, c);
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

void study(bool ds, bool report, Comparison *c) {
    Result center = ordinary(ds, report, facing, c);
    // A change of an entire watch tick warrants rechecking the reference.
    const double tick = COUNT / GRID_PER_US;
    assert(fabs(center.linked - (ds ? 8000 : 3865.18)) < tick &&
           fabs(center.elapsed - (ds ? 24841.31 : 462650.85)) < tick &&
           "Re-derive the reference timing in infrared/standard.md");
    Trial t = facing;
    if (!c) {
        t.program_us = 5000;
        Result busy = run(report, "program-5ms", ds, t);
        t.program_us = 0;
        t.ram = true;
        Result fast = run(report, "ram", ds, t);
        t.ram = false;
        assert(fast.complete && busy.complete && !busy.retries &&
               fabs(fast.elapsed - (ds ? 20812.99 : 291205.81)) < tick &&
               fabs(center.disconnected - (ds ? 24841.31 : 356574.46)) < tick &&
               fabs(busy.disconnected - (ds ? 44830.32 : 369574.95)) < tick &&
               fabs(busy.elapsed - (ds ? 44830.32 : 772951.69)) < tick &&
               "Compare zero bus cost, SSU transfers alone and overlapping page programming");
    }
    for (unsigned i = 1; i < (ds ? DS_POINTS : MEETING_POINTS); ++i)
        ordinary(ds, report, placement(i), c);
    t = placement(7);
    t.dc = 490;
    Result steady = run(report, "steady", ds, t);
    assert(steady.complete && "Initialize the filter at the settled background");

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
            t.sensitivity[0] = t.sensitivity[1] = 1 + sign * 3 * noise_rms(t.dc) / FILTER_DECISION;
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

// Chosen to straddle HSDL and KOI at 5 cm with 10% spectral response.
// Keep the physical intensity of the fitted F1 out of this experiment.
const double diagnostic_mw_sr = 2.1;

static void check_mount(void) {
    Trial t = facing;
    t.mount = trimmed;
    Path a = optical_path(t, 0, 0);
    assert(a.distance == 5 && fabs(a.transmission - .81) < 1e-10 &&
           "Two upright originals line up TX to RX with one window apiece");
    t.roll = 180;
    assert(fabs(optical_path(t, 0, 0).distance - hypot(5, .51)) < 1e-10 &&
           "Rolling one original interchanges the lens positions");
    t.roll = 0;
    t.mount.sight = DIODES;
    Path out = optical_path(t, 0, 1), in = optical_path(t, 1, 1);
    assert(fabs(out.distance - hypot(6, hypot(.009, .34))) < 1e-10 &&
           fabs(in.distance - hypot(5.44, .255)) < 1e-10 &&
           "Use the emitter face and photodiode die in their own planes");
    t.mount.sight = CASES;
    Path body = optical_path(t, 0, 3);
    assert(fabs(body.distance - hypot(6.44, hypot(1.514, .34))) < 1e-10 &&
           "On facing Sticks with screens up the two offsets add");
    t.mount.sight = DIODES;
    Path tip = optical_path(t, 1, 3);
    assert(tip.transmission > 4 * body.transmission && tip.transmission > .8 &&
           "Recheck the benefit of lining up the diode tips");
    t.lateral = -1.2;
    t.height = -1.5;
    Path shadow = optical_path(t, 0, 1);
    t.mount.clear = true;
    assert(shadow.transmission < optical_path(t, 0, 1).transmission * .1 &&
           "Check the nearby barrel when aiming diagonally across G5");

    // At a quarter turn, the offsets of the two original lenses are
    // perpendicular to each other, each half a lens pitch long.
    t = facing;
    t.mount = trimmed;
    t.roll = 90;
    Path quarter = optical_path(t, 0, 0);
    assert(fabs(quarter.distance - sqrt(25 + 2 * .255 * .255)) < 1e-10 &&
           "Rotate each aperture about the same point as its case");
    t = facing;
    t.yaw = 10;
    Path horizontal = optical_path(t, 1, 1);
    t.yaw = 0;
    t.pitch = 10;
    Path vertical = optical_path(t, 1, 1);
    assert(fabs(horizontal.transmission - vertical.transmission) < 1e-10 &&
           "Keep the same cone angle for yaw and pitch about aligned ports");

    t = facing;
    t.turn = (Turn){70000, 65};
    // Rotation changes the emitting cone in one direction and the
    // receiving cone in the other. The two ports see one hand.
    for (unsigned side = 0; side < 2; ++side) {
        assert(path_at(t, side, 3, 50000).transmission < .001);
        assert(path_at(t, side, 3, 220000).transmission < .3);
        assert(path_at(t, side, 3, 370000).transmission > .9);
        assert(path_at(t, side, 3, 520000).transmission == 1 &&
               "Settle both rays on the final placement in shared wall time");
    }
    assert(path_at(t, 1, 3, 220000).transmission < path_at(t, 0, 3, 220000).transmission &&
           "The turning emitter has a narrower cone than the turning receiver");

    // Hold the positioning error fixed. On this close diagonal the
    // diode can hear a walker while hiding the return LED from it.
    t = facing;
    t.cm = 2.824;
    t.lateral = .387;
    t.height = -.264;
    t.yaw = 9.781;
    t.roll = 180;
    t.mount = trimmed;
    t.mount.window = .845;
    t.mount.tip[1] = 1.062;
    Path guided = optical_path(t, 1, 2);
    t.mount.sight = DIODES;
    Path obstructed = optical_path(t, 1, 2);
    t.mount.clear = true;
    Path direct = optical_path(t, 1, 2);
    assert(irradiance(obstructed, 19) < 3 && irradiance(direct, 19) > 17 &&
           irradiance(guided, 19) > 40 &&
           "Check the dome shadow and aim between the two lenses on the return path");
}

// Evaluate each direction without a decoder or a choice of LED power.
// Unit output columns scale linearly with the axial intensity in mW/sr.
void aiming(void) {
    check_mount();
    puts("alignment,inverted,cm,offset_mm,yaw,left_uW_per_mW_sr,right_uW_per_mW_sr,"
         "left_clear,right_clear");
    const char *labels[] = {"", "-gap", "-body"};
    const char *names[] = {"originals", "left", "right", "both"};
    for (unsigned sticks = 0; sticks < 4; ++sticks)
        for (int aim = 0; aim <= 2 * (sticks != 0); ++aim)
            for (unsigned rotate = 0; rotate < 2; ++rotate)
                for (unsigned k = 0; k < 7; ++k)
                    for (int i = -30; i <= 30; ++i) {
                        Trial t = facing;
                        t.mount = trimmed;
                        t.roll = 180 * rotate;
                        t.mount.sight = (int[]){DIODES, GAP, CASES}[aim];
                        t.cm = (double[]){1, 2.5, 5, 7.5, 10, 15, 20}[k];
                        for (unsigned j = 0; j < 2; ++j) {
                            if (j && i == 0)
                                continue;
                            t.lateral = j ? 0 : i * .05;
                            t.yaw = j ? i : 0;
                            printf("%s%s,%u,%g,%g,%g", names[sticks], labels[aim], rotate,
                                   t.cm, t.lateral * 10, t.yaw);
                            for (unsigned clear = 0; clear < 2; ++clear) {
                                t.mount.clear = clear;
                                for (unsigned side = 0; side < 2; ++side)
                                    printf(",%.5g", irradiance(optical_path(t, side, sticks), 1));
                            }
                            putchar('\n');
                        }
                    }
}

void check_ports(void) {
    check_mount();
    Trial t = facing;
    t.port_floor = true;
    double a = acos(-1.) / 12;
    t.cm = 20 * cos(a);
    t.lateral = 20 * sin(a);
    for (unsigned i = 0; i < 2; i++) {
        Path p = optical_path(t, i, 0);
        assert(fabs(irradiance(p, koi6002ae.tx.intensity) - 9) < 1e-10 &&
               "At 15 degrees use the finished-port intensity and sensitivity once");
        assert(fabs(required_intensity(p, koi6713bt.high, 1) - 3.6) < 1e-10);
    }
    t.port_floor = false;
    assert(fabs(irradiance(optical_path(t, 0, 0), 3.6) - 2.25) < 1e-10 &&
           "Keep two independent half-power lobes in the weak component experiment");
    t = facing;
    t.throughput = .90 * .90;
    t.cm = 18;
    assert(fabs(irradiance(optical_path(t, 0, 0), 3.6) - 9) < 1e-10 &&
           "Apply the example 875 nm window transmission once per component");
    t = facing;
    t.port_floor = true;
    t.yaw = 15;
    assert(fabs(required_intensity(optical_path(t, 1, 2), 9, 1) - 1.0812) < .0001 &&
           "Retain the Stick beam when replacing the turned endpoint");
    // Everlight F1 figure 4, independent of the smooth lobe.
    // At 15 degrees bracket the F1 between 15% and 32% of axial intensity.
    for (int i = 0; i < 2; i++) {
        double gain = i ? .32 : .15;
        double budget = required_intensity((Path){5, gain}, 9, 1);
        assert(budget > .225 && budget / .25 > diagnostic_mw_sr &&
               "Recheck the direction of the quarter-path loss against the F1 plot");
    }
    t.cm = 20;
    for (int ds = 0; ds < 2; ds++) {
        t.filtered = false;
        t.dc = 0;
        Result edge = run(false, "port", ds, t);
        assert(edge.complete && !edge.retries &&
               "Check 9 uW/cm2 at both finished ports before comparing substitutions");
        t.filtered = true;
        t.dc = 490;
        Result bright = run(false, "port", ds, t);
        assert(bright.complete && !bright.retries &&
               "Check minimum signal together with the settled facing background");
    }
}

void standard(bool expanded) {
    check_ports();
    if (expanded)
        puts("pair,trial,cm,offset_cm,yaw_deg,left_tx_uW_cm2,right_tx_uW_cm2,left_recovery_us,"
             "right_recovery_us,"
             "initial_multiple,work_us,kHz,stagger_us,request_us,elapsed_us,drift,id,"
             "left_bytes,right_bytes,reprobes,left_ok,right_ok,left_done,right_done,serial_errors,"
             "throughput,tx_half_deg,left_drive,right_drive,left_threshold_uW_cm2,"
             "right_threshold_uW_cm2,dc_uW_cm2,filtered,origin,width_limit,disconnected_us");
    study(false, expanded, NULL);
    study(true, expanded, NULL);
}
