#include "players.h"
#include "play.h"
#include "sight.h"
#include "draw.h"
#include "receiver.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

// Choose the assembly and surroundings before placing either endpoint.
// The columns are physical coordinates. No knowledge of gate duration,
// chosen edge or reader thresholds enters the drawing of this sample.
Fixture draw(unsigned i, bool right, bool fringe, Conditions scene) {
    Fixture f = fixture();
    f.right = right;
    f.board = assembly(i);
    Board *b = &f.board;
    // At most 5 nA of diode dark current. Independently vary the sign
    // and size of pad leakage within the 50 nA PICO-1 rating. Compare the
    // charge-limited driver at half to one and a half times its estimate.
    b->background = .005 * draw_unit(i, DRAW_DARK);
    b->diode.supply = 3.1 + .4 * draw_unit(i, DRAW_SUPPLY);
    b->threshold *= b->diode.supply / 3.3;
    pad_leakage(b, .10 * (draw_unit(i, DRAW_LEAK) - .5));
    b->strength = .5 + draw_unit(i, DRAW_STRENGTH);
    // Follow the carrier tail across a change of load. Compare the
    // zero-lag approximation with a 60–100 ns optical step response.
    if (draw_unit(i, DRAW_TAIL) < .5)
        b->physics.tail_us = (.06 + .04 * draw_unit(i, DRAW_SETTLING)) / log(9.);
    b->physics.hysteresis = .08 + .26 * draw_unit(i, DRAW_HYSTERESIS);
    b->diode.junction_scale = .85 + .30 * draw_unit(i, DRAW_CAP_SCALE);
    b->physics.extra_forward_pf = 80 * draw_unit(i, DRAW_FORWARD_PF);
    b->physics.smooth_cap = draw_unit(i, DRAW_CAP_SHAPE) < .5;
    b->physics.nonlinear_pull = draw_unit(i, DRAW_PULL_SHAPE) < .5;
    f.older = draw_unit(i, DRAW_PART) < .5;
    f.compressed = draw_unit(i, DRAW_PACKING) < .5;
    f.lumped = scene.lumped;
    f.launch = 24000;
    // The library times even a zero wait and checks the busy bit.
    // Vary the software alongside the radio clocks on each DS.
    f.byte_work = 2 + 6 * draw_unit(i, DRAW_SPI);
    f.seed ^= i * 0x9e3779b9u;
    f.path = draw_position(i, fringe);
    Trial *t = &f.path;
    if (scene.tip_mm)
        t->mount.tip[0] = t->mount.tip[1] = scene.tip_mm / 10;
    t->program_us = 1000 + (unsigned)(4000 * draw_unit(i, DRAW_EEPROM));
    if (scene.moving)
        t->turn = (Turn){f.launch + 1000 * scene.turn_ms, draw_unit(i, DRAW_TURN) < .5 ? 65 : -65};
    if (scene.scheduled) {
        f.console_delay = 1000 * scene.stagger_ms;
        t->stagger = right ? -f.console_delay : f.console_delay;
        f.launch += fmax(0, -t->stagger);
    } else {
        t->stagger = 750 + 65000 * draw_unit(i, DRAW_START);
    }
    t->drift = .0174 * (draw_unit(i, DRAW_SERIAL) - .5);
    t->latency[0] = t->latency[1] = 0; // fitted part
    t->width_limit = (int)(3 * draw_unit(i, DRAW_WIDTH)) - 1;
    t->filtered = draw_unit(i, DRAW_FILTER) < .5;
    t->alternate = .9 + .1 * draw_unit(i, DRAW_ALTERNATE);
    // A 60 cm link with a 9 µW/cm² decision takes 32.4 mW/sr. Include
    // that strong end, a reference emitter and a dim original supplying
    // only one quarter of reference current in the surrounding study.
    t->drive[0] = exp2(3 * draw_unit(i, DRAW_LEFT_POWER));
    t->drive[1] = exp(log(9.) * draw_unit(i, DRAW_RIGHT_POWER));
    if (fringe)
        t->drive[!right] = exp2(-2 * draw_unit(i, DRAW_DIM));
    f.intensity = (fringe ? 2.7 : 16.) * pow(144. / (fringe ? 2.7 : 16.), draw_unit(i, DRAW_INTENSITY));
    f.response = (fringe ? .1 : .35) + .55 * draw_unit(i, DRAW_RESPONSE);
    f.edge_us = .02 + .28 * draw_unit(i, DRAW_EDGE);
    f.echo = 8 * draw_unit(i, DRAW_ECHO);

    t->dc = (double[]){0, 20, 60, 100, 230, 490}[(unsigned)(6 * draw_unit(i, DRAW_BASE))];
    t->lamp = (Lamp){.peak = t->dc * (draw_unit(i, DRAW_RIPPLE) < .5 ? .05 : 0),
                     .phase = 6.283185307 * draw_unit(i, DRAW_PHASE),
                     .hz = draw_unit(i, DRAW_HZ) < .5 ? 100 : 120};
    f.light = (Disturbance){
        .trip_mv = scene.noise_mv, .release_fc = 60 * (draw_unit(i, DRAW_RELEASE) - .5), .seed = i ^ 0x86039227};
    if (scene.edge_fc || scene.step_mv) {
        // A separate oscillator on each board. Vary from short bursts to
        // sustained loads. Both polarities of charge and trip independently.
        double period = 125 * exp2(5 * draw_unit(i, DRAW_PERIOD));
        f.light.coupling = (Coupling){
            .first_us = period * draw_unit(i, DRAW_FIRST),
            .period_us = period,
            .width_us = .25 * pow(2 * period, draw_unit(i, DRAW_HIGH)),
            .edge_fc = draw_unit(i, DRAW_CHARGE) < .5 ? scene.edge_fc : -scene.edge_fc,
            .level_mv = draw_unit(i, DRAW_LEVEL) < .5 ? scene.step_mv : -scene.step_mv,
        };
    }
    return f;
}

