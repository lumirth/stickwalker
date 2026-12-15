#include "session.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>

Endpoint *station(Part part, double start) {
    Endpoint *e = calloc(1, sizeof(*e));
    assert(e && start >= 0);
    e->part = part;
    e->detector = (Detector){part.high, 2.2, false};
    e->initial_multiple = INFINITY;
    e->clock = (Clock){part.tx.baud, 0, true};
    e->path = (Path){5, 1};
    e->ticks_per_us = GRID_PER_US;
    e->start = e->next = start;
    e->signal.light = &e->output;
    return e;
}

static double wall(const Endpoint *e, unsigned tick) {
    return e->start + tick / e->ticks_per_us;
}

static void schedule(Endpoint *e, double start, const uint8_t *wire, unsigned n, bool append) {
    assert(start >= e->tx_end && "Specify arbitration for overlapping writes from one unit");
    // Keep a second queued cartridge write in the same half-duplex interval.
    if (!append) {
        e->previous_bytes = e->written;
        e->previous_start = e->tx_start;
        e->output.count = e->signal.next = 0;
        e->tx_start = start;
        e->written = 0;
    }
    unsigned first = e->output.count;
    Transmission tx = transmit(&e->output, e->path, e->part.tx, start + e->pulse_delay, wire, n);
    project(e, first);
    if (e->alternate) {
        // Same change for both kinds of receiver. Vary every other flash
        // of the emitted waveform, preserving duration and serial timing.
        unsigned pulse = 0;
        for (unsigned i = first; i < e->output.count; i++) {
            Span *x = &e->output.spans[i];
            if (i == first || x->start > e->output.spans[i - 1].end)
                pulse++;
            if (!(pulse & 1)) {
                x->from *= e->alternate;
                x->to *= e->alternate;
            }
        }
    }
    // One poll can queue two SPI writes. Apply an obstruction to the
    // selected train before the following close joins the queue.
    if (e->cover && e->cover == (wire[0] ^ 0xaa))
        e->output.count = first;
    e->tx_end = tx.end - e->pulse_delay;
    if (e->scope)
        sending(e->scope, e->part.tx, start, wire, n);
    if (e->observer) {
        Sends *log = e->observer;
        assert(log->count < 128 && n <= 184);
        Sent *s = &log->entries[log->count++];
        *s = (Sent){start, e->tx_end, tx.last_pulse_end, n, {0}};
        for (unsigned i = 0; i < n; i++)
            s->wire[i] = wire[i];
    }
    double origin = e->recovery_from == PULSE_END ? tx.last_pulse_end : e->tx_end;
    e->rx = recovery(e->tx_end, origin, e->part.recovery, e->initial_multiple);
    for (unsigned i = 0; i < n; i++) {
        assert(e->written < 184);
        e->ledger[e->written].end = start + (i + 1) * 1e7 / e->part.tx.baud;
        e->ledger[e->written].offset = i;
        e->ledger[e->written].last = i + 1 == n;
        e->ledger[e->written].matched = false;
        e->ledger[e->written++].data = wire[i];
    }
    if (e->traffic)
        observe_bytes(&e->traffic->sent, wire, n);
    e->sent += n;
    e->last_command = wire[0] ^ 0xaa;
    if (n == 1 && e->last_command == 0xfc)
        e->probes++;
    if (!e->first_request && (e->last_command == 0x10 || e->last_command == 0x20))
        e->first_request = start;
    e->last_argument = n > 1 ? wire[1] ^ 0xaa : 0;
}

