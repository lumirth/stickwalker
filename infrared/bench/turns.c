#include "pair.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Programmed light on a hypothetical 3/16 Stick at the same baud.
// Preserve actual clock phases, scheduling and outcomes on the originals.
static double tail(const Sent *s) {
    double bit = (s->end - s->start) / (10 * s->count);
    unsigned blank = 1;
    uint8_t last = s->wire[s->count - 1];
    for (unsigned mask = 0x80; mask && (last & mask); mask >>= 1)
        blank++;
    return (1 + blank - 3. / 16) * bit;
}

// Compare memory on the scale of one character, one header and one
// page. Normalized to a sustained high. No rail coupling is assumed.
typedef struct {
    double at;
    double level[3];
} History;
static const double bytes[] = {1, 8, 136};
static void hold(History *h, double until, double target) {
    assert(until >= h->at);
    for (int j = 0; j < 3; j++)
        h->level[j] +=
            (target - h->level[j]) * -expm1(-(until - h->at) / (bytes[j] * 1e7 / 115200));
    h->at = until;
}

static unsigned light_train(History *h, const Sent *s) {
    unsigned n = 0;
    double bit = (s->end - s->start) / (10 * s->count);
    for (unsigned j = 0; j < s->count; j++)
        for (unsigned b = 0; b < 9; b++)
            if (!((s->wire[j] * 2) & (1u << b))) {
                double t = s->start + (10 * j + b) * bit;
                hold(h, t, 0);
                hold(h, t + 3 * bit / 16, 1);
                n++;
            }
    assert(fabs(s->end - h->at - tail(s)) < 1e-6 &&
           "Count the final stop and every trailing one after the last transmitted pulse");
    return n;
}

static void chronology(const char *name, Trial t, bool ds) {
    Sends log[2] = {0};
    t.history = log;
    Result r = trial(false, name, ds, t, NULL);
    assert(r.complete && !r.retries && "Check original outcomes before using these turn times");
    printf("%s complete %d retries %u\n", name, r.complete, r.retries);
    for (int side = 0; side < (ds ? 1 : 2); side++) {
        History state = {0};
        Sends *local = &log[side], *peer = &log[side ^ 1];
        for (unsigned i = 0; i < local->count; i++) {
            const Sent *s = &local->entries[i];
            unsigned pulses = light_train(&state, s);
            unsigned k = 0;
            while (k < peer->count && peer->entries[k].start < s->start)
                k++;
            const Sent *next = k < peer->count ? &peer->entries[k] : NULL;
            if (next && i + 1 < local->count && next->start >= local->entries[i + 1].start)
                next = NULL;
            printf("%s %d %02x %3u %4u %10.2f %9.2f %6.2f %6.2f", name, side, s->wire[0] ^ 0xaa,
                   s->count, pulses, s->start, s->end - s->start, s->end - s->last_off, tail(s));
            if (next) {
                hold(&state, next->start, 0);
                printf(" %02x %9.2f %9.2f", next->wire[0] ^ 0xaa, next->start - s->end,
                       next->start - s->end + tail(s));
                for (int j = 0; j < 3; j++)
                    printf(" %.5f", state.level[j]);
            }
            if (s->count == 8 && i < 2) {
                printf(" wire ");
                for (unsigned j = 0; j < s->count; j++)
                    printf("%02x", s->wire[j]);
            }
            putchar('\n');
        }
    }
}

void turns(void) {
    puts("scenario side command bytes pulses start duration original_tail 3/16_tail next stop_gap "
         "off_gap (us) residual_1B 8B 136B");
    chronology("trade", facing, false);
    chronology("HGSS", facing, true);
    Trial max = facing;
    max.program_us = 5000;
    chronology("program", max, false);
    chronology("programHGSS", max, true);
    Trial fast = facing;
    fast.ram = true;
    chronology("ram", fast, false);
    Trial t = facing;
    t.stagger = 150;
    chronology("close", t, false);
    t = facing;
    t.drift = .0087;
    chronology("drift", t, false);
}