static void shadow(Trial *t, unsigned i) {
    // The 1,000 lux cones in illumination.md. Move the
    // central shadow in and out over 0.2 to 1 s without
    // changing aim. Use the shared radiation in µW/cm²,
    // converting to current on each diode separately.
    bool daylight = draw_unit(i, DRAW_BASE) < .5;
    double open = (daylight ? 4.53 : 23.15) / .060;
    double shaded = (daylight ? 1.95 : 9.96) / .060;
    t->dc = (open + shaded) / 2;
    t->lamp.peak = (open - shaded) / 2;
    t->lamp.hz = .5 + 2 * draw_unit(i, DRAW_HZ);
}

void trips(unsigned first, unsigned count, const char *cost, Conditions scene) {
    play_heading();
    Service s = prices(schedule_for(cost));
    for (unsigned i = first; i < first + count; ++i) {
        Fixture f = draw(i, draw_unit(i, DRAW_ROLE) < .5, false, scene);
        // Keep one board, peer pair and console throughout the trip.
        // Poll phase, dispatch and flash service vary across pairs.
        if (draw_unit(i, DRAW_MOTION) < .5)
            shadow(&f.path, i);
        f.period += 1500 * draw_unit(i, DRAW_POLL);
        s.dispatch_us = 400 + 1400 * draw_unit(i, DRAW_DISPATCH);
        s.program_us = 800 + 4200 * draw_unit(i, DRAW_PROGRAM);
        itinerary(&f, s, "trip", i);
    }
}

// Each placement in match asks a paired walker to refuse a second
// registration. Give one assembled Stick the whole 368-page transfer
// and the rest of the walk at each of the same cartridge placements.
void cards(unsigned id, const char *cost, Conditions scene) {
    play_heading();
    Fixture f = fixture();
    Fixture unit = draw(id, false, false, scene);
    f.board = unit.board;
    f.lumped = unit.lumped;
    f.light = unit.light;
    f.seed = unit.seed;
    f.compressed = true;
    f.launch = unit.launch;
    for (unsigned i = 0; i < DS_POINTS; ++i) {
        f.path = placement(i);
        f.path.mount = trimmed;
        f.path.program_us = 5000;
        itinerary(&f, prices(schedule_for(cost)), "card", i);
    }
}

static Fixture at_five_cm(unsigned i, bool right, Conditions scene) {
    Fixture f = draw(i, right, false, scene);
    f.path.cm = 5;
    f.path.drive[right] = 1;
    f.intensity = fixture().intensity;
    f.response = fixture().response;
    return f;
}

static Score meet(Fixture f, Timing timing) {
    uint8_t before[65536], after[65536];
    start_walk(before, f.seed, 33);
    return play(&f, prices(timing), 0, false, before, after);
}

