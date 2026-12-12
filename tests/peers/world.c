#include "world.h"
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
        e->output.count = e->signal.next = 0;
        e->tx_start = start;
        e->written = 0;
    }
    unsigned first = e->output.count;
    Transmission tx = transmit(&e->output, e->path, e->part.tx, start + e->pulse_delay, wire, n);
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

static void poll_cart(Endpoint *e, double now) {
    Cartridge *c = e->cart;
    Hgss *ds = &c->game;
    unsigned n = (c->partial || now - c->last >= c->pause) ? c->used : 0;
    if (c->polls < sizeof(c->lengths) / sizeof(*c->lengths))
        c->lengths[c->polls] = n;
    c->polls++;
    if (n)
        c->used = 0;
    double at = now + (2 + (n ? n : 1)) * c->spi_byte + c->processing;
    read_range(ds, (uint64_t)(at * 33514 / 64000), n, c->fifo);
    for (unsigned i = 0; i < ds->writes; i++) {
        at += 9 * c->spi_byte; // Command and eight data bytes through CS release
        double start = i ? fmax(at, e->tx_end + c->write_gap) : at;
        schedule(e, start, ds->wire[i], 8, i != 0);
    }
    e->next = ds->state <= LINKED ? at + c->period : INFINITY;
}

static void service(Endpoint *e, double now) {
    Serial *s = &e->serial;
    latch(s, now);
    if (e->cart) {
        Cartridge *c = e->cart;
        if (s->full && c->game.state <= LINKED) {
            assert(c->used < sizeof(c->fifo) && "Cartridge receive capacity exceeded");
            assert((!c->used || now - c->last < c->pause || c->partial) &&
                   "Two complete ranges before a poll require a queue policy");
            c->fifo[c->used++] = s->data;
            if (c->observed < sizeof(c->stream))
                c->stream[c->observed++] = s->data;
            c->last = now;
            e->received++;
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
    if (e->pad && now >= e->start && !e->walker->done)
        at = fmin(at, e->pad->next);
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

static void expose(Endpoint *e, Endpoint *other, double now, double end) {
    if (now < e->start || (!e->walker && !e->cart) || (e->walker && e->walker->done))
        return;
    Span input = incident(&other->signal, &e->interference, now, end);
    if (e->half_period && ((unsigned)(now / e->half_period) & 1)) {
        input.from += e->modulation;
        input.to += e->modulation;
    }
    Recovery rx = now >= e->tx_start ? e->rx : (Recovery){0};
    if (e->pad || e->scope) {
        int byte;
        if (e->scope) {
            Span echo = incident(&e->scope->reflection, &(Ray){0}, now, end);
            input.from += echo.from;
            input.to += echo.to;
            byte = sample_scope(e->scope, input, now >= e->tx_start && now < e->tx_end);
        } else
            byte = sample_pad(e->pad, input, now >= e->tx_start && now < rx.full_at);
        if (byte >= 0) {
            Serial *s = &e->serial;
            assert(!s->active && "Allow time for foreground delivery");
            s->active = true;
            s->shift = byte;
            s->stop = end + (e->scope ? e->delivery : e->pad->service / e->pad->rate);
            if (e->scope && e->scope->pending) {
                Scope *p = e->scope;
                s->stop += .25 * p->pending;
                e->decoded += p->pending;
                // Audit only. Match the last stop, including queued cartridge writes.
                unsigned i = 0;
                while (i < other->written && fabs(other->ledger[i].end - end) > 25)
                    i++;
                if (i == other->written || i + 1 < p->pending || !other->ledger[i].last ||
                    other->ledger[i].offset + 1u != p->pending || other->ledger[i].matched)
                    e->phantom += p->pending;
                else {
                    other->ledger[i].matched = true;
                    for (unsigned j = 0; j < p->pending; j++)
                        e->wrong += other->ledger[i + 1 - p->pending + j].data != p->packet[j];
                }
                return;
            }
            e->decoded++;
            // Only the external observer can compare a decision to the wire.
            unsigned i = 0;
            while (i < other->written && fabs(other->ledger[i].end - end) > 20)
                i++;
            if (i == other->written)
                e->phantom++;
            else
                e->wrong += other->ledger[i].data != byte;
        }
        return;
    }
    Pulse p = detect(&e->front, e->detector, input, rx);
    if (p.end > p.start)
        edge(&e->serial, e->clock, p);
}

static bool finished(const Endpoint *e) {
    return e->walker ? e->walker->done : e->cart && isinf(e->next);
}

void simulate(Endpoint *a, Endpoint *b, double until) {
    double now = 0;
    for (;;) {
        service(a, now);
        service(b, now);
        if (now == until || (finished(a) && finished(b)))
            return;
        double end = fmin(until, fmin(boundary_at(a, now), boundary_at(b, now)));
        // A previously idle receiver could see a new edge inside this
        // segment. Stop before even the fastest such frame can finish.
        end = fmin(end, now + 9e6 / fmax(a->clock.baud, b->clock.baud));
        assert(end > now && "An endpoint scheduled an event in the past");
        expose(a, b, now, end);
        expose(b, a, now, end);
        now = end;
    }
}
