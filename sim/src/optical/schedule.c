// Feed the native sampler the same independent eight input bits per
// bank as the LX7. Compare pin changes, read times and SRAM separately.
#include "sampler.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const uint8_t *input;
    unsigned *events;
    unsigned load, n, count, capacity;
} Script;

static void push(Script *s, uint64_t tick, unsigned flags) {
    if (s->n >= s->capacity || tick >= (1u << 28))
        abort();
    s->events[s->n++] = 16 * tick + flags;
}

static bool change(void *context, uint64_t tick, unsigned pin) {
    Script *s = context;
    if (pin != s->load) {
        s->load = pin;
        push(s, tick, pin);
    }
    return false;
}

static unsigned sample(void *context, const Program *p) {
    Script *s = context;
    const Block *b = &p->block;
    for (unsigned i = 0; i < PIN_WRITES; ++i)
        change(s, p->start + b->t[i], b->pin[i]);
    for (unsigned i = 0; i < PIN_READS; ++i)
        push(s, p->start + b->t[PIN_WRITES] + i * b->stride, 8 | s->load);
    if (s->count >= IR_RING)
        abort();
    return s->input[s->count++];
}

unsigned g5_schedule(const unsigned gate[7], unsigned issue, unsigned mmio, unsigned phase,
                     const uint8_t *input, unsigned *events, unsigned capacity, uint16_t *words,
                     unsigned wait, unsigned status[3]) {
    Script script = {.input = input, .events = events, .capacity = capacity};
    Sampler s = {.price = {issue, mmio, 3, 5, INDEPENDENT},
                 .pin = &script,
                 .step = change,
                 .sample = sample,
                 .phase = phase};
    Receiver r = {.gate = {gate[0], gate[1], gate[2], gate[3], gate[4], gate[5], gate[6]},
                  .min_after = 1,
                  .max_after = gate[5] + 4};
    uint8_t wire[PW_IR_CAPACITY];
    if (!wait) {
        ask(&s, r.gate, words);
        s.words = IR_CAL;
        s.trigger = INT32_MAX;
    } else {
        listen_radio(&s, &r, wait, wire);
        if (s.words > IR_RING)
            abort();
        memcpy(words, s.ring, s.words * sizeof(*words));
    }
    assert(script.count == s.words);
    status[0] = s.trigger;
    status[1] = s.words;
    status[2] = s.tick;
    return script.n;
}
