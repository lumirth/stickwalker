// Measure the deployed decision functions one train at a time. The rig
// has a clock and a source. The only answer the sampler gets is one bit.
#include "pad.h"
#include "peer.h"
#include "receiver.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    Pad pad;
    Light light;
} Source;

static bool step(void *context, uint64_t tick, unsigned pin) {
    Source *s = context;
    pad_until(&s->pad, &s->light, tick / 240.);
    return pad_load_at(&s->pad, pin);
}

static Sampler setup(Source *source, Timing cost) {
    return (Sampler){.price = price[cost], .pin = source, .step = step};
}

typedef struct {
    int bytes;
    bool complete, correct;
} Result;

static Result send_train(Sampler *s, const Receiver *rx, Emitter tx, unsigned delay,
                         const uint8_t *input, unsigned size) {
    Source *d = s->pin;
    d->light.count = d->pad.state.span = 0;
    Transmission t = transmit(&d->light, (Path){5, 1}, tx, (s->tick + delay) / 240., input, size);
    uint8_t wire[PW_IR_CAPACITY];
    int n = rx->period ? listen_radio(s, rx, 38000, wire) : 0;
    bool correct = n == (int)size && !memcmp(input, wire, size);
    Result result = {n, d->pad.state.time >= t.end, correct};
    // Even a failed trial leaves a real source and an electrical history.
    if (!result.complete) {
        s->tick = (uint64_t)((t.end + 400) * 240);
        step(d, s->tick, s->pin_load);
    }
    return result;
}

static Emitter walker(double peak) {
    Emitter tx = koi6002ae.tx;
    tx.intensity = peak * .025; // µW/cm² at 5 cm
    return tx;
}

static const uint8_t examples[] = {0x00, 0xff, 0x56, 0xc5, 0xaa, 0x00, 0xff, 0x33};

static void check_turn(void) {
    // A long reply can span half a lighting period. The feedback loop
    // must be free to walk off the rail without declaring a packet.
    for (int j = -8; j <= 8; j++) {
        Source d = {.pad.board = specimen(0)};
        d.pad.environment = (Disturbance){.trip_mv = 1., .seed = 0x93921};
        d.pad.board.diode.sensitivity = .035;
        d.pad.board.background = 3.975;
        Sampler s = setup(&d, FAST);
        Receiver r;
        assert(ir_aim(&r, ask, &s));
        d.pad.board.background += .1 * j;
        s.tick += 11806 * 240;
        Result v = send_train(&s, &r, walker(36), 1250 * 240, examples, sizeof(examples));
        if (!v.correct) {
            fprintf(stderr, "turn %.3f: first=%u words=%u result=%d\n", d.pad.board.background,
                    s.trigger, s.words, v.bytes);
            for (int k = 0; k < 64; k++)
                fprintf(stderr, "%d", s.ring[k] >> 12);
            fputc('\n', stderr);
        }
        assert(v.correct && "Wait for the answer while recovering from changed ambient light");
    }
}

void check_radio(void) {
    check_turn();
    for (int unit = 0; unit < 4; ++unit) {
        Source d = {.pad.board = specimen(unit)};
        Sampler s = setup(&d, APB);
        Receiver rx;
        assert(ir_aim(&rx, ask, &s) && "Calibrate the actual G5 specimen");
        for (int j = 0; j < 3; ++j) {
            d.pad.board.background = (double[]){.3, 22, 1}[j];
            ir_refresh(&rx, ask, &s);
            // Delay long enough to overwrite the ring in pre-roll. Losing
            // the first index to a delay clamp would terminate before light.
            Result v = send_train(&s, &rx, walker(36), j == 0 ? 30000 * 240u : 24000u, examples,
                                  sizeof(examples));
            assert(v.correct &&
                   "Preserve the trigger and all bytes across long pre-roll and lighting changes");
        }
    }
    puts("Deployed calibration and reader followed four curved circuits across ring wrap and "
         "changes in illumination.");
}

void sensitivity(bool deep) {
    static const double currents[] = {0, .3, 1, 4, 8, 12, 16, 22, 27, 36, 45};
    static const double powers[] = {144, 36, 18, 9};
    puts("unit,cost,uA,calls,period,early,middle,late,stride,before,during,after,q,spread,p144,p36,"
         "p18,p9,phases");
    for (int dev = 0; dev < 4; dev++) {
        for (unsigned c = 0; c < TIMINGS; c++) {
            for (unsigned k = 0; k < sizeof(currents) / sizeof(*currents); k++) {
                Source d = {.pad = {.board = specimen(dev), .model = LUMPED}};
                d.pad.board.background = currents[k];
                Sampler s = setup(&d, c);
                Receiver r = {0};
                bool aim = ir_aim(&r, ask, &s);
                Exposure e = r.gate;
                printf("%c,%s,%g,%u,%u,%u,%u,%u,%d,%d,%d,%d,%u,%u", 'A' + dev, timing[c],
                       currents[k], s.calls, r.period, e.start, e.middle, e.finish, e.stride,
                       e.before, e.during, e.after, r.quiet, r.spread);
                unsigned phases = deep && aim ? r.period : 1;
                for (unsigned power = 0; power < 4; power++) {
                    unsigned good = 0;
                    if (aim)
                        for (unsigned p = 0; p < phases; p++) {
                            Result v = send_train(&s, &r, walker(powers[power]), 12000 + p,
                                                  examples, deep ? 1 : sizeof(examples));
                            good += v.correct;
                        }
                    printf(",%u", good);
                }
                printf(",%u\n", phases);
            }
        }
    }
}

