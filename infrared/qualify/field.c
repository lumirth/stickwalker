#include "bytes.h"
#include "play.h"
#include "receiver.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

// Random access to the same draw even when the run is subdivided. Mix
// the high dimensions separately. A radical inverse with a large prime
// can otherwise turn all the knobs together for a hundred trials.
static double draw_unit(unsigned id, unsigned column) {
    uint32_t x = id + 0x9e3779b9u * column;
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    return x / 4294967296.;
}

// Choose the assembly and surroundings before placing either endpoint.
// The columns are physical coordinates. No knowledge of gate duration,
// chosen edge or reader thresholds enters the drawing of this sample.
Fixture draw(unsigned i, bool right, bool fringe, bool lumped, double noise_mv) {
    Fixture f = fixture();
    f.right = right;
    f.board = assembly(i);
    Board *b = &f.board;
    // At most 5 nA of diode dark current. Independently vary the sign
    // and size of pad leakage within the 50 nA PICO-1 rating. Compare the
    // charge-limited driver at half to one and a half times its estimate.
    b->background = .005 * draw_unit(i, 193);
    b->diode.supply = 3.1 + .4 * draw_unit(i, 23);
    b->threshold *= b->diode.supply / 3.3;
    pad_leakage(b, .10 * (draw_unit(i, 197) - .5));
    b->strength = .5 + draw_unit(i, 199);
    // Follow the carrier tail across a change of load. Compare the
    // zero-lag approximation with a 60–100 ns optical step response.
    if (draw_unit(i, 211) < .5)
        b->physics.tail_us = (.06 + .04 * draw_unit(i, 223)) / log(9.);
    b->physics.hysteresis = .08 + .26 * draw_unit(i, 29);
    b->diode.junction_scale = .85 + .30 * draw_unit(i, 31);
    b->physics.extra_forward_pf = 80 * draw_unit(i, 37);
    b->physics.smooth_cap = draw_unit(i, 41) < .5;
    b->physics.nonlinear_pull = draw_unit(i, 43) < .5;
    f.older = draw_unit(i, 47) < .5;
    f.compressed = draw_unit(i, 53) < .5;
    f.lumped = lumped;
    f.launch = 24000;
    f.seed ^= i * 0x9e3779b9u;
    Trial *t = &f.path;
    // Cover the facing reference, half/double distance, a lens pitch of
    // offset and the main lobe. The surrounding run crosses the beam edge.
    t->mount = trimmed;
    t->cm = 2.5 + (fringe ? 17.5 : 7.5) * draw_unit(i, 59);
    t->lateral = (fringe ? 3. : 1.02) * (draw_unit(i, 61) - .5);
    t->height = .68 * (draw_unit(i, 67) - .5);
    t->yaw = (fringe ? 50 : 20) * (draw_unit(i, 71) - .5);
    t->mount.inverted = draw_unit(i, 73) < .5 ? 2 : 0;
    t->mount.window = (fringe ? .50 : .80) + (fringe ? .5 : .20) * draw_unit(i, 79);
    t->mount.tip[0] = .86 + .33 * draw_unit(i, 83);
    t->mount.tip[1] = .86 + .33 * draw_unit(i, 89);
    t->program_us = 1000 + (unsigned)(4000 * draw_unit(i, 97));
    t->stagger = 750 + 65000 * draw_unit(i, 101);
    t->drift = .0174 * (draw_unit(i, 17) - .5);
    t->latency[0] = t->latency[1] = 0; // fitted part
    t->width_limit = (int)(3 * draw_unit(i, 103)) - 1;
    t->filtered = draw_unit(i, 107) < .5;
    t->alternate = .9 + .1 * draw_unit(i, 109);
    // A 60 cm link with a 9 µW/cm² decision takes 32.4 mW/sr. Include
    // that strong end, a reference emitter and a dim original supplying
    // only one quarter of reference current in the surrounding study.
    t->drive[0] = exp2(3 * draw_unit(i, 113));
    t->drive[1] = exp(log(9.) * draw_unit(i, 127));
    if (fringe)
        t->drive[!right] = exp2(-2 * draw_unit(i, 131));
    f.intensity = (fringe ? 2.7 : 16.) * pow(144. / (fringe ? 2.7 : 16.), draw_unit(i, 137));
    f.response = (fringe ? .1 : .35) + .55 * draw_unit(i, 139);
    f.edge_us = .02 + .28 * draw_unit(i, 149);
    f.echo = 8 * draw_unit(i, 151);

    t->dc = (double[]){0, 20, 60, 100, 230, 490}[(unsigned)(6 * draw_unit(i, 13))];
    t->lamp = (Lamp){.peak = t->dc * (draw_unit(i, 19) < .5 ? .05 : 0),
                     .phase = 6.283185307 * draw_unit(i, 163),
                     .hz = draw_unit(i, 167) < .5 ? 100 : 120};
    f.light = (Disturbance){
        .trip_mv = noise_mv, .release_fc = 60 * (draw_unit(i, 157) - .5), .seed = i ^ 0x86039227};
    return f;
}

