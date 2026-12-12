// Experiments at the optical boundary. See infrared/README.md for conditions.
#include "hgss.h"
#include "node.h"
#include "walker.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static const double ticks = 7.3728; // Walker time units per µs
static const Path facing = {5, 1};
static const Circuit diode = {3.3, 2, 1, .055};
static const Load floating = {0};
static const Load drive = {.bias = 3.3, .conductance = INFINITY};

typedef struct {
    Emitter tx;
    double threshold, recovery;
} Part;

// HSDL high power typical intensity. KOI amplitude uses a conditional
// IrPHY low-power reference. Recovery uses typical and maximum respectively.
static const Part hsdl = {{115200, 1.6, .4, 8}, 8.1, 70};
static const Part koi = {{115200, 1.7, .4, 3.6}, 9, 100};

static Receiver listen(Part part, double last_end) {
    return (Receiver){part.threshold, 1, 0, last_end + part.recovery, 2, 115200};
}

static double emit(Light *light, Part part, Burst burst) {
    light->count = 0;
    return transmit(light, facing, part.tx, burst.start / ticks, burst.wire, burst.size);
}

// Merge receiver events with the independent watch clock. No burst length
// or dispatch time is passed to the foreground task.
static void hear(Walker *w, Reception r, double until) {
    unsigned i = 0;
    while (!w->done) {
        u32 at = (w->now / COUNT + 1) * COUNT;
        int byte = NO_BYTE;
        if (i < r.count && ceil(r.at[i] * ticks) <= at) {
            at = (u32)ceil(r.at[i] * ticks);
            byte = r.wire[i++];
        }
        if (at > until * ticks)
            break;
        poll_walker(w, at, byte);
        if (w->tx.size) {
            assert(i == r.count && "Overlapping turns require a collision model");
            break;
        }
    }
}

static void walkers(Part first, Part second) {
    Walker a, b;
    provision(&a, 1);
    provision(&b, 2);
    begin(&a, 0);
    begin(&b, 7373);
    Light light;
    double a_end = emit(&light, first, a.tx); // Before b listens
    double b_end = emit(&light, second, b.tx);
    hear(&a, receive(&light, listen(first, a_end), 2000), 2000);
    assert(a.tx.size == 8 && a.tx.wire[0] == (0xfa ^ 0xaa));
    a_end = emit(&light, first, a.tx);
    hear(&b, receive(&light, listen(second, b_end), 3000), 3000);
    assert(b.tx.size == 8 && b.tx.wire[0] == (0xf8 ^ 0xaa));
    emit(&light, second, b.tx);
    hear(&a, receive(&light, listen(first, a_end), 4000), 4000);
    assert(a.tx.size && a.tx.wire[0] == (0x10 ^ 0xaa));
    assert(a.work.irc.work.sessionToken == b.work.irc.work.sessionToken);
}

static unsigned cartridge(Part walker, Part cart, double phase, double gap) {
    Walker w;
    provision(&w, 3);
    begin(&w, 0);
    Hgss ds = {.token = 0xabcdef01};
    Light light;
    Receiver input = listen(cart, -cart.recovery);
    const unsigned polls[] = {4000, 8000, 24000};
    for (unsigned i = 0; i < 3; i++) {
        double end = emit(&light, walker, w.tx);
        unsigned t = polls[i];
        Reception r = receive(&light, input, t);
        read_range(&ds, (uint64_t)t * 33514 / 64000, r.count, r.wire);
        assert(ds.writes == (i == 2 ? 2 : 1));
        light.count = 0;
        double sent = transmit(&light, facing, cart.tx, t + phase, ds.wire[0], 8);
        if (ds.writes == 2)
            sent = transmit(&light, facing, cart.tx, sent + gap, ds.wire[1], 8);
        input = listen(cart, sent);
        double until = i == 2 ? 130000 : t + 2000;
        hear(&w, receive(&light, listen(walker, end), until), until);
        if (!i)
            assert(w.tx.size == 8 && w.tx.wire[0] == (0xf8 ^ 0xaa));
        if (i == 1)
            assert(w.tx.size == 112 && w.tx.wire[0] == (0x22 ^ 0xaa));
    }
    assert(ds.state == REGISTERED && ds.steps == 0x012345 && w.done);
    return w.state.irResult;
}

static void close_to(double actual, double expected) {
    if (fabs(actual - expected) <= 1e-8)
        return;
    fprintf(stderr, "got %.12g, expected %.12g\n", actual, expected);
    assert(false);
}

