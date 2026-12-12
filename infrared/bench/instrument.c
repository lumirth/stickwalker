#include "instrument.h"
#include "stream.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void reset_search(Scope *p) {
    locate(&p->placement, p->scene.period);
    p->placement.split = p->scene.split;
    p->placement.tune = p->scene.tune;
    p->placement.one_phase = p->scene.one_phase;
    p->placement.assist = p->scene.assist;
    p->placement.bank = p->scene.bank;
}

Scope *instrument(Scene s, double rate, double gain, double start) {
    Scope *p = calloc(1, sizeof(*p));
    assert(p);
    p->hz = 240 * rate;
    p->change_at = INFINITY;
    p->release = start;
    p->next = start + s.period / p->hz;
    p->scene = s;
    p->board = specimen(s.unit);
    p->node = (ReferenceNode){.volts = p->board.diode.supply, .high = true};
    if (s.pull_up_kohm)
        p->board.pull_up_kohm = s.pull_up_kohm;
    assert(s.step || !p->board.physics.tail_us);
    p->board.physics.step = s.step;
    p->board.drive_conductance = s.reset_conductance;
    p->board.threshold += s.mv * .001;
    p->board.physics.hysteresis -= s.mv * .001;
    p->board.background = s.background;
    p->board.diode.sensitivity *= gain / .055;
    reset_search(p);
    listen_begin(&p->rx, s.period, s.contrast, s.motion);
    p->rx.valley = s.valley;
    return p;
}
void sending(Scope *p, Emitter tx, double start, const uint8_t *wire, unsigned n) {
    // Counterfactual shadow or board load changing with the first long send.
    if (n > 1 && !p->turns++)
        p->change_at = start;
    p->local.count = 0;
    tx.intensity = p->scene.echo * .001;
    transmit(&p->local, (Path){1, 1}, tx, start, wire, n);
    p->reflection = (Ray){&p->local, 0};
}

int sample_scope(Scope *p, Span x, bool tx) {
    p->sending |= tx;
    bool done = x.end == p->next;
    if (x.from || x.to) {
        x.start -= p->release;
        x.end -= p->release;
        illuminate(&p->input, x);
    }
    if (!done)
        return G5_LISTEN;
    if (p->release >= p->change_at) {
        p->board.background += p->scene.shift;
        p->change_at = INFINITY;
    }
    // Alternating threshold at the same amplitude as a static unit offset.
    // Preserve the exact nominal level for the following gate.
    double nominal = p->board.threshold;
    unsigned half = p->scene.half_wave ? p->scene.half_wave : 1;
    p->board.threshold += .001 * p->scene.ripple * ((p->gates / half) % 2 ? 1 : -1);
    int code;
    Quiet *cache = &p->rest[(p->gates / half) % 2];
    ReferenceNode x0 = p->node;
    Setting s = p->placement.setting;
    if (!p->input.count && cache->cached && cache->threshold == p->board.threshold &&
        cache->background == p->board.background && cache->setting.up == s.up &&
        cache->setting.pull == s.pull && cache->setting.early == s.early &&
        cache->setting.extra == s.extra && cache->setting.read == s.read &&
        x0.volts == cache->fixed.volts && x0.high == cache->fixed.high &&
        x0.flux == cache->fixed.flux) {
        code = cache->code;
        p->node = cache->fixed;
        p->saturated += p->node.below_zero;
    } else {
        code = observe_bank(&p->node, p->board, &p->input, s, p->hz, p->voltage);
        p->saturated += p->node.below_zero;
        if (!p->input.count && x0.volts == p->node.volts && x0.high == p->node.high &&
            x0.flux == p->node.flux) {
            cache->cached = true;
            cache->fixed = p->node;
            cache->code = code;
            cache->setting = s;
            cache->background = p->board.background;
            cache->threshold = p->board.threshold;
        }
    }
    p->last_code = code;
    p->board.threshold = nominal;
    p->input.count = 0;
    p->release = p->next;
    p->next += p->scene.period / p->hz;
    p->gates++;
    bool own = p->sending;
    p->sending = false;
    p->tx_gates += own;
    if (!p->placement.ready) {
        if (!p->placement.failed)
            answer(&p->placement, code);
        if (p->placement.ready)
            p->ready = p->gates * p->scene.period / p->hz;
        return G5_LISTEN;
    }
    if (own) {
        listen_break(&p->rx);
        // Four consecutive clipped looks, longer than an ordinary flash.
        if (code > 0 && code < 9)
            p->clipped = 0;
        else if (p->scene.adapt && ++p->clipped == 4) {
            reset_search(p);
            p->searches++;
            p->clipped = 0;
        }
        return G5_LISTEN;
    }
    p->clipped = 0;
    // Binary foil. Preserve only the chosen read, mapping its two
    // states to neighboring counts for the same local comparison.
    listen_count(&p->rx, p->scene.binary ? (code >= p->scene.binary ? 5 : 4) : code);
    if (!p->rx.sealed)
        return G5_LISTEN;
    assert(!p->pending && "Finish the previous train before publishing the next");
    p->pending = p->rx.sealed;
    for (unsigned i = 0; i < p->pending; i++)
        p->packet[i] = p->rx.bytes[i];
    return p->packet[p->pending - 1];
}
