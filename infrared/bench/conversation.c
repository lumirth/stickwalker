#include "pair.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void describe_fixture(void) {
    printf("Conditional substitution uses %.1f mW/sr and component lobes. "
           "See infrared/run envelope for required output.\n",
           diagnostic_mw_sr);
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
        printf("delta_us(request/off/local)=%.1f/%.1f/%.1f ", sub.linked - original.linked,
               sub.disconnected - original.disconnected, sub.elapsed - original.elapsed);
    c.passed = sub.complete && !sub.retries;
    c.n = 1;
    summary(name, c);
    return c.passed;
}
static Scene receiver(int unit, bool nonlinear) {
    Scene a = {.period = 249,
               .contrast = 2,
               .motion = 60,
               .split = true,
               .tune = true,
               .assist = UP_TWO_TICKS,
               .adapt = true,
               .step = nonlinear ? .001 : 0};
    a.unit = unit;
    return a;
}

void conversations(bool nonlinear) {
    describe_fixture();
    Scene a = receiver(0, nonlinear), b = receiver(1, nonlinear);
    b.background = .3;
    Comparison c = {.scene = {a, b},
                    .stick_mw_sr = diagnostic_mw_sr,
                    .response = 1,
                    .service = 10,
                    .mask = 1,
                    .verbose = nonlinear};
    puts("trial first bytes wrong unmatched withheld uncertain rescued invalid borrow searches "
         "triple flexible sealed weak flashes peak needed single multiple");
    if (!nonlinear) {
        for (int i = 0; i < 4; i++) {
            Comparison ordinary = c;
            ordinary.mask = i == 3 ? 1 : i + 1;
            study(i == 3, false, &ordinary);
            // The turned right emitter is below the direct link budget.
            // Keep positive coverage of every substitution, including unlike Sticks.
            assert(ordinary.received && ordinary.passed + (i == 1) == ordinary.n &&
                   "Check direction, effective intensity and first attempts on the ordinary grid");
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
    assert(paired("weak walker", false, dim, c) &&
           "Check the entire trade at the direct original threshold");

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
    assert(two && one == !nonlinear && "Compare both quiet phases under each circuit");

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
        paired("recenter shallow", false, hot, sun);
        Comparison dip = sun;
        dip.scene[0].valley = true;
        paired("valley varying", false, hot, dip);
        dip.scene[0].ripple = 0;
        assert(paired("valley steady", false, hot, dip) &&
               "Check quiet ordering over a full bright trade");
        // Near balance, keep the peer and the reader fixed. Can the
        // placement learned from the quiet bank carry through a trade?
        dip.scene[0].pull_up_kohm = 43;
        dip.scene[0].mv = -8;
        paired("near balance", false, hot, dip);
        dip.scene[0].assist = UP_WORD;
        paired("word placement", false, hot, dip);
        dip = shift;
        dip.scene[0].valley = true;
        assert(paired("valley alternating", false, dim, dip) &&
               "Compare like phases when the threshold alternates");

        sun.scene[0].binary = 4;
        paired("recenter fourth", false, hot, sun);

        sun.scene[0].binary = 0;
        sun.scene[0].bank = WIDE_BANK;
        sun.scene[0].contrast = 3;
        paired("bright varying", false, hot, sun);
        sun.scene[0].contrast = 2;
        paired("bright shallow", false, hot, sun);
        sun.scene[0].binary = 4;
        paired("fourth read", false, hot, sun);

        sun.scene[0].binary = 3;
        paired("third read", false, hot, sun);
        paired("HGSS", true, facing, c);
        Trial warm = facing;
        warm.filtered = true;
        warm.dc = 490;
        paired("background", false, warm, c);
        c.scene[0] = a;
        c.scene[0].unit = 2;
        c.scene[0].reset_conductance = 250;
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
    assert(adjusted && !fixed && "Recheck quiet placement after the background changes during TX");
}

// Solve for the product of axial intensity and peer spectral gain.
// Vary the product directly, keeping the same inbound light.
static void bracket(Trial t, const char *name, bool ds, unsigned side) {
    unsigned mask = 1u << side;
    assert(!ds || !side);
    Result base = run(false, name, ds, t);
    Path outgoing = optical_path(t, side, mask);
    double needed = required_intensity(outgoing, ds ? koi6713bt.high : koi6002ae.high, 1);
    double incoming = irradiance(optical_path(t, 1 - side, mask),
                                 ds ? koi6713bt.tx.intensity : koi6002ae.tx.intensity);
    printf("%s %s %.4f %.4f %d", name,
           ds     ? "HGSS"
           : side ? "right"
                  : "left",
           incoming, needed, base.complete && !base.retries);
    for (int sign = -1; sign <= 1; sign += 2) {
        Comparison c = {
            .stick_mw_sr = needed * (1 + sign * .01), .mask = mask, .response = 1, .service = 10};
        c.scene[side] = receiver(side, false);
        Result r = trial(false, name, ds, t, &c);
        assert(!c.wrong && !c.phantom && "Check G5 publications against the independent sender");
        if (!t.filtered) {
            assert(base.complete && !base.retries &&
                   "Confirm original first attempts before interpreting the direct comparison");
            if (sign < 0)
                assert(!r.complete && "The direct peer must miss light below its decision level");
            else
                assert(r.complete && !r.retries &&
                       "Check both directions and the phase before revising the direct bracket");
        }
        printf(" %d/%u/%u", r.complete, r.retries, c.received);
    }
    putchar('\n');
    fflush(stdout);
}

// Hold the light, peer and TX budget fixed while changing only
// the circuit calculation and the sampler cadence.
static void background_control(Trial t, bool nonlinear, int g) {
    double needed = required_intensity(optical_path(t, 0, 1), koi6002ae.high, 1);
    Comparison c = {
        .stick_mw_sr = needed * 1.01, .mask = 1, .response = 1, .service = 10, .verbose = true};
    c.scene[0] = receiver(0, nonlinear);
    c.scene[0].period = g;
    printf("A on left, %s, %d cycles, %g background\n", nonlinear ? "curve" : "linear", g, t.dc);
    paired("weak and bright", false, t, c);
    Scene isolated = c.scene[0];
    isolated.background = t.dc * .055;
    probe_phases(isolated, optical_path(t, 1, 1));
}

void envelope(void) {
    check_ports();
    puts("path peer G5_uW_cm2 effective_mW_sr_for_9 original_first "
         "99pct(done/probes_added/bytes) 101pct(done/probes_added/bytes)");
    for (unsigned i = 0; i < 3; i++) {
        bool ds = i == 2;
        unsigned side = i == 1;
        Trial t = facing;
        t.port_floor = true;
        bracket(t, "port-5", ds, side);
        t.yaw = 15;
        bracket(t, "port-5-yaw", ds, side);
        t.cm = 20;
        bracket(t, "port-20-yaw", ds, side);
        t.filtered = true;
        t.dc = 490;
        bracket(t, "filtered-20-yaw-490", ds, side);
        t = facing;
        t.yaw = 15;
        t.throughput = .25;
        bracket(t, "quarter-5-yaw", ds, side);
    }
    Trial t = facing;
    t.port_floor = true;
    t.filtered = true;
    t.cm = 20;
    t.yaw = 15;
    background_control(t, false, 249);
    t.dc = 490;
    for (int g = 243; g <= 255; g += 6) {
        background_control(t, false, g);
        background_control(t, true, g);
    }
}