static void serial(void) {
    const uint8_t probe = 0x56;
    Light light = {0};
    Emitter tx = hsdl.tx;
    tx.edge = 0;
    transmit(&light, facing, tx, 1, &probe, 1);
    const unsigned slots[] = {0, 1, 4, 6, 8};
    assert(light.count == 5);
    for (unsigned i = 0; i < 5; i++) {
        close_to(light.spans[i].start, 1 + slots[i] * 1e6 / 115200);
        close_to(light.spans[i].from, 320);
    }
    Receiver rx = listen(hsdl, -70);
    assert(!receive(&light, rx, 86).count);
    Reception recovered = receive(&light, rx, 88);
    assert(recovered.count == 1 && recovered.wire[0] == probe);
    close_to(recovered.at[0], 1 + 1e7 / 115200);
    light.spans[1].from = light.spans[1].to = 1;
    recovered = receive(&light, rx, 100);
    assert(recovered.count == 1 && recovered.wire[0] == 0x57);
    illuminate(&light, (Span){79, 80, 10, 10}); // Stop bit interference
    recovered = receive(&light, rx, 100);
    assert(!recovered.count && recovered.errors == 1);
    rx.residual = 9;
    assert(!receive(&light, rx, 100).edges);

    light.count = 0;
    transmit(&light, facing, hsdl.tx, 80, &probe, 1);
    assert(receive(&light, listen(hsdl, 0), 200).wire[0] == probe);
    assert(receive(&light, listen(koi, 0), 200).edges == 3);

    uint8_t all[128];
    for (int sign = -1; sign <= 1; sign += 2) {
        tx = koi.tx;
        tx.baud *= 1 + sign * .0087;
        tx.width = sign > 0 ? 1.5 : 1.9;
        rx = listen(hsdl, -70);
        rx.baud *= 1 - sign * .0087;
        rx.rxd_width = sign > 0 ? 1 : 4;
        for (unsigned base = 0; base < 256; base += sizeof(all)) {
            for (unsigned i = 0; i < sizeof(all); i++)
                all[i] = base + i;
            light.count = 0;
            transmit(&light, facing, tx, 0, all, sizeof(all));
            recovered = receive(&light, rx, 12000);
            assert(!recovered.errors && recovered.count == sizeof(all));
            assert(!memcmp(recovered.wire, all, sizeof(all)));
        }
    }
}

// A G46 stimulus, conditional on optical output while enabled. The F1
// rank code gives no conversion from gate time to absolute light.
static void stick(Light *light, double intensity, bool rail, bool gate, uint8_t wire) {
    double width = 3e6 / (16 * 115200);
    Emitter tx = {115200, width, .4, rail && gate ? intensity : 0};
    light->count = 0;
    transmit(light, facing, tx, 1000, &wire, 1);
}

static double exposure(const Light *light) {
    double sum = 0;
    for (unsigned i = 0; i < light->count; i++) {
        Span s = light->spans[i];
        sum += (s.end - s.start) * (s.from + s.to) / 2;
    }
    return sum;
}

// Diagnostic that knows the first pulse time. Check its effect on the pad,
// then carry the same charge through the rest of the message.
static void first_pulse(const Light *light, Circuit c, double start, double expected) {
    Node n = {0};
    advance(c, &n, light, drive, start);
    advance(c, &n, light, floating, start + 3);
    close_to(charge(c, c.supply) - n.charge, expected);
    advance(c, &n, light, floating, start + 700);
    assert(n.clipped && voltage(c, n) == 0);
}

// F1 Fig. 2, visual estimates at 10 nm intervals from 880 through 1040 nm.
// Fraction of the plotted energy below an imagined sharp detector cutoff.
// The real receiver need not have a sharp cutoff anywhere.
static double fraction(unsigned cutoff_nm) {
    const double spectrum[] = {0,   .08, .17, .33, .6,  .86, 1,   .9, .66,
                               .43, .26, .18, .13, .09, .06, .03, 0};
    double total = 0, kept = 0;
    for (unsigned i = 1; i < sizeof(spectrum) / sizeof(*spectrum); i++) {
        double area = (spectrum[i - 1] + spectrum[i]) * 5;
        total += area;
        if (880 + 10 * i <= cutoff_nm)
            kept += area;
    }
    return kept / total;
}

static void spectrum(void) {
    for (unsigned cutoff = 900; cutoff <= 940; cutoff += 20) {
        double response = fraction(cutoff);
        printf("F1 through %u nm: %.1f%% of plotted area, conditional thresholds %.2f / %.2f mW/sr "
               "at 5 cm.\n",
               cutoff, 100 * response, required_intensity(facing, hsdl.threshold, response),
               required_intensity(facing, koi.threshold, response));
    }
}

