#include "node.h"
#include "world.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void walkers(Part first, Part second, double delay, bool filter, double drift) {
    Walker a, b;
    provision(&a, 1);
    provision(&b, 2);
    Endpoint *left = station(first, 0), *right = station(second, delay);
    left->walker = &a;
    right->walker = &b;
    if (filter) {
        right->ticks_per_us *= 1.0001;
        left->front = settled(490);
        left->detector = (Detector){first.high / 2, 1, true};
        right->detector = (Detector){second.high / 2, 4, true};
    }
    left->part.tx.baud *= 1 + drift;
    left->clock.baud = left->part.tx.baud;
    right->part.tx.baud *= 1 - drift;
    right->clock.baud = right->part.tx.baud;
    right->pulse_delay = filter ? 3.5 : 0;
    right->clock.phase = .21;
    simulate(left, right, 650000);
    assert(!left->front.overload && !right->front.overload);
    assert(a.done && b.done);
    assert(a.state.irResult == IR_RESULT_NONE && b.state.irResult == IR_RESULT_NONE);
    assert(a.work.irc.work.sessionToken == b.work.irc.work.sessionToken);
    assert(
        !memcmp(a.image + EEPROM_PEER_RECORDS, b.image + EEPROM_OWN_RECORDS, sizeof(PeerRecords)));
    assert(
        !memcmp(b.image + EEPROM_PEER_RECORDS, a.image + EEPROM_OWN_RECORDS, sizeof(PeerRecords)));
    check_gift(&a, true);
    check_gift(&b, true);
    free(left);
    free(right);
}

static unsigned cartridge(Part walker, Part cart, Cartridge *c) {
    Walker w;
    provision(&w, 3);
    Endpoint *left = station(walker, 0), *right = station(cart, 0);
    left->walker = &w;
    right->cart = c;
    c->game.token = 0xabcdef01;
    right->next = c->period;
    simulate(left, right, 135000);
    assert(left->sent == 121 && right->received == 121 && c->observed == 121);
    assert(!left->serial.errors && !right->serial.errors);
    assert(w.done);
    free(left);
    free(right);
    return w.state.irResult;
}

static void buffering(Part walker, Part cart) {
    Cartridge full = {.period = 4000, .pause = 150, .write_gap = 100};
    Cartridge partial = full, joined = full, spi = full;
    partial.partial = true;
    joined.write_gap = 0;
    spi.spi_byte = 8;
    unsigned result = cartridge(walker, cart, &full);
    assert((full.polls == 5 && !full.lengths[2] && !full.lengths[3] && full.lengths[4] == 112) &&
           "Poll on the independent worker clock and withhold partial packets until a pause");
    assert(result == IR_RESULT_REJECTED && full.game.state == REGISTERED &&
           full.game.steps == 0x012345);
    assert(cartridge(walker, cart, &spi) == IR_RESULT_REJECTED);
    assert(cartridge(walker, cart, &joined) == IR_RESULT_CONNECTION_ERROR);
    assert(joined.game.state == REGISTERED);
    assert(cartridge(walker, cart, &partial) == IR_RESULT_CONNECTION_ERROR);
    assert(!memcmp(full.stream, partial.stream, 121));
    assert(partial.game.errors == 3 && partial.lengths[2] == 36 && partial.lengths[3] == 46 &&
           partial.lengths[4] == 30);
}

static bool discovery(double delay, Part first, double placement, const Light *extra,
                      double until) {
    Walker a, b;
    provision(&a, 1);
    provision(&b, 2);
    Endpoint *left = station(first, 0), *right = station(hsdl, delay);
    left->walker = &a;
    right->walker = &b;
    left->interference.light = extra;
    right->pulse_delay = placement;
    simulate(left, right, until);
    if (!delay)
        assert(left->front.blanked >= 5 && right->front.blanked >= 5);
    bool answered = left->last_command == 0xfa;
    if (!delay && answered) {
        // Both units retained an incoming probe during busy-wait backoff.
        // With this seed and phase each becomes the responder.
        assert(a.work.irc.work.handshakePhase == IR_PHASE_REPLY_SENT);
        assert(b.work.irc.work.handshakePhase == IR_PHASE_REPLY_SENT);
        assert(!a.done && !b.done && left->received && right->received);
    }
    free(left);
    free(right);
    return answered;
}