static void payload(uint8_t bytes[136], unsigned seed) {
    // Runs of FF leave a full byte time between flashes. Runs of 00
    // exercise adjacent zeros. Finish with mixed transitions.
    for (unsigned j = 0; j < 136; ++j)
        bytes[j] = j < 9 ? 255 : j < 15 ? 0 : (seed + 131 * j) * 77;
}

void stability(void) {
    static const struct {
        double base, ripple, hz;
    } scenes[] = {
        {.3, 0, 0},   {.3, .03, 120}, {3, .1, 120},     {10, .4, 100},     {22, 0, 0},
        {22, 1, 120}, {27, 2, 100},   {1, .008, 20000}, {1, .008, 200000},
    };
    uint8_t bytes[136];
    payload(bytes, 83);
    puts("unit,base,ripple,hz,mV,peak,rows,aimed,complete,correct,wrong");
    for (int dev = 0; dev < 4; dev++)
        for (unsigned scene = 0; scene < sizeof(scenes) / sizeof(*scenes); scene++)
            for (unsigned z = 0; z < 3; z++)
                for (unsigned m = 0; m < 3; m++) {
                    unsigned aimed = 0, complete = 0, ok = 0, bad = 0;
                    double extent = (double[]){0, .5, 2}[z], peak = (double[]){144, 36, 18}[m];
                    unsigned rows = 7;
                    for (unsigned j = 0; j < rows; j++) {
                        Source d = {.pad = {.board = specimen(dev), .model = LUMPED}};
                        d.pad.board.background = scenes[scene].base;
                        d.pad.board.threshold += .001 * ((int)j - 3);
                        d.pad.environment = (Disturbance){.ripple_ua = scenes[scene].ripple,
                                                          .hz = scenes[scene].hz,
                                                          .trip_mv = extent,
                                                          .seed = 0x523a761f + j * 37263};
                        Sampler s = setup(&d, APB);
                        Receiver r;
                        if (!ir_aim(&r, ask, &s))
                            continue;
                        aimed++;
                        Result v = send_train(&s, &r, walker(peak), 600000 + (103 * j) % r.period,
                                              bytes, sizeof(bytes));
                        complete += v.complete;
                        ok += v.correct;
                        bad += v.bytes > 0 && !v.correct;
                    }
                    printf("%c,%.1f,%.3f,%.0f,%.1f,%.1f,%u,%u,%u,%u,%u\n", 'A' + dev,
                           scenes[scene].base, scenes[scene].ripple, scenes[scene].hz, extent, peak,
                           rows, aimed, complete, ok, bad);
                }
}

static double radical(unsigned n, unsigned p) {
    double result = 0, scale = 1.;
    while (n) {
        scale /= p;
        result += (n % p) * scale;
        n /= p;
    }
    return result;
}

void diversity(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped) {
    // Equal optical power links the ambient and modulated currents at a
    // given sensitivity. Coordinates probe the set, without population weights.
    Timing c = APB;
    while (c < TIMINGS && strcmp(cost, timing[c]))
        c++;
    assert(c < TIMINGS);
    puts("trial,base,peak,pf,pull,up,trip,gain,price,calls,period,early,middle,late,stride,before,"
         "during,after,q,spread,trigger,words,out,correct");
    for (unsigned i = first; i < first + count; ++i) {
        Source d = {.pad = {.board = specimen(0), .model = lumped ? LUMPED : JUNCTION}};
        Board *b = &d.pad.board;
        b->diode.fixed_pf = 2 + 4 * radical(i, 2);
        b->pull_kohm = 32 + 26 * radical(i, 3);
        b->pull_up_kohm = 32 + 26 * radical(i, 5);
        b->threshold = 1.15 + .74 * radical(i, 7);
        b->physics.hysteresis = .2;
        b->diode.sensitivity = .03 + .03 * radical(i, 11);
        double base = (double[]){0, 20, 60, 100, 230, 490}[(unsigned)(6 * radical(i, 13))];
        b->background = base * b->diode.sensitivity + .003;
        d.pad.environment = (Disturbance){.ripple_ua = base * b->diode.sensitivity *
                                                       (radical(i, 19) < .5 ? .05 : .0),
                                          .hz = 120,
                                          .trip_mv = noise_mv,
                                          .seed = 0x58762381 ^ i};
        uint8_t bytes[136];
        payload(bytes, i);
        Sampler s = setup(&d, c);
        Receiver r = {0};
        ir_aim(&r, ask, &s);
        Exposure e = r.gate;
        for (int power = 0; power < 3; power++) {
            double peak = (double[]){144, 36, 18}[power];
            Emitter tx = walker(peak);
            tx.baud *= 1 + (radical(i, 17) - .5) * .0174;
            Result v = send_train(&s, &r, tx, 24000 + (101 * i) % 310, bytes, sizeof(bytes));
            printf("%u,%g,%g,%.3f,%.3f,%.3f,%.5f,%.4f,%s,%u,%u,%d,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,%d,"
                   "%d\n",
                   i, base, peak, b->diode.fixed_pf, b->pull_kohm, b->pull_up_kohm, b->threshold,
                   b->diode.sensitivity, cost, s.calls, r.period, e.start, e.middle, e.finish,
                   e.stride, e.before, e.during, e.after, r.quiet, r.spread, s.trigger, s.words,
                   v.bytes, v.correct);
        }
    }
}
