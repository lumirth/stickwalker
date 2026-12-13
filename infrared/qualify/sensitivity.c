#include "peer.h"
#include "sampler.h"
#include "voltage.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    Light light;
    Board board;
    ReferenceNode node;
    unsigned load;
} Diode;

static bool step(void *context, uint64_t ticks, unsigned pin) {
    Diode *d = context;
    Load load = pad_load(d->board, d->load);
    if (d->board.physics.step)
        evolve(&d->node, d->board, &d->light, load, ticks / 240.);
    else
        linear(&d->node, d->board, &d->light, load, ticks / 240.);
    d->load = pin;
    return d->node.high;
}

static unsigned trial(Sampler *s, const Receiver *rx, Diode *d, Emitter tx, unsigned phase,
                      const uint8_t *input, unsigned size) {
    d->light.count = d->node.span = 0;
    transmit(&d->light, (Path){5, 1}, tx, (s->tick + 12000 + phase) / 240., input, size);
    uint8_t wire[PW_IR_CAPACITY];
    Receiver copy = *rx;
    int n = listen_radio(s, &copy, 18000, wire);
    return n == (int)size && !memcmp(input, wire, size);
}

void sensitivity(bool deep) {
    static const Price prices[] = {
        {1, 1, 1, IMMEDIATE},   {2, 2, 2, IMMEDIATE},    {1, 9, 3, SYNCHRONOUS},
        {1, 6, 3, SYNCHRONOUS}, {1, 12, 3, SYNCHRONOUS}, {2, 12, 4, SYNCHRONOUS},
        {1, 9, 3, POSTED},
    };
    static const double currents[] = {0, .3, 1, 4, 8, 12, 16, 22, 27, 36, 45};
    static const double powers[] = {144, 36, 18, 9};
    printf("unit,cost,uA,calls,period,early,middle,late,before,during,after,q,spread,p144,p36,p18,"
           "p9,total\n");
    for (int dev = 0; dev < 4; dev++) {
        for (unsigned c = 0; c < sizeof(prices) / sizeof(*prices); c++) {
            for (unsigned k = 0; k < sizeof(currents) / sizeof(*currents); k++) {
                double bg = currents[k];
                Diode d = {.board = specimen(dev)};
                d.board.physics.step = 0;
                d.board.background = bg;
                Sampler s = {.price = prices[c], .pin = &d, .step = step};
                Receiver r = {0};
                bool aim = ir_aim(&r, ask, &s);
                Exposure e = r.gate;
                printf("%c,%u,%g,%u,%u,%u,%u,%u,%d,%d,%d,%u,%u", 'A' + dev, c, bg, s.calls,
                       r.period, e.start, e.middle, e.finish, e.before, e.during, e.after, r.quiet,
                       r.spread);
                unsigned phases = deep ? r.period : 1;
                for (unsigned power = 0; power < 4; power++) {
                    Emitter tx = koi6002ae.tx;
                    tx.intensity = powers[power] * .025;
                    unsigned good = 0;
                    if (aim)
                        for (unsigned p = 0; p < phases; p++) {
                            uint8_t bytes[8] = {0x00, 0xff, 0x56, 0xc5, 0xaa, 0x00, 0xff, 0x33};
                            good += trial(&s, &r, &d, tx, p, bytes, deep ? 1 : sizeof(bytes));
                        }
                    printf(",%u", good);
                }
                printf(",%u\n", phases);
            }
        }
    }
}
