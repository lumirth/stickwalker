#include "port.h"
#include "outcome.h"
#include "record_io.h"
#include "session.h"
#include "console_data.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Port {
    Endpoint *stick, *remote;
    Traffic partner;
    Cartridge cartridge;
    HgssJob job;
    Walker original;
    double now, from, until, echo, edge_us, clock;
    Light reflected;
    Ray local;
    Pad pad;
    Responses *responses;
    Span current;
    Light in;
    unsigned trains;
};

// The partner and the lamp have their own clocks. A read of G5 can
// split the pin integration without changing the partner's exposure.
static void next_light(Port *p) {
    Span span = socket_light(p->stick, p->remote, p->from, p->now);
    p->from = span.start;
    p->until = span.end;
    // The same accumulated charge survives the change of speaker.
    if (p->echo) {
        Span outbound = incident(&p->local, &(Ray){0}, span.start, span.end);
        span.from += p->echo * outbound.from;
        span.to += p->echo * outbound.to;
    }
    p->current = span;
}

// Collect the actual incident waveform through the next open-loop
// observation. Flush full chunks in order, even during long silences.
static void collect(Port *p, double start, double end) {
    assert(p->now <= start && start <= end);
    p->in.count = p->pad.state.span = 0;
    if (!p->until)
        next_light(p);
    while (p->now < end) {
        if (p->current.from || p->current.to)
            illuminate(&p->in, p->current);
        p->now = fmin(end, p->until);
        if (p->now == p->until)
            next_light(p);
        // Keep space for edges within the program itself. A flush
        // applies the old pin settings only up to its first write.
        if (p->in.count >= sizeof(p->in.spans) / sizeof(Span) / 2 && p->now <= start) {
            resolve(p->responses, &p->pad);
            pad_until(&p->pad, &p->in, p->now);
            p->in.count = p->pad.state.span = 0;
        }
    }
}

static void advance_to(Port *p, double end) {
    resolve(p->responses, &p->pad);
    collect(p, end, end);
    pad_until(&p->pad, &p->in, end);
}

Fixture fixture(void) {
    return (Fixture){.board = specimen(0),
                     .path = facing,
                     .intensity = 16,
                     .response = .5,
                     .edge_us = .10,
                     .echo = 4,
                     .period = CARD_POLL_US,
                     .byte_work = CARD_WORK_US,
                     .seed = 0x5317eac3,
                     .light = {.trip_mv = 1, .seed = 0x45557a91}};
}

static Fixture mounted(const Setup *in) {
    Fixture x = fixture();
    Board *b = &x.board;
    b->diode.fixed_pf = in->pf + in->scene.wiring_pf;
    b->diode.supply = in->supply;
    b->diode.sensitivity = in->scene.sensitivity;
    b->pull_kohm = b->pull_up_kohm = in->pull;
    b->threshold = in->supply * in->falling;
    b->physics.hysteresis = (in->rising - in->falling) * in->supply;
    b->background = .0001; // BPV10NF typical dark current, µA
    pad_leakage(b, in->leakage);
    x.light.trip_mv = in->scene.noise;
    x.light.coupling = in->scene.coupling;
    x.path.lamp.peak = in->scene.ripple / b->diode.sensitivity;
    x.path.lamp.hz = in->scene.hz;
    if (in->bare) {
        b->diode.sensitivity = 0;
        b->diode.junction_scale = 0;
        b->background = 0;
    }
    x.path.mount = trimmed;
    x.path.cm = in->scene.cm;
    x.path.yaw = in->scene.yaw;
    x.path.throughput = in->scene.loss;
    x.path.dc = in->scene.dc;
    x.path.stagger = x.console_delay = in->scene.stagger;
    x.path.turn = in->scene.turn;
    x.path.program_us = 5000;
    return x;
}

double port_bias(const Setup *in, double volts, unsigned load, double us) {
    Board b = mounted(in).board;
    b.background += in->scene.dc * b.diode.sensitivity;
    ReferenceNode node = {.volts = volts};
    static const Light quiet;
    propagate(&node, b, &quiet, pad_load(b, load), us);
    return node.volts;
}