static void substitution(Part peer) {
    Light light;
    double need = required_intensity(facing, peer.threshold, .1);
    close_to(need, peer.threshold / 4);
    assert(isinf(required_intensity(facing, peer.threshold, 0)));
    close_to(required_intensity((Path){10, .5}, peer.threshold, .1), 8 * need);
    stick(&light, need, false, true, 0x56);
    assert(!light.count);
    stick(&light, need, true, false, 0x56);
    assert(!light.count);
    // Sweep both sides of the inferred crossing, independently for each
    // combination of part and spectral response, with unchanged emitted light.
    stick(&light, 2.1, true, true, 0x56);
    Receiver rx = listen(peer, 100);
    for (unsigned k = 0; k <= 100; k++) {
        rx.response = k * .01;
        Reception r = receive(&light, rx, 2000);
        if (84 * rx.response >= peer.threshold)
            assert(r.count == 1 && r.wire[0] == 0x56);
        else
            assert(!r.edges && !r.count);
    }
    rx.response = fraction(900);
    assert(!receive(&light, rx, 2000).edges);
    rx.response = fraction(920);
    assert(receive(&light, rx, 2000).wire[0] == 0x56);
    rx.response = .1;
    Reception r = receive(&light, rx, 2000);
    assert(r.count == (peer.threshold <= 8.4));
    // At the same intensity a second Stick sees the light regardless of
    // the two peer hypotheses. Use 940 nm typical scaled from a 5 V test.
    Circuit other = diode;
    other.sensitivity = .060;
    first_pulse(&light, other, 1000, 84 * .060 * 3e6 / (16 * 115200));
    close_to(exposure(&light) / 84 / (1e7 / 115200), .09375);
    stick(&light, 2.1, true, true, 0);
    close_to(exposure(&light) / 84 / (1e7 / 115200), .16875);

    // Separate cases for a walker and an HGSS cartridge with this part.
    // Send enough light under this hypothesis to elicit both software replies.
    Walker w;
    provision(&w, 1);
    begin(&w, 0);
    double last = emit(&light, peer, w.tx);
    stick(&light, 1.1 * need, true, true, 0x56);
    rx.ready = last + peer.recovery;
    r = receive(&light, rx, 2000);
    hear(&w, r, 2000);
    assert(w.tx.size == 8 && w.tx.wire[0] == (0xfa ^ 0xaa) && w.tx.wire[1] == (2 ^ 0xaa));
    Hgss ds = {.token = 0xabcdef01};
    rx.ready = 0;
    r = receive(&light, rx, 4000);
    read_range(&ds, 4000 * 33514 / 64000, r.count, r.wire);
    assert(ds.writes == 1 && ds.wire[0][0] == (0xfa ^ 0xaa) && ds.wire[0][1] == (1 ^ 0xaa));
    // Vary the return path independently. Half throughput keeps the first
    // pulse in reverse bias for both candidate transmitters.
    Path inbound = {5, .5};
    double q = irradiance(inbound, peer.tx.intensity) * diode.sensitivity * peer.tx.width;
    light.count = 0;
    transmit(&light, inbound, peer.tx, w.tx.start / ticks, w.tx.wire, w.tx.size);
    first_pulse(&light, diode, w.tx.start / ticks, q);
    light.count = 0;
    transmit(&light, inbound, peer.tx, 4000, ds.wire[0], 8);
    first_pulse(&light, diode, 4000, q);
}

static void spacing(Part walker, Part cart) {
    // The next byte wins a tie with the fifth watch edge. Sweep every
    // phase with the same fractional optical delay and vary the gap by
    // one walker time unit across the predicted boundary.
    unsigned earliest = COUNT * 5, latest = 0;
    for (unsigned phase = 0; phase < COUNT; phase++) {
        double delay = phase / ticks;
        double rise = cart.tx.edge * walker.threshold / irradiance(facing, cart.tx.intensity);
        unsigned last = (unsigned)ceil((24000 + delay + rise) * ticks) + 8 * CHAR_TIME;
        unsigned gap = 5 * COUNT - last % COUNT - CHAR_TIME;
        assert(cartridge(walker, cart, delay, gap / ticks) == IR_RESULT_CONNECTION_ERROR);
        assert(cartridge(walker, cart, delay, (gap + 1) / ticks) == IR_RESULT_REJECTED);
        if (gap + 1 < earliest)
            earliest = gap + 1;
        if (gap + 1 > latest)
            latest = gap + 1;
    }
    assert(earliest == 4 * COUNT + 2 - CHAR_TIME && latest == 5 * COUNT + 1 - CHAR_TIME);
}

void check_circuit(void);

void check_physical(void) {
    check_circuit();
    serial();
    spectrum();
    Part parts[] = {hsdl, koi};
    for (unsigned i = 0; i < 2; i++) {
        substitution(parts[i]);
        for (unsigned j = 0; j < 2; j++) {
            walkers(parts[i], parts[j]);
            assert(cartridge(parts[i], parts[j], 0, 0) == IR_RESULT_CONNECTION_ERROR);
            assert(cartridge(parts[i], parts[j], 0, 100) == IR_RESULT_REJECTED);
            spacing(parts[i], parts[j]);
        }
    }
    puts("Optical discovery passed. First distinct write gaps across 225 phases span 262–486 "
         "walker units.");
}