void check_meetings(void) {
    // The Stick joins while the walker is waiting to transmit again. The
    // walker probes, then answers the one that arrived during that wait.
    Fixture late = at_five_cm(52811298, true, (Conditions){.noise_mv = 2});
    late.path.stagger = 810000;
    late.path.lateral = late.path.height = late.path.yaw = 0;
    late.path.drive[0] = 1;
    Score o = meet(late, GRID);
    assert(o.accepted && o.tx == 27 && !o.invalid && !o.wrong &&
           "Recognize the complete walker reply beside its probe on the first shared turn");

    // A short A pulse supplies 22.2 µW/cm² against a 20 µW/cm²
    // background. Follow its changing phase through every reply.
    Fixture dim = at_five_cm(90611610, true, (Conditions){.noise_mv = 2});
    dim.path.drive[0] = .25;
    o = meet(dim, HEAVY);
    assert(o.accepted && o.probes == 2 && o.tx == 27 && !o.invalid && !o.wrong &&
           "Leave room for lamp ripple on the return edge before meeting a dim walker");

    // A half-power walker and a low-response diode. On a slow pull
    // the last few steps can drain enough signal to lose whole bits.
    Fixture faint = at_five_cm(2100450, false, (Conditions){.noise_mv = 2});
    faint.path.drive[1] = .5;
    o = meet(faint, BUSY);
    assert(o.accepted && o.probes == 2 && o.tx == 27 && !o.invalid && !o.wrong &&
           "Move more discharge ahead of the float to keep weak flashes on a slow pull");

    // At the last available float step the input may still be high.
    // Follow the return crossing while a hand dims the room mid-turn.
    Fixture moving = draw(82375259, true, false, (Conditions){.noise_mv = 2});
    shadow(&moving.path, 82375259);
    o = meet(moving, HEAVY);
    assert(o.accepted && o.probes == 2 && o.tx == 27 && !o.invalid && !o.wrong &&
           "Observe a low before adding margin for the return crossing in a moving shadow");
}

static void heading(void) {
    puts("trial,mode,side,price,cm,x,y,yaw,window,dc,drift,version,width,filtered,original_rx,"
         "original_tx,g5,partner,original,original_extra,accepted,probes,role,invalid,wrong,tx,"
         "bytes,local,remote,original_ms,elapsed_ms,request_ms,reply_us,source_mw_sr,stick_mw_sr,response,"
         "original_request_ms,stagger,board_queries,tip,echo,pitch,roll,ripple,hz,phase,"
         "first_us,period_us,width_us,edge_fc,step_mv");
}

static bool missed(unsigned i, const char *cost, Fixture f, unsigned mode) {
    Service s = prices(schedule_for(cost));
    unsigned side = f.right, peer = side ^ 1;
    uint8_t before[65536], after[65536];
    start_walk(before, f.seed, 33);
    bool refusal = mode != 0;
    Result a = originals(&f, mode, refusal, before, NULL);
    Score o = play(&f, s, mode, refusal, before, after);
    Trial t = f.path;
    double rx = 3.6 * t.drive[peer], tx = 3.6 * t.drive[side];
    double x = irradiance(optical_path(t, peer, 0), rx);
    double y = irradiance(optical_path(t, side, 0), tx);
    double g5 = irradiance(optical_path(t, peer, 1u << side), rx);
    double partner = irradiance(optical_path(t, side, 1u << side), f.intensity * f.response);
    Coupling c = f.light.coupling;
    printf("%u,%02x,%u,%s,%.3f,%.3f,%.3f,%.3f,%.3f,%g,%.5f,%s,%d,%d,%.2f,%.2f,%.2f,%.2f,"
           "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.2f,%.2f,%.2f,%u,%g,%g,%g,%.2f,%.2f,%u,%.3f,%.3f,%.3f,%.3f,%g,%g,%g,"
           "%.6f,%.6f,%.6f,%g,%g\n",
           i, mode, side, cost, t.cm, t.lateral, t.height, t.yaw, t.mount.window, t.dc, t.drift,
           f.older ? "A" : "AE", t.width_limit, t.filtered, x, y, g5, partner, a.complete,
           a.retries, o.accepted, o.probes, o.role, o.invalid, o.wrong, o.tx, o.bytes, o.local,
           o.remote, a.elapsed / 1e3, o.elapsed_us / 1e3, o.request_us / 1e3, o.response_us, rx,
           f.intensity, f.response, a.linked / 1e3, t.stagger, o.calibrations, t.mount.tip[side],
           f.echo, t.pitch, t.roll, t.lamp.peak, t.lamp.hz, t.lamp.phase,
           c.first_us, c.period_us, c.width_us, c.edge_fc, c.level_mv);
    fflush(stdout);
    if (t.turn.degrees || f.console_delay || !t.stagger)
        return a.complete && !o.accepted;
    return a.complete && !a.retries &&
           (!o.accepted || o.probes != (mode ? 1u : 2u) || o.invalid || o.wrong);
}

