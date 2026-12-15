// Instantiate the released game behind the physical bench. Only pin() and
// light() convey information between the guest and the environment. The
// score is write-only while the participant is running.
#include "../../main/infrared/transmit.h"
#include "players.h"
#include "visit.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Host host;
    Sampler sampler;
    Receiver rx;
    Port *port;
    Visitor *other;
    bool listening;
    Service cost;
    unsigned phase;
    uint64_t origin, earliest, ready;
    unsigned erased;
    double cycles_per_us;
    uint64_t first;
    Traffic *traffic;
    Score observer;
} Player;

Service prices(Timing timing) {
    unsigned issue = price[timing].issue;
    // Compare with sim/run --service --time ir_decode weak contrast.
    // Spend 180 clocks per retained bank (360 at double issue cost).
    // Allow 60/80 µs after the stop, then pay for the sampler entry.
    return (Service){.timing = timing,
                     .program_us = 800,
                     .wake_us = issue == 1 ? 60 : 80,
                     .dispatch_us = 800,
                     .decode_cycles = 180 * issue};
}

static uint64_t now(const Player *p) {
    return (p->host.now - p->origin) * 240;
}
static void update_time(Player *p) {
    p->host.now = p->origin + (p->sampler.tick + 239) / 240;
}

static bool pin(void *context, uint64_t tick, unsigned load) {
    Player *p = context;
    if (p->other) {
        uint64_t earliest = tick + (p->listening ? 240ull * p->cost.dispatch_us : 0);
        reach(p->other, p->port, tick, earliest > p->first ? earliest : p->first);
    }
    return port_step(p->port, tick, load);
}

static unsigned sample(void *context, const Program *program) {
    Player *p = context;
    if (p->other) {
        uint64_t end = last_read(program);
        uint64_t earliest = end + (p->listening ? 240ull * p->cost.dispatch_us : 0);
        reach(p->other, p->port, end, earliest > p->first ? earliest : p->first);
    }
    return port_sample(p->port, program);
}

static void query(void *context, Exposure e, uint16_t words[IR_CAL]) {
    Sampler *s = context;
    s->tick += 520 * s->price.issue;
    ask(s, e, words);
}

static bool open_radio(void *context) {
    Player *p = context;
    p->origin = p->host.now;
    p->erased = p->host.erases;
    p->sampler =
        (Sampler){.price = price[p->cost.timing], .phase = p->phase,
                  .pin = p, .step = pin, .sample = sample};
    // Start calibration before the designated first probe. This aligns
    // the two speakers on air across implementations. The K150 runs price
    // the entire interval from the player's button press instead.
    if (p->first)
        p->sampler.tick = p->first - 16000 * 240;
    if (!ir_aim(&p->rx, IR_DISCOVERY, query, &p->sampler))
        return false;
    update_time(p);
    p->earliest = now(p) + 5000 * 240;
    return true;
}

static void close_radio(void *context) {
    const Player *p = context;
    assert(p->host.erases == p->erased && "Reserve flash before opening G5");
}

static bool light(void *context, const uint8_t *wire, unsigned n) {
    Player *p = context;
    Sampler *s = &p->sampler;
    uint32_t symbols[IR_TX_PULSES];
    unsigned count = ir_pulses(symbols, wire, n);
    assert(count && "Produce a complete RMT waveform");
    s->tick = now(p);
    if (s->tick < p->earliest)
        s->tick = p->earliest;
    s->tick += p->cost.dispatch_us * 240;
    ir_refresh(&p->rx, n == 1 ? IR_DISCOVERY : IR_REPLY, query, s);
    s->tick += (4000 + 140 * n) * s->price.issue;
    if (!p->observer.tx && p->first) {
        assert(s->tick <= p->first && "Allow enough time for setup before aligning the probes");
        s->tick = p->first;
    }
    if (p->other)
        reach(p->other, p->port, s->tick, s->tick);
    port_send(p->port, s->tick, symbols, count);
    if (p->other)
        shine(p->other, p->port, wire, n);
    else
        observe_bytes(&p->traffic->sent, wire, n);
    p->earliest = s->tick + 240ull * ir_spacing_us(count);
    Score *o = &p->observer;
    o->tx++;
    o->probes += n == 1;
    if (p->ready) {
        unsigned turn = (s->tick - p->ready) / 240;
        if (turn > o->response_us)
            o->response_us = turn;
    }
    if (n > 1 && (wire[0] ^ 0xaa) == 0x10)
        o->request_us = s->tick / p->cycles_per_us;
    // Duration comes from the RMT words, independently of the source bytes.
    for (unsigned i = 0; i < count; ++i)
        s->tick += 3 * ((symbols[i] & 32767) + ((symbols[i] >> 16) & 32767));
    s->tick += 240 * p->cost.wake_us;
    update_time(p);
    return true;
}