Port *port_k150(const Setup *in, unsigned mode) {
    Fixture x = mounted(in);
    x.path.drive[1] = in->scene.drive;
    x.path.drift = in->scene.drift;
    x.path.width_limit = in->scene.width;
    x.path.latency[1] = 0;
    x.path.filtered = in->scene.filtered;
    x.older = in->scene.older;
    Port *p = port_new(&x, mode);
    p->remote->cover = in->scene.cover;
    return p;
}

static void setup_remote(Port *p, const Fixture *f, unsigned mode, unsigned sticks) {
    Trial t = f->path;
    unsigned side = f->right;
    p->remote = station(mode       ? koi6713bt
                        : f->older ? koi6002a
                                   : koi6002ae,
                        f->launch + (mode ? f->console_delay : side ? 0 : t.stagger));
    if (mode) {
        console_data(&p->job, f->seed, f->compressed);
        p->job.mode = mode;
        if (mode == DS_UPDATE) {
            p->job.course[0] = 133;
        }
        p->cartridge = game_card(&p->job, f->period, f->byte_work);
        p->remote->cart = &p->cartridge;
        p->remote->next = p->remote->start + p->cartridge.period;
    } else {
        provision(&p->original, 44, WALKER_SSU);
        p->original.image[0x8f00 + 140 + 16] = 108;
        p->original.state.dailySteps = 101;
        p->original.state.hourSteps = 11;
        p->original.packet_delay = t.work;
        p->remote->walker = &p->original;
    }
    p->remote->traffic = &p->partner;
    configure_endpoint(p->remote, t, side ^ 1, sticks);
    p->remote->alternate = t.alternate;
}

static Port *pad_port(const Fixture *f, unsigned sticks) {
    Port *p = calloc(1, sizeof(*p));
    assert(p);
    Trial t = f->path;
    unsigned side = f->right;
    p->clock = 1 + (side ? t.drift : -t.drift);
    p->pad.model = f->lumped ? LUMPED : JUNCTION;
    p->pad.board = f->board;
    p->pad.board.background += t.dc * f->board.diode.sensitivity;
    p->pad.environment = f->light;
    if (t.lamp.peak) {
        assert(!f->light.ripple_ua && "Choose shared light or local electrical ripple");
        p->pad.environment.ripple_ua = t.lamp.peak * f->board.diode.sensitivity;
        p->pad.environment.hz = t.lamp.hz;
        p->pad.environment.phase = t.lamp.phase;
    }
    p->stick = station(koi6002ae, 0);
    configure_endpoint(p->stick, t, side, sticks);
    // Drive belongs to each physical emitter. A weak original on this
    // side is replaced along with its optics when we substitute a Stick.
    p->stick->part.tx.intensity = f->intensity * f->response;
    p->echo = f->intensity * f->echo;
    p->edge_us = f->edge_us;
    p->local.light = &p->reflected;
    return p;
}

Port *port_new(const Fixture *f, unsigned mode) {
    unsigned sticks = 1u << f->right;
    Port *p = pad_port(f, sticks);
    setup_remote(p, f, mode, sticks);
    return p;
}

Port *port_twin(const Setup *in, bool right) {
    Fixture f = mounted(in);
    // Two Stick players line up the visible diode tips.
    f.path.mount.sight = DIODES;
    f.right = right;
    return port_stick(&f);
}

Port *port_stick(const Fixture *source) {
    Fixture f = *source;
    f.response = 1; // sensitivity is specified at 940 nm at the other G5
    Port *p = pad_port(&f, 3);
    p->remote = station(koi6002ae, 0); // A passive optical source. No UART.
    return p;
}

const Span *port_emission(const Port *source, unsigned *count) {
    const Light *l = &source->stick->output;
    *count = l->count;
    return l->spans;
}