// ID 22 draws zero on the first backoff. With a sufficiently fast
// watch its next probe completes before the other unit starts waiting.
static void skew(double ratio, bool finish) {
    Walker a, b;
    provision(&a, 1);
    provision(&b, 22);
    Endpoint *left = station(hsdl, 0), *right = station(hsdl, 0);
    left->walker = &a;
    right->walker = &b;
    right->ticks_per_us *= ratio;
    simulate(left, right, 800000);
    assert(a.done == finish && b.done == finish);
    if (finish) {
        assert(a.work.irc.work.timeoutRetryCount == 0 && b.work.irc.work.timeoutRetryCount == 1);
        check_gift(&a, true);
        check_gift(&b, true);
    } else {
        assert(a.work.irc.work.timeoutRetryCount > 1 && b.work.irc.work.timeoutRetryCount > 1);
    }
    free(left);
    free(right);
}

static void interference(void) {
    skew(1.0001, false);
    skew(1.001, true);
    skew(1, false);
    assert(!discovery(0, hsdl, 0, NULL, 2000));
    assert(discovery(0, hsdl, 0, NULL, 800000));
    // Only change recovery time. Then move the pulse within its slot.
    Part longer = hsdl;
    longer.recovery = koi6002a.recovery;
    assert(discovery(160, hsdl, 0, NULL, 1500));
    assert(!discovery(160, longer, 0, NULL, 1500));
    assert(!discovery(155, hsdl, 0, NULL, 1500));
    assert(discovery(155, hsdl, 3.5, NULL, 1500));
    Light noise = {0};
    // Illuminate a data one while the second unit is probing.
    illuminate(&noise, (Span){1017, 1018, 12, 12});
    assert(!discovery(1000, hsdl, 0, &noise, 1500));
    assert(discovery(1000, hsdl, 0, NULL, 1500));
}

static void substitution(Part part, bool console) {
    Walker w;
    Cartridge cart = {.game.token = 0xabcdef01, .pause = 150, .period = 4000};
    Endpoint *peer = station(part, 0), *source = station(hsdl, 0);
    if (console) {
        peer->cart = &cart;
        peer->next = cart.period;
    } else {
        provision(&w, 1);
        peer->walker = &w;
    }
    peer->path.transmission = .5;
    double need = required_intensity((Path){5, 1}, part.high, .1);
    Emitter tx = {115200, 3e6 / (16 * 115200), .4, 1.1 * need};
    // Static spectral gain for the 940 nm source. The reply uses a
    // separate path. Observe the first pulse using knowledge of its time.
    transmit(&source->output, (Path){5, .1}, tx, 1000, (uint8_t[]){0x56}, 1);
    simulate(peer, source, 5000);
    assert(peer->received == 1 && peer->sent == (console ? 8 : 9));
    assert(peer->last_command == 0xfa && peer->last_argument == (console ? 1 : 2));
    Circuit diode = {3.3, 2, 1, .055};
    Node node = {.charge = charge(diode, 3.3)};
    advance(diode, &node, &peer->output, (Load){0}, peer->tx_start + 3);
    double q = irradiance(peer->path, part.tx.intensity) * part.tx.width * .055;
    assert(fabs(charge(diode, 3.3) - node.charge - q) < 1e-8);
    advance(diode, &node, &peer->output, (Load){0}, 5000);
    assert(node.clipped);
    free(peer);
    free(source);
}