// Repeat a visit on the same hardware. Each group of four rows shares
// a start, noise sequence and lamp phase. Compare stronger light, a
// closer grip and a steady lamp separately against the quarter-power visit.
static void revisit(unsigned i, const char *cost, Fixture base) {
    for (unsigned n = 0; n < 20; ++n) {
        Fixture f = base;
        if (n) {
            f.path.stagger = 750 + 65000 * fmod(n * .61803398875, 1.);
            f.path.lamp.phase += n * 2.39996323;
            f.light.seed ^= n * 0x9e3779b9u;
        }
        f.path.drive[!f.right] = .5;
        printf("%u,half,", n);
        missed(i, cost, f, 0);
        f.path.drive[!f.right] = .25;
        printf("%u,quarter,", n);
        missed(i, cost, f, 0);
        Fixture closer = f;
        closer.path.cm = 4;
        printf("%u,closer,", n);
        missed(i, cost, closer, 0);
        f.path.lamp.peak = 0;
        printf("%u,steady,", n);
        missed(i, cost, f, 0);
    }
}

void field(unsigned first, unsigned count, const char *cost, Conditions scene,
           Study study) {
    if (study == REVISIT) {
        printf("repeat,condition,");
        heading();
        for (unsigned i = first; i < first + count; ++i)
            revisit(i, cost, at_five_cm(i, draw_unit(i, DRAW_ROLE) < .5, scene));
        return;
    }
    heading();
    unsigned losses = 0, trials = 0;
    for (unsigned i = first; i < first + count; ++i) {
        if (study == DISTANCE || study == BEARING) {
            // Follow a single pair past the first miss. Keep both assemblies,
            // clocks, start order, light and initial electrical state fixed.
            unsigned job = field_job(i);
            Fixture f = draw(i, job == 1, false, scene);
            Trial *t = &f.path;
            t->cm = 5;
            t->yaw = t->height = t->lateral = 0;
            t->drive[0] = t->drive[1] = 1;
            t->mount.window = .90;
            f.intensity = fixture().intensity;
            f.response = fixture().response;
            unsigned n = study == DISTANCE ? 19 : 25;
            for (unsigned j = 0; j < n; ++j) {
                if (study == DISTANCE)
                    t->cm = j < 17 ? 2.5 + 1.25 * j : 25 + (j - 17) * 5;
                else
                    t->yaw = -30 + 2.5 * j;
                losses += missed(i, cost, f, job == 2 ? DS_SEND : 0);
                trials++;
            }
        } else if (study == WEAK || study == GLARE) {
            // Dim only the other walker's emitter. Keep even the orientation,
            // grip, start order and electrical perturbations for each comparison.
            Fixture f = at_five_cm(i, draw_unit(i, DRAW_ROLE) < .5, scene);
            // Isolate the combined cost of a quarter-power walker
            // and a bright flickering lamp at the reference distance.
            if (study == GLARE) {
                f.path.dc = 490;
                f.path.lamp.peak = .05 * f.path.dc;
                f.path.drive[!f.right] = .25;
                losses += missed(i, cost, f, 0);
                trials++;
                continue;
            }
            for (unsigned j = 1; j <= 4; j++) {
                f.path.drive[!f.right] = 1. / (1u << j);
                losses += missed(i, cost, f, 0);
                trials++;
            }
        } else {
            unsigned job = field_job(i);
            Fixture f = draw(i, job == 1, study == FRINGE, scene);
            if (study == DOME)
                f.path.mount.sight = DIODES;
            if (study == TILT)
                tilt(&f.path, i);
            if (study == SHADE)
                shadow(&f.path, i);
            losses += missed(i, cost, f, job == 2 ? DS_SEND : 0);
            trials++;
        }
    }
    fprintf(stderr, "%u losses against %s originals in %u placements.\n", losses,
            scene.scheduled || scene.moving ? "searching" : "first-attempt", trials);
}