void port_illuminate(Port *target, const Span *pulses, unsigned count) {
    // The pin solver consumes a prefix of wall time. Never inject light
    // into that prefix, even when both batteries power on together.
    assert(count && target->now <= pulses[0].start &&
           "Publish the entire RMT train before advancing the optical clock");
    target->until = 0;
    Endpoint *r = target->remote;
    Light *l = &r->output;
    unsigned used = 0;
    for (unsigned i = r->signal.next; i < l->count; ++i)
        if (l->spans[i].end > target->now)
            l->spans[used++] = l->spans[i];
    l->count = used;
    r->signal.next = 0;
    for (unsigned i = 0; i < count; ++i)
        illuminate(l, pulses[i]);
}

void port_free(Port *p) {
    free(p->responses);
    free(p->stick);
    free(p->remote);
    free(p);
}

bool port_step(Port *p, uint64_t ticks, unsigned pin) {
    advance_to(p, ticks / (240. * p->clock));
    return pad_load_at(&p->pad, pin);
}

unsigned port_sample(Port *p, const Program *program) {
    double rate = 240. * p->clock;
    if (!p->responses)
        p->responses = responses(&p->pad, rate);
    collect(p, program->start / rate, last_read(program) / rate);
    return read_pin(p->responses, &p->pad, &p->in, program);
}

// Drive both circuits from the same light. In particular the local
// reflection survives a blocked or spectrally blind remote path.
static void emit(Port *p, double peak, double start, double end, double from, double to) {
    illuminate(&p->stick->output, (Span){start, end, from * peak, to * peak});
    if (p->echo)
        illuminate(&p->reflected, (Span){start, end, from, to});
}

void port_send(Port *p, uint64_t ticks, const uint32_t *words, unsigned count) {
    advance_to(p, ticks / (240. * p->clock));
    // Finish the partner's view of the previous train before replacing it.
    if (p->from < p->now)
        next_light(p);
    p->until = 0;
    Endpoint *s = p->stick;
    assert(p->now >= s->tx_end && count);
    s->output.count = s->signal.next = 0;
    p->reflected.count = p->local.next = 0;
    double t = s->tx_start = p->now, brightness = 0;
    double peak = irradiance(s->path, s->part.tx.intensity);
    // Consume the two RMT levels and both durations. No 8N1 or baud
    // assumption on this path. The other endpoint owns its own clock.
    for (unsigned i = 0; i < 2 * count; ++i) {
        unsigned half = words[i / 2] >> (16 * (i % 2));
        unsigned duration = half & 32767;
        if (!duration)
            break;
        double next = t + duration / (80. * p->clock);
        double target = (half & 32768) != 0;
        double transition = p->edge_us * fabs(target - brightness);
        if (transition) {
            double stop = fmin(next, t + transition);
            double last = next >= t + transition
                              ? target
                              : brightness + (target - brightness) * (stop - t) / transition;
            emit(p, peak, t, stop, brightness, last);
            t = stop;
            brightness = last;
        } else {
            brightness = target;
        }
        if (brightness && t < next)
            emit(p, peak, t, next, brightness, brightness);
        t = next;
    }
    assert(!brightness && "Release the emitter before the receive turn");
    project(s, 0);
    s->tx_end = t;
    p->trains++;
}

unsigned port_result(Port *p) {
    // Poll through the final receipt even after the Stick releases G5.
    advance_to(p, p->now + 100000);
    if (p->from < p->now)
        next_light(p);
    return p->remote->cart ? p->cartridge.game.result
                           : (p->original.done ? (p->original.state.irResult ? 1 : 15) : 0);
}
bool port_matches(const Port *p, uint64_t opened, const uint8_t *wire, unsigned n) {
    const Endpoint *e = p->remote;
    const Stream *out = &p->partner.sent;
    double begin = opened / (240. * p->clock);
    // Two peer writes can land inside one listen. Use their actual
    // times and bytes, independently of what the game will accept.
    unsigned published = e->written;
    if (e->previous_start >= begin)
        published += e->previous_bytes;
    return e->tx_start >= begin && e->tx_end <= p->now && n == published && n <= out->len &&
           !memcmp(wire, out->data + out->len - n, n);
}