// The clock phase of the last completed byte changes the gap required
// to get past the fifth watch edge. Challenge both sides of the boundary
// without telling the foreground when to dispatch a packet.
static void spacing(void) {
    Walker w;
    unsigned min = 999, max = 0;
    for (unsigned phase = 0; phase < COUNT; phase++) {
        double latency = phase / 7.3728 / 5;
        double rise = hsdl.tx.edge * hsdl.high / 320;
        // Five polls, then eight characters through the middle of the final stop bit.
        unsigned last =
            (unsigned)ceil((20000 + 5 * latency + rise) * 7.3728) + 8 * CHAR_TIME - CHAR_TIME / 20;
        unsigned gap = 5 * COUNT - last % COUNT - CHAR_TIME;
        if (gap + 1 < min)
            min = gap + 1;
        if (gap + 1 > max)
            max = gap + 1;
        for (unsigned extra = 0; extra <= 1; extra++) {
            provision(&w, 3);
            Cartridge c = {.game.token = 0xabcdef01,
                           .period = 4000,
                           .pause = 150,
                           .processing = latency,
                           .write_gap = (gap + extra) / 7.3728};
            Endpoint *left = station(hsdl, 0), *right = station(hsdl, 0);
            left->walker = &w;
            left->clock.sample16 = false;
            right->cart = &c;
            right->next = c.period;
            simulate(left, right, 23000);
            assert(c.game.state == REGISTERED);
            if (extra)
                assert(w.done && w.state.irResult == IR_RESULT_REJECTED);
            else
                assert(!w.done && w.work.irc.work.checksumFailureCount == 1);
            free(left);
            free(right);
        }
    }
    assert(min == 262 && max == 486);
    printf("First separate writes across %u phases: %.2f to %.2f us.\n", COUNT, min / 7.3728,
           max / 7.3728);
}

// The probing walker needs to hear the first pulse of the other unit's
// FA. Vary its recovery while keeping both clocks and the light fixed.
static bool turnaround(Part part, double recovery, double start, double placement) {
    Walker a, b;
    provision(&a, 1);
    provision(&b, 2);
    Endpoint *left = station(koi6002a, 0), *right = station(part, start);
    left->walker = &a;
    right->walker = &b;
    left->pulse_delay = placement;
    right->part.recovery = recovery;
    right->detector.rxd_width = 2.2;
    simulate(left, right, 2250);
    assert(left->last_command == 0xfa);
    double gap = left->tx_start + placement - start - 1e7 / part.tx.baud;
    if (start == 1000)
        assert(fabs(gap - 133.898) < .001);
    bool ack = right->last_command == 0xf8;
    if (ack)
        assert(!right->front.blanked && right->received == 8);
    else
        assert(right->front.blanked && right->received < 8);
    free(left);
    free(right);
    return ack;
}

static void kodenshi(void) {
    // A archived in 2008, then the maximum in the 2011 A and AL sheets.
    assert(turnaround(koi6002a, koi6002a.recovery, 1000, 0));
    assert(!turnaround(koi6002a, 150, 1000, 0));
    // Move the first reply pulse across the 150 µs boundary.
    assert(!turnaround(koi6002a, 150, 986, 0));
    assert(turnaround(koi6002a, 150, 986, 3.5));
    // If recovery starts at LED extinction, credit the dark tail of
    // this probe only. Wire 0x56 ends in a zero MSB then a stop bit.
    Emitter tx = koi6002a.tx;
    double dark = 2e6 / tx.baud - tx.width - tx.edge;
    assert(!turnaround(koi6002a, 150 - dark, 1000, 0));
    assert(turnaround(koi6002a, 150 - dark, 986, 0));
    // A(E) typical and maximum. Keep wake time separate from latency.
    assert(turnaround(koi6002ae, koi6002ae.recovery, 1000, 0));
    assert(!turnaround(koi6002ae, 200, 1000, 0));
    buffering(koi6002a, koi6713bt);
    buffering(koi6002ae, koi6713bt);
    walkers(koi6002a, koi6002ae, 1000, false, 0);
    walkers(koi6002ae, koi6002a, 1000, false, 0);
}

void check_physical(void) {
    kodenshi();
    interference();
    Part parts[] = {koi6002a, hsdl};
    for (unsigned i = 0; i < 2; i++)
        for (unsigned j = 0; j < 2; j++) {
            substitution(parts[i], j != 0);
            walkers(parts[i], parts[j], 1000, false, 0);
            walkers(parts[i], parts[j], 1000, true, 0);
            walkers(parts[i], parts[j], 1000, true, .0087);
            buffering(parts[i], parts[j]);
        }
    spacing();
    puts("Optical walker trades, registration refusal and partial cartridge reads passed.");
}
