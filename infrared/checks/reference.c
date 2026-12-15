#include "reference.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    uint8_t expected[104] = {[91] = 3, [101] = 1, [102] = 0x23, [103] = 0x45};
    memset(expected + 16, 1, 40);
    for (size_t i = 0; i < sizeof(expected); i++)
        assert((c->fifo[8 + i] ^ 0xaa) == expected[i] &&
               "Check the complete HGSS status payload, including ID, flags and step order");
    assert(c->game.steps == 0x012345);
}

Result run(bool report, const char *name, bool ds, Trial t) {
    Walker a, b;
    provision(&a, 1, t.ram ? RAM_CONTROL : WALKER_SSU);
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
        provision(&b, t.id, t.ram ? RAM_CONTROL : WALKER_SSU);
        b.packet_delay = t.work;
        right->walker = &b;
    }
    configure_endpoint(left, t, 0, 0);
    configure_endpoint(right, t, 1, 0);
    right->alternate = t.alternate;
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
    double off = a.done ? a.disconnected / left->ticks_per_us : horizon;
    if (!ds)
        off = fmax(off, b.done ? start + b.disconnected / right->ticks_per_us : horizon);
    Result out = {l && r, attempts - initial, request ? request - start : -1, done - start,
                  off - start};
    assert(!left->front.overload && !right->front.overload);
    if (t.history)
        printf("%s time %.2f request %.2f off %.2f SSU bytes %u+%u extra %u+%u pages %u+%u\n", name,
               out.elapsed, out.linked, out.disconnected, a.storage.bytes, ds ? 0 : b.storage.bytes,
               a.storage.extra, ds ? 0 : b.storage.extra, a.storage.pages,
               ds ? 0 : b.storage.pages);
    if (report) {
        printf("%s,%s,%.3f,%.3f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,%.2f,"
               "%.4f,%u,%u,%u,%u,%d,%d,%d,%d,%u,",
               ds ? "HGSS" : "trade", name, t.cm, t.lateral, t.yaw,
               irradiance(left->path, left->part.tx.intensity),
               irradiance(right->path, right->part.tx.intensity), t.latency[0], t.latency[1],
               t.multiple, t.work / GRID_PER_US, t.khz, start, out.linked, out.elapsed, t.drift,
               ds ? 0 : t.id, left->received, right->received, out.retries, l, r, a.done,
               ds ? !!isinf(right->next) : b.done, left->serial.errors + right->serial.errors);
        printf("%.3f,%u,%.4g,%.4g,%.3f,%.3f,%.1f,%d,%s,%d,%.2f\n", t.throughput,
               t.broad ? 30u : 15u, t.drive[0], t.drive[1], left->detector.decision,
               right->detector.decision, t.dc, t.filtered, t.origin == STOP_END ? "stop" : "light",
               t.width_limit, out.disconnected);
    }
    free(left);
    free(right);
    return out;
}