void trips(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped) {
    play_heading();
    Service s = prices(schedule_for(cost));
    for (unsigned i = first; i < first + count; ++i) {
        Fixture f = draw(i, draw_unit(i, 173) < .5, false, lumped, noise_mv);
        // Keep one board, peer pair and console throughout the trip.
        // Poll phase, dispatch and flash service vary across pairs.
        f.period = 4000 + 1500 * draw_unit(i, 179);
        s.dispatch_us = 400 + 1400 * draw_unit(i, 181);
        s.program_us = 800 + 4200 * draw_unit(i, 191);
        itinerary(&f, i, s);
    }
}

static void heading(void) {
    puts("trial,mode,side,price,cm,x,y,yaw,window,dc,drift,version,width,filtered,original_rx,"
         "original_tx,g5,partner,original,original_extra,accepted,probes,role,invalid,wrong,tx,"
         "bytes,local,remote,original_ms,elapsed_ms,request_ms,reply_us,source_mw_sr,stick_mw_sr,response,"
         "original_request_ms,stagger,board_queries,tip,echo");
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
    printf("%u,%02x,%u,%s,%.3f,%.3f,%.3f,%.3f,%.3f,%g,%.5f,%s,%d,%d,%.2f,%.2f,%.2f,%.2f,"
           "%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.2f,%.2f,%.2f,%u,%g,%g,%g,%.2f,%.2f,%u,%.3f,%.3f\n",
           i, mode, side, cost, t.cm, t.lateral, t.height, t.yaw, t.mount.window, t.dc, t.drift,
           f.older ? "A" : "AE", t.width_limit, t.filtered, x, y, g5, partner, a.complete,
           a.retries, o.accepted, o.probes, o.role, o.invalid, o.wrong, o.tx, o.bytes, o.local,
           o.remote, a.elapsed / 1e3, o.elapsed_us / 1e3, o.request_us / 1e3, o.response_us, rx,
           f.intensity, f.response, a.linked / 1e3, t.stagger, o.calibrations, t.mount.tip[side],
           f.echo);
    fflush(stdout);
    return a.complete && !a.retries &&
           (!o.accepted || o.probes != (mode ? 1u : 2u) || o.invalid || o.wrong);
}

void field(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped,
           Study study) {
    heading();
    unsigned losses = 0, trials = 0;
    for (unsigned i = first; i < first + count; ++i) {
        if (study == DISTANCE || study == BEARING) {
            // Follow a single pair past the first miss. Keep both assemblies,
            // clocks, start order, light and initial electrical state fixed.
            unsigned job = i % 3;
            Fixture f = draw(i, job == 1, false, lumped, noise_mv);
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
        } else if (study == WEAK) {
            // Dim only the other walker's emitter. Keep even the orientation,
            // grip, start order and electrical perturbations for each comparison.
            Fixture f = draw(i, draw_unit(i, 173) < .5, false, lumped, noise_mv);
            f.path.cm = 5;
            f.path.drive[f.right] = 1.;
            f.intensity = fixture().intensity;
            f.response = fixture().response;
            for (unsigned j = 1; j <= 4; j++) {
                f.path.drive[!f.right] = 1. / (1u << j);
                losses += missed(i, cost, f, 0);
                trials++;
            }
        } else {
            unsigned job = (unsigned)(draw_unit(i, 173) * 3);
            Fixture f = draw(i, job == 1, study == FRINGE, lumped, noise_mv);
            losses += missed(i, cost, f, job == 2 ? DS_SEND : 0);
            trials++;
        }
    }
    fprintf(stderr, "%u losses against first-attempt originals in %u placements.\n", losses,
            trials);
}