unsigned port_probes(const Port *p) {
    return p->remote->probes;
}
unsigned port_role(const Port *p) {
    return p->original.work.irc.work.handshakePhase;
}
double port_request(const Port *p) {
    return p->remote->first_request;
}

unsigned port_sent(Port *p) {
    return p->remote->sent;
}
unsigned port_received(Port *p) {
    return p->remote->received;
}

const char *port_verify_transfer(const Port *p, const uint8_t *image, const uint8_t *tx,
                                 unsigned sent, const uint8_t *rx, unsigned received) {
    assert(p->partner.received.len == p->remote->received &&
           p->partner.sent.len == p->remote->sent);
    return transfer_error(p->remote->cart ? &p->cartridge.game : NULL, port_role(p), &p->partner,
                          image, tx, sent, rx, received);
}

// Only transmitted bytes determine the boundary. Walk over complete
// probes and handshakes until the first game command. The last handshake
// header and everything sent after it must reach the other player intact.
static bool contacted(const Stream *tx, const Stream *rx, unsigned close) {
    unsigned at = 0;
    while (at < tx->len) {
        unsigned cmd = tx->data[at] ^ 0xaa;
        if (cmd == 0xfc)
            ++at;
        else if ((cmd == 0xfa || cmd == 0xf8) && at + 8 <= tx->len)
            at += 8;
        else
            break;
    }
    if (at < 8 || at >= tx->len || tx->len - at < close)
        return false;
    unsigned first = at - 8, n = tx->len - first - close;
    return n <= rx->len && !memcmp(tx->data + first, rx->data + rx->len - n, n);
}

const char *port_verify_contact(const Port *p, const Traffic *local) {
    const Traffic *other = &p->partner;
    if (!contacted(&local->sent, &other->received, 0))
        return "compare every byte the partner received from the last handshake";
    if (contacted(&other->sent, &local->received, 0))
        return NULL;
    // The walker can close before the cartridge's separate F4.
    if (p->remote->cart && other->sent.len >= 8 &&
        other->sent.data[other->sent.len - 8] == (0xf4 ^ 0xaa) &&
        contacted(&other->sent, &local->received, 8))
        return NULL;
    return "compare every byte the local player received from the last handshake";
}

const char *port_verify_partner(const Port *p, const uint8_t *before) {
    if (p->remote->cart)
        return console_received(&p->job, before);
    const uint8_t *original = p->original.image;
    const char *problem = visitor_outcome(original, before);
    if (problem)
        return problem;
    if (original[0xce80 + 72] != 108 || original[0xce80 + 0x8c + 132] != 9)
        return "reward and diary on original";
    return NULL;
}

const char *port_verify(const Port *p, const uint8_t *before, const uint8_t *after) {
    if (p->remote->cart)
        return console_outcome(&p->job, before, after);
    const char *problem = port_verify_partner(p, before);
    if (problem)
        return problem;
    const uint8_t *original = p->original.image;
    if (memcmp(after + 0xf6c0, "\0\0\0\x65\0\x0b", 6))
        return "visitor daily and hourly steps";
    if (after[0xce80 + 72] != 109 || after[0xce80 + 76])
        return "visitor gift exactly once";
    return meeting_outcome(before, after, original);
}

// H8 control with the *same* local save, physical path, start order,
// peer firmware and job. Swapping in a Stick changes both optical lobes.
double port_finished(const Port *p) {
    if (!p->remote->cart && p->original.done)
        return p->remote->start + p->original.now / p->remote->ticks_per_us;
    return p->remote->tx_end;
}

static void load_image(Walker *w, const uint8_t *image) {
    memcpy(w->image, image, sizeof(w->image));
    memcpy(&w->state.save, image + EEPROM_SAVE_PRIMARY, sizeof(w->state.save));
    pw_mirror_swap(EEPROM_SAVE_PRIMARY, &w->state.save, sizeof(w->state.save));
    w->state.flags.bits.registered = image[0xed + 91] & 1;
    w->state.flags.bits.hasPokemon = (image[0xed + 91] >> 1) & 1;
}