static int read_light(void *context, uint8_t *wire, unsigned timeout) {
    Player *p = context;
    Sampler *s = &p->sampler;
    s->tick = now(p);
    p->listening = true;
    uint64_t begin = s->tick;
    int n = listen_radio(s, &p->rx, timeout, wire);
    p->listening = false;
    p->ready = s->tick;
    if (s->trigger < s->words) {
        unsigned begin_bank = s->trigger > IR_HEAD ? s->trigger - IR_HEAD : 0;
        s->tick += (uint64_t)(s->words - begin_bank) * p->cost.decode_cycles;
    }
    update_time(p);
    Score *o = &p->observer;
    if (n > 0) {
        o->bytes += n;
        if (p->other)
            heard(p->other, begin, p->ready, wire, n);
        else {
            observe_bytes(&p->traffic->received, wire, n);
            o->wrong += !port_matches(p->port, begin, wire, n);
        }
    } else if (n < 0)
        o->invalid++;
    return n;
}

static void verify(const char *reason) {
    if (reason) {
        fprintf(stderr, "Incorrect acceptance: %s\n", reason);
        abort();
    }
}

static Score play_with(Visitor *other, const Fixture *f, Service cost, unsigned mode, bool refusal,
                       const uint8_t *initial, uint8_t *final) {
    const Game *g = game_instance(other && f->right);
    const RuntimeState *state = g->state;
    double scale = 240 * (1 + (f->right ? f->path.drift : -f->path.drift));
    double arrival = f->launch + fmax(0, mode ? f->console_delay : f->path.stagger);
    double first = f->launch + (f->right ? f->path.stagger : 0);
    Player p = {.cost = cost,
                .phase = f->seed % 3,
                .port = other ? port_stick(f) : port_new(f, mode),
                .other = other,
                .cycles_per_us = scale,
                .first = f->launch ? llround(first * scale) : 0};
    if (!other) {
        p.traffic = calloc(1, sizeof(*p.traffic));
        assert(p.traffic);
    }
    p.host = (Host){.context = &p,
                    .id = other && f->right ? 44 : 33,
                    .program_us = cost.program_us,
                    .start = open_radio,
                    .stop = close_radio,
                    .send = light,
                    .receive = read_light};
    g->init(&p.host, initial);
    g->step(0);
    if (state->flags.bits.registered) {
        g->step(CENTER);
        assert(state->view == VIEW_MAIN_MENU);
        g->step(0);
    }
    uint8_t before[65536];
    g->copy(before);
    g->step(CENTER);
    assert(p.host.starts == 1 && "Select Connect from the real menu");
    Score o = p.observer;
    o.elapsed_us = now(&p) / scale;
    o.calibrations = p.sampler.calls;
    o.local = state->irResult;
    o.view = state->view;
    if (!other) {
        o.remote = port_result(p.port);
        o.received = port_received(p.port);
        o.sent = port_sent(p.port);
        o.role = port_role(p.port);
        if (!o.request_us)
            o.request_us = port_request(p.port);
        o.elapsed_us = fmax(port_finished(p.port), o.elapsed_us);
        o.probes += port_probes(p.port);
    }
    o.elapsed_us -= arrival;
    if (o.request_us)
        o.request_us -= arrival;
    g->boot();
    g->copy(final);
    bool success = o.local == IR_RESULT_NONE &&
                   (o.view == VIEW_PEER || o.view == VIEW_WALK_START || o.view == VIEW_WALK_END);
    if (p.host.stops != 1 || p.host.storage_error || success != (p.host.outcome == PW_IR_SAVED))
        verify("the reported Connect outcome must agree with the game and journal");
    if (!success && memcmp(before, final, sizeof(before)))
        verify("local save changed on abort");
    if (other) {
        o.accepted = success && o.view == VIEW_PEER;
    } else {
        if (success) {
            if (refusal)
                verify("a second registration changed the game");
            verify(port_verify(p.port, before, final));
        } else if (o.remote == 15) {
            // A covered receipt can leave the other player with a
            // visit or the cartridge with inventory. Score that data
            // even outside the operating range, and check our notice.
            verify(port_verify_partner(p.port, before));
            if (p.host.outcome != PW_IR_CHECK_PARTNER)
                verify("a partner finished without local confirmation or a warning");
        }
        o.accepted =
            refusal ? o.remote == 4 && o.local == IR_RESULT_REJECTED && o.view == VIEW_IR_RESULT
                    : success && o.remote == 15;
        Traffic *t = p.traffic;
        if (o.accepted && o.probes == (mode ? 1u : 2u))
            verify(port_verify_transfer(p.port, before, t->sent.data, t->sent.len, t->received.data,
                                        t->received.len));
        else if (o.accepted && (!mode || refusal))
            verify(port_verify_contact(p.port, t));
        free(t);
    }
    port_free(p.port);
    return o;
}

Score play(const Fixture *f, Service cost, unsigned mode, bool refusal, const uint8_t *initial,
           uint8_t *final) {
    return play_with(NULL, f, cost, mode, refusal, initial, final);
}