static void run_walker(Endpoint *e) {
    Walker *w = e->walker;
    if (!e->started) {
        e->started = true;
        w->character_ticks = 1e7 * e->ticks_per_us / e->part.tx.baud;
        begin(w, 0);
    } else {
        int byte = read_data(&e->serial);
        if (e->drain) {
            if (e->scope && byte != NO_BYTE)
                e->scope->pending = 0;
            e->drained += byte != NO_BYTE;
            e->drain = false;
            byte = NO_BYTE;
        }
        if (e->scope && e->scope->pending && byte >= 0) {
            // Desktop batch delivery. Charge its cost before publication.
            // Byte calls only append to the foreground buffer, never dispatch.
            Scope *p = e->scope;
            for (unsigned j = 0; j + 1 < p->pending; j++) {
                poll_walker(w, e->tick, p->packet[j]);
                assert(!w->done && !w->tx.size && "Check the receive capacity before delivery");
                e->received++;
            }
            p->pending = 0;
        }
        if (e->traffic && byte != NO_BYTE) {
            uint8_t b = byte;
            observe_bytes(&e->traffic->received, &b, 1);
        }
        e->received += byte != NO_BYTE;
        poll_walker(w, e->tick, byte);
    }
    if (w->tx.size) {
        schedule(e, wall(e, w->tx.start), w->tx.wire, w->tx.size, false);
        e->drain = w->tx.size > 1;
    }
    // The native call can include a blocking send or a randomized wait.
    // Keep the UART running while the foreground is busy.
    e->tick = w->now > e->tick ? w->now : (w->now / COUNT + 1) * COUNT;
    e->next = w->done ? INFINITY : wall(e, e->tick);
}

// The newer controller answers AA. HGSS drops the per-byte waits,
// keeps the dummy waits and uses AUXSPICNT A042/A002 (1 MHz).
// Price the instructions between transfers separately from the bus.
Cartridge game_card(HgssJob *job, double period, double byte_work) {
    assert(period >= CARD_POLL_US && byte_work >= 0);
    return (Cartridge){.period = period,
                       .pause = 1000,
                       .spi_byte = 8 + byte_work,
                       .dummy = 52, // 50 µs needs 27 OS ticks
                       .processing = 80,
                       .write_gap = 100,
                       .game = {.job = job, .token = 0x576ffed1}};
}

static void poll_cart(Endpoint *e, double now) {
    Cartridge *c = e->cart;
    Hgss *ds = &c->game;
    unsigned n = (c->partial || now - c->last >= c->pause) ? c->used : 0;
    if (c->polls < sizeof(c->lengths) / sizeof(*c->lengths))
        c->lengths[c->polls] = n;
    c->polls++;
    if (n)
        c->used = 0;
    // Read command, count and n bytes (one dummy byte when empty).
    // Two fixed waits, after command and count. Polling for an empty
    // range can coexist with the next byte arriving over infrared.
    double at = now + (2 + (n ? n : 1)) * c->spi_byte + 2 * c->dummy;
    if (n)
        c->busy_until = at;
    at += c->processing;
    read_range(ds, (uint64_t)(at * 33514 / 64000), n, c->fifo);
    for (unsigned i = 0; i < ds->writes; i++) {
        at += (1 + ds->size[i]) * c->spi_byte + c->dummy;
        c->busy_until = at;
        double start = i ? fmax(at, e->tx_end + c->write_gap) : at;
        schedule(e, start, ds->wire[i], ds->size[i], i != 0);
    }
    e->next = ds->state <= LINKED ? at + c->period : INFINITY;
}

static void service(Endpoint *e, double now) {
    Serial *s = &e->serial;
    latch(s, now);
    if (e->cart) {
        Cartridge *c = e->cart;
        if (s->full && c->game.state <= LINKED) {
            if (c->observed < sizeof(c->stream))
                c->stream[c->observed++] = s->data;
            // One packet store. Once a pause closes a range, expose
            // those bytes unchanged until the DS drains them. A broken
            // beam can deliver another fragment before that poll.
            bool ready = !c->partial && c->used && now - c->last >= c->pause;
            if (ready || now < c->busy_until || c->used == sizeof(c->fifo)) {
                c->dropped++;
            } else {
                if (e->traffic)
                    observe_bytes(&e->traffic->received, &s->data, 1);
                c->fifo[c->used++] = s->data;
                c->last = now;
                e->received++;
            }
        }
        read_data(s);
        if (now == e->next)
            poll_cart(e, now);
    } else if (e->walker) {
        if (e->started && !e->walker->done && s->full && !e->drain) {
            unsigned tick = (unsigned)ceil((now - e->start) * e->ticks_per_us);
            if (tick < e->tick && tick >= e->walker->now) {
                e->tick = tick;
                e->next = wall(e, tick);
                if (e->next < now)
                    e->next = now;
            }
        }
        if (now == e->next)
            run_walker(e);
    } else {
        // A test source has an externally specified light history.
        e->next = INFINITY;
    }
}

