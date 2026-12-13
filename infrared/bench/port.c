#include "port.h"
#include "session.h"
#include "stroll.h"
#include <assert.h>
#include <math.h>
#include <stdlib.h>

struct Port {
    Endpoint *stick, *remote;
    Cartridge cartridge;
    HgssJob job;
    Walker original;
    double now, echo;
    ReferenceNode node;
    Board board;
    Load bias;
    Light in;
    unsigned trains;
};

static void illuminate_pad(void *pin, Span span) {
    Port *p = pin;
    // The same accumulated charge survives the change of speaker.
    if (p->echo) {
        Span outbound = incident(&p->stick->signal, &(Ray){0}, span.start, span.end);
        span.from += p->echo * outbound.from;
        span.to += p->echo * outbound.to;
    }
    p->in.count = p->node.span = 0;
    if (span.from || span.to)
        illuminate(&p->in, span);
    if (p->board.physics.step)
        evolve(&p->node, p->board, &p->in, p->bias, span.end);
    else
        linear(&p->node, p->board, &p->in, p->bias, span.end);
}

Port *port_new(double pf, double pull, double falling, double rising, double current, unsigned mode,
               double cm, double strength) {
    Port *p = calloc(1, sizeof(*p));
    assert(p);
    p->board = specimen(0);
    p->board.diode.fixed_pf = pf;
    p->board.pull_kohm = p->board.pull_up_kohm = pull;
    p->board.threshold = 3.3 * falling;
    p->board.physics.hysteresis = (rising - falling) * 3.3;
    p->board.background = current;
    p->board.physics.step = 0;
    p->stick = station(koi6002ae, 0);
    p->stick->pin = p;
    p->stick->illuminate_pin = illuminate_pad;
    p->stick->part.tx.intensity = 8;
    p->echo = .2;
    p->remote = station(mode ? koi6713bt : koi6002ae, 0);
    p->remote->part.tx.intensity *= strength;
    p->remote->path = p->stick->path = (Path){cm, 1};
    if (mode) {
        console_data(&p->job, 0x5317eac3, true);
        p->job.mode = mode;
        p->cartridge = (Cartridge){.period = 4000,
                                   .pause = 1000,
                                   .spi_byte = 4,
                                   .processing = 80,
                                   .write_gap = 100,
                                   .game = {.job = &p->job, .token = 0x576ffed1}};
        p->remote->cart = &p->cartridge;
        p->remote->next = p->cartridge.period;
    } else {
        provision(&p->original, 44, WALKER_SSU);
        p->original.storage.program = 5000 * GRID_PER_US;
        p->original.image[0x8f00 + 140 + 16] = 108;
        p->original.state.dailySteps = 101;
        p->original.state.hourSteps = 11;
        p->remote->walker = &p->original;
    }
    return p;
}

void port_free(Port *p) {
    free(p->stick);
    free(p->remote);
    free(p);
}

static void advance_to(Port *p, uint64_t ticks) {
    double end = ticks / 240.;
    if (end != p->now)
        advance_pair(p->stick, p->remote, p->now, end);
    p->now = end;
}

bool port_step(Port *p, uint64_t ticks, unsigned pin) {
    advance_to(p, ticks);
    p->bias = pad_load(p->board, pin);
    return p->node.high;
}

void port_send(Port *p, uint64_t ticks, const uint32_t *words, unsigned count) {
    advance_to(p, ticks);
    Endpoint *s = p->stick;
    assert(p->now >= s->tx_end && count);
    s->output.count = s->signal.next = 0;
    double t = s->tx_start = p->now;
    double peak = irradiance(s->path, s->part.tx.intensity);
    // Consume the two RMT levels and both durations. No 8N1 or baud
    // assumption on this path. The other endpoint owns its own clock.
    for (unsigned i = 0; i < 2 * count; ++i) {
        unsigned half = words[i / 2] >> (16 * (i % 2));
        unsigned duration = half & 32767;
        if (!duration)
            break;
        double next = t + duration / 80.;
        if (half & 32768)
            illuminate(&s->output, (Span){t, next, peak, peak});
        t = next;
    }
    s->tx_end = t;
    p->trains++;
}

unsigned port_result(Port *p) {
    // Poll through the final receipt even after the Stick releases G5.
    advance_pair(p->stick, p->remote, p->now, p->now + 100000);
    p->now += 100000;
    return p->remote->cart ? p->cartridge.game.result
                           : (p->original.done ? (p->original.state.irResult ? 1 : 15) : 0);
}
unsigned port_sent(Port *p) {
    return p->remote->sent;
}
unsigned port_received(Port *p) {
    return p->remote->received;
}