static Result control(const Fixture *f, unsigned mode, bool refusal, const uint8_t *image,
                      const uint8_t *other, uint8_t *retained) {
    Port *p = calloc(1, sizeof(*p));
    assert(p);
    setup_remote(p, f, mode, 0);
    Trial t = f->path;
    if (other) {
        assert(!mode && !f->right);
        load_image(&p->original, other);
        p->original.state.dailySteps = p->original.state.hourSteps = 0;
    }
    Walker w;
    provision(&w, 33, WALKER_SSU);
    load_image(&w, image);
    w.packet_delay = t.work;
    Endpoint *local = p->stick =
        station(f->older ? koi6002a : koi6002ae, f->launch + (f->right ? t.stagger : 0));
    Traffic traffic = {0};
    local->traffic = &traffic;
    local->walker = &w;
    configure_endpoint(local, t, f->right, 0);
    double start = fmax(local->start, p->remote->start);
    double end = start + 16000000;
    simulate(local, p->remote, end);
    unsigned remote = mode ? p->cartridge.game.result
                           : (p->original.done && !p->original.state.irResult ? 15 : 0);
    // IrComplete dispatches a queued action before consulting irResult.
    // In particular 68 can mask F4. The collection still runs on expiry.
    uint8_t expected = !mode               ? IR_CMD_PEER_START
                       : mode == DS_RESET  ? IR_CMD_RESET_ALL
                       : mode == DS_SEND   ? IR_CMD_WALK_START_COMMIT
                       : mode == DS_UPDATE ? IR_CMD_WALK_UPDATE_COMMIT
                       : mode == DS_RETURN ? IR_CMD_WALK_END_COMMIT
                                           : IR_CMD_GIFT_COLLECTION_COMMIT;
    bool done = w.done && (refusal ? remote == 4 && w.state.irResult == IR_RESULT_REJECTED &&
                                         w.action == IR_ACTION_NONE
                                   : remote == 15 && w.action == expected);
    if (done && !refusal) {
        const char *error =
            other ? visit_outcome(image, w.image, other) : port_verify(p, image, w.image);
        if (!error && other)
            error = visit_outcome(other, p->original.image, image);
        if (error) {
            fprintf(stderr, "Original %02x: %s\n", mode, error);
            abort();
        }
    }
    if (retained)
        memcpy(retained, w.image, sizeof(w.image));
    double linked = local->first_request ? local->first_request : port_request(p);
    double elapsed =
        w.done ? fmax(port_finished(p), local->start + w.now / local->ticks_per_us) : end;
    double disconnected = w.done ? local->start + w.disconnected / local->ticks_per_us : end;
    unsigned attempts = local->probes + port_probes(p);
    unsigned baseline = mode ? 1u : 2u;
    if (done && (attempts == baseline || !mode || refusal)) {
        const char *error = attempts == baseline
                                ? port_verify_transfer(p, image, traffic.sent.data, traffic.sent.len,
                                                       traffic.received.data, traffic.received.len)
                                : port_verify_contact(p, &traffic);
        if (error) {
            fprintf(stderr, "Original %02x: %s (%u/%u and %u/%u)\n", mode, error, local->sent,
                    p->remote->received, p->remote->sent, local->received);
            abort();
        }
    }
    Result r = {done, attempts > baseline ? attempts - baseline : 0, linked ? linked - start : -1, elapsed - start,
                disconnected - start};
    port_free(p);
    return r;
}

Result originals(const Fixture *f, unsigned mode, bool refusal, const uint8_t *image,
                 uint8_t *retained) {
    return control(f, mode, refusal, image, NULL, retained);
}

Result original_visit(const Fixture *f, const uint8_t *left, const uint8_t *right) {
    return control(f, 0, false, left, right, NULL);
}