static double boundary_at(Endpoint *e, double now) {
    double at = fmin(e->next, fmin(boundary(&e->signal, now), boundary(&e->interference, now)));
    if (e->scope && now >= e->start && !e->walker->done) {
        at = fmin(at, e->scope->next);
        at = fmin(at, boundary(&e->scope->reflection, now));
        if (e->tx_end > now)
            at = fmin(at, e->tx_end);
    }
    if (e->half_period)
        at = fmin(at, (floor(now / e->half_period) + 1) * e->half_period);
    if (e->serial.active)
        at = fmin(at, e->serial.stop);
    if (e->tx_start > now)
        at = fmin(at, e->tx_start);
    if (e->rx.full_at > now)
        at = fmin(at, e->rx.full_at);
    if (e->start > now)
        at = fmin(at, e->start);
    return at;
}

static Span light_at(Endpoint *e, Endpoint *other, double now, double end) {
    Span input = incident(&other->signal, &e->interference, now, end);
    if (e->half_period && ((unsigned)(now / e->half_period) & 1)) {
        input.from += e->modulation;
        input.to += e->modulation;
    }
    return input;
}

static void expose(Endpoint *e, Endpoint *other, double now, double end) {
    if (now < e->start || (!e->walker && !e->cart) || (e->walker && e->walker->done))
        return;
    Span input = light_at(e, other, now, end);
    Recovery rx = now >= e->tx_start ? e->rx : (Recovery){0};
    if (e->scope) {
        Scope *p = e->scope;
        Span echo = incident(&p->reflection, &(Ray){0}, now, end);
        input.from += echo.from;
        input.to += echo.to;
        int byte = sample_scope(p, input, now >= e->tx_start && now < e->tx_end);
        if (byte >= 0) {
            Serial *s = &e->serial;
            assert(!s->active && p->pending && "Allow time for foreground delivery");
            s->active = true;
            s->shift = byte;
            s->stop = end + e->delivery + .25 * p->pending;
            audit_publication(e, other, end);
        }
        return;
    }
    // The ideal ambient-rejecting comparison removes slow light. The
    // two-pole receiver sees the same lamp that illuminates the bare G5.
    if (e->lamp.peak) {
        double w = 2. * acos(-1.) * e->lamp.hz * 1e-6;
        input.from += e->lamp.peak * sin(e->lamp.phase + w * now);
        input.to += e->lamp.peak * sin(e->lamp.phase + w * end);
    }
    Pulse p = detect(&e->front, e->detector, input, rx);
    if (p.end > p.start)
        edge(&e->serial, e->clock, p);
}

static bool finished(const Endpoint *e) {
    return e->walker ? e->walker->done : e->cart && isinf(e->next);
}

static double next_event(Endpoint *a, Endpoint *b, double now) {
    double end = fmin(boundary_at(a, now), boundary_at(b, now));
    // Stop before even the fastest new frame can finish.
    end = fmin(end, now + 9e6 / fmax(a->clock.baud, b->clock.baud));
    assert(end > now && "An endpoint scheduled an event in the past");
    return end;
}

Span socket_light(Endpoint *stick, Endpoint *remote, double from, double now) {
    assert(from <= now && !stick->walker && !stick->cart);
    if (now > from)
        expose(remote, stick, from, now);
    service(remote, now);
    stick->next = INFINITY;
    return light_at(stick, remote, now, next_event(stick, remote, now));
}

void simulate(Endpoint *a, Endpoint *b, double until) {
    double now = 0;
    assert(until >= now);
    for (;;) {
        service(a, now);
        service(b, now);
        if (now == until || (finished(a) && finished(b)))
            return;
        double end = fmin(until, next_event(a, b, now));
        expose(a, b, now, end);
        expose(b, a, now, end);
        now = end;
    }
}
