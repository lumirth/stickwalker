#include "peer.h"
#include <assert.h>
#include <math.h>

// SCI3 table 14.11. An unread character survives an overrun. A framing
// error without overrun transfers RDR but does not set RDRF.
void latch(Serial *s, double now) {
    if (!s->active || now < s->stop)
        return;
    s->active = false;
    if (s->bad_stop) {
        s->framing = true;
        s->errors++;
    }
    if (s->full) {
        s->overrun = true;
        s->overruns++;
    } else {
        s->data = s->shift;
        s->full = !s->bad_stop;
        s->bytes += s->full;
    }
}

int read_data(Serial *s) {
    int value = s->full ? s->data : -1;
    s->full = s->overrun = s->framing = false;
    return value;
}

// H8 SPCR inverts RXD. Preserve short pulses (§14.6.2). Quantizing start
// recognition to the SCI3 basic clock is an alternative timing hypothesis.
void edge(Serial *s, Clock clock, Pulse pulse) {
    assert(clock.baud > 0 && pulse.end > pulse.start);
    double bit = 1e6 / clock.baud, t = pulse.start;
    latch(s, t);
    if (s->framing || s->overrun)
        return;
    if (!s->active && clock.sample16) {
        double tick = bit / 16;
        t = clock.phase + ceil((t - clock.phase) / tick) * tick;
    }
    if (!s->active) {
        s->start = t;
        s->stop = t + 9.5 * bit;
        s->shift = 0xff;
        s->bad_stop = false;
        s->active = true;
    } else {
        long slot = lround((t - s->start) / bit);
        if (slot >= 1 && slot <= 8)
            s->shift &= ~(1u << (slot - 1));
        if (slot == 9)
            s->bad_stop = true;
    }
}