Score play_meeting(Visitor *other, const Fixture *f, Service cost, const uint8_t *image,
                   uint8_t *out) {
    return play_with(other, f, cost, 0, false, image, out);
}

static bool clean(Score o, bool ds) {
    return o.accepted && !o.wrong && !o.invalid && o.probes == (ds ? 1u : 2u);
}

void play_heading(void) {
    puts("case,point,mode,side,cm,x,yaw,loss,dc,drift,original,original_ms,accepted,elapsed_ms,"
         "request_ms,reply_us,probes,role,tx,bytes,invalid,wrong,remote,local,view,"
         "original_request_ms,original_extra,ripple,hz,phase,packed,program_us,eeprom_us");
}

static void report(const char *label, unsigned index, unsigned mode, const Fixture *f, Result a,
                   Score b, Service s) {
    Trial t = f->path;
    printf("%s,%u,%02x,%u,%g,%g,%g,%g,%g,%g,%d,%.3f,%d,%.3f,%.3f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%.3f,%u,%g,%g,%g,%u,%u,%g\n",
           label, index, mode, f->right, t.cm, t.lateral, t.yaw, t.throughput, t.dc, t.drift,
           a.complete, a.elapsed / 1e3, b.accepted, b.elapsed_us / 1e3,
           b.request_us / 1e3, b.response_us, b.probes, b.role, b.tx, b.bytes, b.invalid, b.wrong,
           b.remote, b.local, b.view, a.linked / 1e3, a.retries,
           t.lamp.peak, t.lamp.hz, t.lamp.phase, f->compressed, s.program_us, (double)t.program_us);
    fflush(stdout);
}

void matches(void) {
    play_heading();
    Fixture f = fixture();
    uint8_t before[65536], after[65536];
    start_walk(before, f.seed, 33);
    unsigned missed = 0;
    for (unsigned mounted = 0; mounted <= 1; ++mounted) {
        for (unsigned ds = 0; ds <= 1; ++ds) {
            unsigned mode = ds ? DS_SEND : 0;
            for (unsigned i = 0; i < (ds ? DS_POINTS : MEETING_POINTS); ++i) {
                f.path = placement(i);
                if (mounted)
                    f.path.mount = trimmed;
                f.path.program_us = 5000;
                for (unsigned side = 0; side < (ds ? 1 : 2); ++side) {
                    f.right = side;
                    f.light.seed = 0x183415u + 91 * i + 149 * side;
                    f.launch = 24000;
                    Result r = originals(&f, mode, ds, before, NULL);
                    assert(r.complete && !r.retries && "Confirm the baseline before substituting");
                    Score b = play(&f, prices(APB), mode, ds, before, after);
                    report(mounted ? "mounted" : "ordinary", i, mode, &f, r, b, prices(APB));
                    missed += !clean(b, ds) ||
                              (!ds && b.role != (side ? IR_PHASE_RESPONDER : IR_PHASE_INITIATOR));
                }
            }
        }
    }
    assert(!missed && "Match both participants at every reference placement, on the first probe");
}

// The reference and substitution start from a common, factory-new
// identity. Each then carries its own persistent image between actions.
// Verify both against the job before comparing the transferred records.
void itinerary(const Fixture *fixture, Service service, const char *name, unsigned point) {
    uint8_t reference[65536], local[65536], out[65536];
    Host host = {.id = 33, .program_us = service.program_us};
    const Game *g = game_instance(0);
    g->init(&host, NULL);
    g->copy(reference);
    unsigned jobs[] = {DS_SEND, 0, DS_COLLECT, DS_RETURN, DS_UPDATE};
    for (unsigned i = 0; i < sizeof(jobs) / sizeof(jobs[0]); ++i) {
        unsigned mode = jobs[i];
        Fixture f = *fixture;
        f.right &= !mode;
        f.light.seed ^= 0x1a9f63 * i;
        f.path.lamp.phase += i * 2.41;
        Result r = originals(&f, mode, false, reference, reference);
        Score o = play(&f, service, mode, false, i ? local : NULL, out);
        report(name, point, mode, &f, r, o, service);
        assert(r.complete && !r.retries && "Confirm the reference game at this placement");
        assert(clean(o, mode != 0) &&
               "Check both participants and the retained save before continuing");
        assert(!memcmp(reference + 0xed, out + 0xed, 96) &&
               "Keep status, identities and event receipts");
        assert(!memcmp(reference + 0x280, out + 0x280, 0xb800 - 0x280) &&
               "Keep all active game resources through the next walk");
        assert(!memcmp(reference + 0xcc00, out + 0xcc00, 548) &&
               !memcmp(reference + 0xde24, out + 0xde24, 10 * 548) && "Keep Trainer House records");
        memcpy(local, out, sizeof(local));
    }
}

void route(void) {
    play_heading();
    Fixture f = fixture();
    f.path.program_us = 5000;
    f.launch = 24000;
    itinerary(&f, prices(APB), "route", 0);
}
