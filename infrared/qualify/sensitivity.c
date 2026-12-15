// Measure the deployed decision functions one train at a time. The rig
// has a clock and a source. The only answer the sampler gets is one bit.
#include "draw.h"
#include "receiver.h"
#include "train.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool step(void *context, uint64_t tick, unsigned pin) {
    Source *s = context;
    resolve(s->responses, &s->pad);
    pad_until(&s->pad, &s->light, tick / 240.);
    return pad_load_at(&s->pad, pin);
}

static unsigned sample(void *context, const Program *p) {
    Source *s = context;
    return read_pin(s->responses, &s->pad, &s->light, p);
}

Sampler setup(Source *source, Timing cost) {
    return (Sampler){.price = price[cost],
                     .pin = source,
                     .step = step,
                     .sample = source->responses ? sample : NULL};
}

TrainScore send_train(Sampler *s, const Receiver *rx, Emitter tx, unsigned delay,
                      const uint8_t *input, unsigned size) {
    Source *d = s->pin;
    d->light.count = d->pad.state.span = 0;
    Transmission t = transmit(&d->light, (Path){5, 1}, tx, (s->tick + delay) / 240., input, size);
    uint8_t wire[PW_IR_CAPACITY];
    int n = rx->period ? listen_radio(s, rx, 38000, wire) : 0;
    bool correct = n == (int)size && !memcmp(input, wire, size);
    TrainScore result = {.bytes = n, .complete = d->pad.state.time >= t.end, .correct = correct};
    if (n == (int)size)
        for (unsigned i = 0; i < size; ++i) {
            // Zero is light on this wire. Count isolated losses separately
            // from insertions when the full set of starts survived.
            result.lost += __builtin_popcount(wire[i] & ~input[i]);
            result.extra += __builtin_popcount(input[i] & ~wire[i]);
        }
    // Even a failed trial leaves a real source and an electrical history.
    if (!result.complete) {
        s->tick = (uint64_t)((t.end + 400) * 240);
        step(d, s->tick, s->pin_load);
    }
    return result;
}

Emitter walker(double peak) {
    Emitter tx = koi6002ae.tx;
    tx.intensity = peak * .025; // µW/cm² at 5 cm
    return tx;
}

const uint8_t examples[8] = {0x00, 0xff, 0x56, 0xc5, 0xaa, 0x00, 0xff, 0x33};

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
                bool aim = ir_aim(&r, IR_REPLY, ask, &s);
                Exposure e = r.gate;
                printf("%c,%s,%g,%u,%u,%u,%u,%u,%d,%d,%d,%d,%u,%u", 'A' + dev, timing[c],
                       currents[k], s.calls, r.period, e.start, e.middle, e.finish, e.stride,
                       e.before, e.during, e.after, r.quiet, r.spread);
                unsigned phases = deep && aim ? r.period : 1;
                for (unsigned power = 0; power < 4; power++) {
                    unsigned good = 0;
                    if (aim)
                        for (unsigned p = 0; p < phases; p++) {
                            TrainScore v = send_train(&s, &r, walker(powers[power]), 12000 + p,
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

void payload(uint8_t bytes[136], unsigned seed) {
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
                        if (!ir_aim(&r, IR_REPLY, ask, &s))
                            continue;
                        aimed++;
                        TrainScore v =
                            send_train(&s, &r, walker(peak), 600000 + (103 * j) % r.period, bytes,
                                       sizeof(bytes));
                        complete += v.complete;
                        ok += v.correct;
                        bad += v.bytes > 0 && !v.correct;
                    }
                    printf("%c,%.1f,%.3f,%.0f,%.1f,%.1f,%u,%u,%u,%u,%u\n", 'A' + dev,
                           scenes[scene].base, scenes[scene].ripple, scenes[scene].hz, extent, peak,
                           rows, aimed, complete, ok, bad);
                }
}

void diversity(unsigned first, unsigned count, const char *cost, double noise_mv, bool lumped) {
    // Equal optical power links the ambient and modulated currents at a
    // given sensitivity. Coordinates probe the set, without population weights.
    Timing c = schedule_for(cost);
    puts("trial,base,peak,pf,pull,up,trip,gain,price,calls,period,early,middle,late,stride,before,"
         "during,after,q,spread,trigger,words,out,correct,lost,extra,source,width,baud");
    for (unsigned i = first; i < first + count; ++i) {
        Source d = {.pad = {.board = assembly(i), .model = lumped ? LUMPED : JUNCTION}};
        Board *b = &d.pad.board;
        double base = (double[]){0, 20, 60, 100, 230, 490}[(unsigned)(6 * radical(i, 13))];
        b->background = base * b->diode.sensitivity + .003;
        d.pad.environment = (Disturbance){.ripple_ua = base * b->diode.sensitivity *
                                                       (radical(i, 19) < .5 ? .05 : .0),
                                          .phase = 6.283185307 * draw_unit(i, DRAW_PHASE),
                                          .hz = draw_unit(i, DRAW_HZ) < .5 ? 100 : 120,
                                          .trip_mv = noise_mv,
                                          .seed = 0x58762381 ^ i};
        unsigned source = (unsigned)(3 * draw_unit(i, DRAW_PART));
        Part part = (Part[]){koi6002a, koi6002ae, koi6713bt}[source];
        int width = (int)(3 * draw_unit(i, DRAW_WIDTH)) - 1;
        if (width)
            pulse_limit(&part, width);
        double drift = .0174 * (radical(i, 17) - .5);
        part.tx.baud *= (1 + drift) / (1 - drift);
        uint8_t bytes[136];
        payload(bytes, i);
        d.responses = responses(&d.pad, 240);
        Sampler s = setup(&d, c);
        s.phase = (i * 0x9e3779b9u) % 3;
        Receiver r = {0};
        ir_aim(&r, IR_REPLY, ask, &s);
        Exposure e = r.gate;
        // Hold calibration, electrical memory, launch phase and ambient
        // waveform fixed as the peer's radiant intensity changes. In
        // particular a missed trigger mustn't move the next light source.
        const double levels[] = {144, 36, 24, 18, 12, 9, 6, 4.5};
        Pad start = d.pad;
        Sampler ready = s;
        for (unsigned power = 0; power < sizeof(levels) / sizeof(*levels); power++) {
            d.pad = start;
            s = ready;
            double peak = levels[power];
            part.tx.intensity = peak * .025;
            TrainScore v =
                send_train(&s, &r, part.tx, 24000 + (101 * i) % 310, bytes, sizeof(bytes));
            printf("%u,%g,%g,%.3f,%.3f,%.3f,%.5f,%.4f,%s,%u,%u,%d,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,%d,"
                   "%d,%u,%u,%s,%d,%.2f\n",
                   i, base, peak, b->diode.fixed_pf, b->pull_kohm, b->pull_up_kohm, b->threshold,
                   b->diode.sensitivity, cost, s.calls, r.period, e.start, e.middle, e.finish,
                   e.stride, e.before, e.during, e.after, r.quiet, r.spread, s.trigger, s.words,
                   v.bytes, v.correct, v.lost, v.extra, (const char *[]){"A", "AE", "BT"}[source],
                   width, part.tx.baud);
        }
        free(d.responses);
    }
}
