// Measure the deployed decision functions one train at a time. The rig
// has a clock and a source. The only answer the sampler gets is one bit.
#include "../../main/infrared/bus_phase.h"
#include "pad.h"
#include "peer.h"
#include "receiver.h"
#include "draw.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Pad pad;
    Light light;
    Responses *responses;
} Source;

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

static Sampler setup(Source *source, Timing cost) {
    return (Sampler){.price = price[cost], .pin = source, .step = step,
                     .sample = source->responses ? sample : NULL};
}

typedef struct {
    int bytes;
    bool complete, correct;
    unsigned lost, extra;
} TrainScore;

static TrainScore send_train(Sampler *s, const Receiver *rx, Emitter tx, unsigned delay,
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
        assert(ir_aim(&r, IR_REPLY, ask, &s));
        d.pad.board.background += .1 * j;
        s.tick += 11806 * 240;
        TrainScore v = send_train(&s, &r, walker(36), 1250 * 240, examples, sizeof(examples));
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

// These two edges produce the same quiet count. A change in ambient
// current requires opposite changes to the final delay. Start waiting
// with the old calibration so this exercises tracking inside one train.
static void check_tracking(void) {
    Board b = specimen(0);
    b.diode.fixed_pf = 5;
    b.pull_kohm = 35;
    b.pull_up_kohm = 48;
    b.threshold = 1.47;
    b.physics.hysteresis = .2;
    b.diode.sensitivity = .038;
    int edges = 0;
    double base[] = {2, 18};
    for (unsigned i = 0; i < 2; ++i) {
        Source d = {.pad = {.board = b, .model = LUMPED}};
        d.pad.board.background = base[i];
        Sampler s = setup(&d, APB);
        Receiver rx;
        assert(ir_aim(&rx, IR_REPLY, ask, &s));
        edges |= ir_direction(rx.gate) > 0 ? 1 : 2;
        for (int change = -1; change <= 1; ++change) {
            d.pad.board.background = base[i] + .35 * change;
            TrainScore v = send_train(&s, &rx, walker(36), 800 * 240, examples, sizeof(examples));
            assert(v.correct && "Track quiet in the correct direction before declaring a flash");
        }
    }
    assert(edges == 3 && "Choose specimens that exercise both rising and falling crossings");
}

// A longer delay is available on a free discharge. Use its full
// useful range while waiting for a player moving in or out of shade.
// The large negative displacement must still leave room for the payload.
static void check_shadow(void) {
    uint8_t bytes[PW_IR_CAPACITY];
    for (unsigned i = 0; i < sizeof(bytes); ++i)
        bytes[i] = (uint8_t)(i * 173);
    for (int i = 8; i <= 18; i++)
        for (int direction = -1; direction <= 1; direction += 2) {
            Source d = {.pad.board = specimen(0)};
            d.pad.board.background = i;
            Sampler s = setup(&d, GRID);
            Receiver r;
            assert(ir_aim(&r, IR_REPLY, ask, &s));
            d.pad.board.background += 3 * direction;
            TrainScore v = send_train(&s, &r, walker(36), 2400 * 240, bytes, sizeof(bytes));
            assert(v.correct &&
                   "Track the changing background to the first flash and retain a whole reply");
        }
}

static void check_headroom(void) {
    // Across a long send the lamp can move from trough to crest. Leave
    // the pin alone for 5 ms and answer after a further 5 ms page write.
    // The dry interval can consume adjustment even on a steep slope.
    for (unsigned i = 0; i < 8; ++i) {
        Source d = {.pad.board = specimen(0)};
        d.pad.board.diode.sensitivity = .035;
        d.pad.board.physics.hysteresis = 0;
        d.pad.board.background = 3.675;
        d.pad.environment = (Disturbance){
            .ripple_ua = .4, .hz = 120, .phase = i * .785398, .trip_mv = 1., .seed = 0x172135 + i};
        Sampler s = setup(&d, APB);
        Receiver rx;
        assert(ir_aim(&rx, IR_REPLY, ask, &s));
        s.tick += 1200000;
        TrainScore v = send_train(&s, &rx, walker(36), 5000 * 240, examples, sizeof(examples));
        assert(v.correct && "Keep room to advance the reads when the ambient current rises");
    }
}

// At this supply, 55 kΩ sources ~26 µA at the falling threshold.
// A 28 µA background nearly cancels it. The last part of discharge
// with the pull disconnected is more than ten times as steep.
static void check_balance(void) {
    for (unsigned i = 0; i < 2; i++) {
        Source d = {.pad.board = specimen(0)};
        Board *b = &d.pad.board;
        b->diode.fixed_pf = 2.5;
        b->diode.sensitivity = .057;
        b->threshold = 1.88;
        b->physics.hysteresis = .2;
        b->pull_up_kohm = 55;
        b->background = 28;
        d.pad.environment = (Disturbance){.trip_mv = 2., .seed = 0x780e5519};
        Sampler s = setup(&d, i ? BUSY : APB);
        Receiver rx;
        assert(ir_aim(&rx, IR_REPLY, ask, &s) && "Place a read even when illumination drives the crossing");
        for (int k = 0; k < 4; ++k) {
            TrainScore v = send_train(&s, &rx, walker(36), 240000 + k * 70, examples, sizeof(examples));
            assert(v.correct &&
                   "Keep the slope or read spacing large enough to reject quiet motion");
        }
    }
}

static void check_marks(void) {
    // Build words directly at 300 cycles per gate. Two one-count dips
    // can represent a single split flash. A lone dip is possible too.
    // The previous and following starts both reach depth two.
    uint16_t ring[IR_RING];
    for (unsigned i = 0; i < IR_RING; ++i)
        ring[i] = (5 << 12) | ((300 * i) & IR_STAMP);
    Receiver r = {.period = 300};
    uint8_t out[PW_IR_CAPACITY];
    ring[18] -= 2 << 12;
    ring[25] -= 1 << 12;
    ring[26] -= 1 << 12;
    ring[46] -= 1 << 12;
    ring[87] -= 2 << 12;
    assert(ir_decode(&r, ring, 21, 140, out) == 2 && out[0] == 0xf6 && out[1] == 0xff &&
           "Use quiet intervals across the burst to recognize shallow flashes");
    // The last possible data flash and the new start must still
    // leave room for the entire dark stop slot.
    ring[87] += 2 << 12;
    ring[75] -= 2 << 12;
    ring[85] -= 2 << 12;
    assert(ir_decode(&r, ring, 21, 140, out) == PW_IR_INVALID &&
           "Reject a start that would cut into the preceding stop");
}

static void check_phase(void) {
    // Two bounds on the rounding error and all possible residues. Cross
    // CCOUNT wrap both between listens and in the middle of one.
    const uint32_t origins[] = {0, 123456789, UINT32_MAX - 357, UINT32_MAX};
    const uint32_t ages[] = {0, 521, 38399995, (1u << 29) - 3};
    for (unsigned c = 1; c <= 2; c++) {
        uint32_t turn = ir_rotation(5 + (IR_NOP_TEST + 1) * c);
        for (unsigned a = 0; a < 4; ++a)
            for (unsigned b = 0; b < 4; ++b)
                for (unsigned k = 0; k < 3; ++k) {
                    uint32_t age = ages[b] + k, now = origins[a] + age;
                    uint32_t epoch = ir_epoch(origins[a], now);
                    assert(now - epoch == age % 3 && "Rebase by whole APB clocks through wrap");
                    unsigned extra = ((now - origins[a]) * turn) >> 30;
                    assert(extra <= 2 && (age + c * extra) % 3 == 0 &&
                           "Keep the release phase fixed for every calibrated delay cost");
                }
    }
}

static void payload(uint8_t bytes[136], unsigned seed);

// In darkness the two pull intervals set the crossing. On this assembly
// the first landing gives five quiet highs but hides some split
// flashes. Moving the release by one bus clock buys half a read.
static void check_dark(void) {
    Source d = {.pad.board = assembly(84238)};
    d.pad.board.background = .003;
    d.pad.environment = (Disturbance){.trip_mv = 2, .seed = 0x58762381 ^ 84238};
    Sampler s = setup(&d, HEAVY);
    s.phase = 1;
    Receiver rx;
    assert(ir_aim(&rx, IR_REPLY, ask, &s));
    uint8_t bytes[136];
    payload(bytes, 23);
    for (unsigned i = 0; i < 12; i++) {
        Emitter light = walker(22);
        light.baud *= 1 + (i % 3 - 1.) * .0087;
        TrainScore v = send_train(&s, &rx, light, 24000 + 67 * i, bytes, sizeof(bytes));
        assert(v.correct && "Use the bus phase to keep weak split flashes visible in darkness");
    }
}

// A quarter-drive original at 5 cm with slow edges. About 26 µW/cm²
// reaches the diode. A train spans more than one period of room light.
// Change both clocks without changing the optics or moving the lamp.
static void check_short_pulses(void) {
    Part source = koi6002a;
    pulse_limit(&source, -1);
    source.tx.intensity = .025 * 26;
    source.tx.baud *= .9913 / 1.0087;
    uint8_t bytes[136];
    payload(bytes, 79);
    for (unsigned i = 0; i < 4; i++)
        for (unsigned mmio = 6; mmio <= 12; mmio += 3)
            for (unsigned phase = 0; phase < 3; phase++) {
                Source d = {.pad.board = specimen(0)};
                Board *b = &d.pad.board;
                b->diode.fixed_pf = 4;
                b->diode.sensitivity = .032;
                b->physics.hysteresis = .396;
                b->pull_kohm = b->pull_up_kohm = 38;
                b->threshold = 1.419;
                b->background = 1.935;
                d.pad.environment = (Disturbance){.trip_mv = 1,
                                                  .seed = 0x1657bd9 + i,
                                                  .hz = 120,
                                                  .ripple_ua = .09,
                                                  .phase = 1.57079632679 * i};
                Sampler s = setup(&d, HEAVY);
                s.price.write = mmio;
                s.phase = phase;
                Receiver rx;
                assert(ir_aim(&rx, IR_REPLY, ask, &s));
                s.tick += 10000 * 240;
                TrainScore v = send_train(&s, &rx, source.tx, 5000 * 240, bytes, sizeof(bytes));
                assert(v.correct &&
                       "Check both pull durations and the gain on a changing background");
            }
}

// A shallow final slope calls for wider reads. Widening beyond
// that point quantizes weak flashes away. One assembly in the
// 490 µW/cm² daylight study has enough headroom at a 1/27 contrast.
static void check_contrast(void) {
    Source d = {.pad.board = assembly(3912855)};
    Board *b = &d.pad.board;
    b->background = 490 * b->diode.sensitivity + .003;
    d.pad.environment = (Disturbance){.trip_mv = 2, .seed = 0x581bdf32};
    Sampler s = setup(&d, GRID);
    Receiver rx;
    assert(ir_aim(&rx, IR_REPLY, ask, &s));
    uint8_t bytes[136];
    payload(bytes, 17);
    for (unsigned phase = 0; phase < rx.period; phase += 71) {
        TrainScore v = send_train(&s, &rx, walker(18), 24000 + phase, bytes, sizeof(bytes));
        assert(v.correct && "Retain weak flashes by using the narrowest stable read spacing");
    }
}

// At 490 µW/cm² this assembly sheds ~22 pC in 340 cycles. A delay
// step moves quiet by about 5 mV. Over 0.6 µs half a weak pulse
// contributes 0.35 pC (~29 mV), just two counts at triple spacing.
static void check_spacing(void) {
    Part source = koi6002ae;
    pulse_limit(&source, -1);
    source.tx.intensity = .025 * 18;
    uint8_t bytes[136];
    payload(bytes, 79);
    for (unsigned issue = 1; issue <= 2; ++issue)
        for (unsigned phase = 0; phase < 3; ++phase)
            for (unsigned i = 0; i < 8; ++i) {
                Source d = {.pad.board = specimen(0)};
                Board *b = &d.pad.board;
                b->diode.fixed_pf = 6;
                b->diode.sensitivity = .032;
                b->physics.hysteresis = .2;
                b->threshold = 1.26;
                b->pull_kohm = 35;
                b->background = 490 * b->diode.sensitivity;
                d.pad.environment = (Disturbance){.trip_mv = 2,
                                                  .seed = 0x1657bd9 + i,
                                                  .hz = 120,
                                                  .ripple_ua = .05 * b->background,
                                                  .phase = .7853981634 * i};
                Sampler s = setup(&d, issue == 2 ? HEAVY : GRID);
                s.phase = phase;
                Receiver rx;
                assert(ir_aim(&rx, IR_REPLY, ask, &s));
                TrainScore v = send_train(&s, &rx, source.tx, 24000 + 39 * i, bytes, sizeof(bytes));
                assert(v.correct &&
                       "Preserve a weak train through a full lamp cycle on each bus phase");
            }
}

// With the two-cycle price, a slow register bus and an unfortunate
// phase, the last adjustable delay can run out even in a few µA of
// light. Try each clock relationship while the lamp changes by 0.8 µA.
static void check_lamp(void) {
    uint8_t bytes[136];
    payload(bytes, 19);
    for (unsigned bus = 0; bus < 3; bus++)
        for (unsigned phase = 0; phase < 3; phase++)
            for (unsigned j = 0; j < 8; j++) {
                Source d = {.pad.board = specimen(0)};
                d.pad.board.diode.fixed_pf = 3.5;
                d.pad.board.diode.sensitivity = .035;
                d.pad.board.background = 3.675;
                d.pad.environment = (Disturbance){.ripple_ua = .4,
                                                   .hz = 120,
                                                   .phase = j * .785398,
                                                   .trip_mv = 1.,
                                                   .seed = 0x45557a91 ^ (123427 * phase + j)};
                Sampler s = setup(&d, HEAVY);
                s.price.write = 6 + 3 * bus;
                s.phase = phase;
                Receiver rx;
                assert(ir_aim(&rx, IR_REPLY, ask, &s));
                s.tick += 1000 * 240;
                TrainScore v = send_train(&s, &rx, walker(30), 3000 * 240, bytes, 16);
                assert(v.correct && "Reserve time for an earlier crossing on open slopes");
            }
}

// A 120 Hz lamp dims while the cartridge is replying. The 230 µW/cm²
// background alone can time a crossing here. Leave room for that
// crossing to move later during a full packet.
static void check_fading(void) {
    Part source = koi6713bt;
    pulse_limit(&source, -1);
    source.tx.intensity = .025 * 36;
    source.tx.baud *= .993;
    uint8_t bytes[136];
    payload(bytes, 133);
    for (unsigned phase = 0; phase < 3; ++phase)
        for (unsigned j = 0; j < 8; ++j) {
            Source d = {.pad.board = specimen(0)};
            Board *b = &d.pad.board;
            b->diode.fixed_pf = 2.35;
            b->diode.sensitivity = .040;
            b->threshold = 1.35;
            b->physics.hysteresis = .2;
            b->pull_kohm = 33;
            b->pull_up_kohm = 39;
            b->background = 230 * b->diode.sensitivity;
            d.pad.environment = (Disturbance){.ripple_ua = .05 * b->background,
                                              .hz = 120,
                                              .phase = j * .785398,
                                              .trip_mv = 2,
                                              .seed = 0x3a924fc1 + 8 * phase + j};
            Sampler s = setup(&d, HEAVY);
            s.phase = phase;
            Receiver rx;
            assert(ir_aim(&rx, IR_REPLY, ask, &s));
            TrainScore v = send_train(&s, &rx, source.tx, 24000, bytes, sizeof(bytes));
            assert(v.correct && "Keep the crossing within reach as the lamp dims");
        }
}

// We may start listening before a hand moves out of the way. A 2.5 Hz
// cycle changes current slowly within one train but noticeably over the
// time to the other player's probe. Keep listening on the same circuit.
static void check_wait(void) {
    uint8_t bytes[136];
    payload(bytes, 91);
    for (int current = 2; current <= 10; current += 2) {
        for (unsigned phase = 0; phase < 3; phase++) {
            Source d = {.pad.board = specimen(0)};
            d.pad.board.background = current;
            d.pad.environment = (Disturbance){.ripple_ua = .4 * current,
                                              .hz = 2.5,
                                              .trip_mv = 2.,
                                              .seed = 0x4ad71 + phase};
            d.responses = responses(&d.pad, 240);
            Sampler s = setup(&d, HEAVY);
            s.phase = phase;
            Receiver rx;
            assert(ir_aim(&rx, IR_DISCOVERY, ask, &s));
            TrainScore a = send_train(&s, &rx, walker(36), 35000 * 240, examples, sizeof(examples));
            assert(a.correct && "Leave room for a hand to move before the other player answers");
            ir_refresh(&rx, IR_REPLY, ask, &s);
            TrainScore b = send_train(&s, &rx, walker(18), 800 * 240, bytes, sizeof(bytes));
            assert(b.correct && "Resolve a dim train under the same moving shadow");
            free(d.responses);
        }
    }
}

// Give the daylight cone a 1,000 lux source. Wait 7 ms between
// calibration and the preflight check, then 65 ms for a short probe.
// At this slope a hand can move the crossing by more than the full
// delay range even if both initial readings are in the tracking band.
static void window_light(void) {
    for (double hz = 2; hz <= 2.5; hz += .25)
        for (unsigned phase = 0; phase < 3; phase++) {
            Source d = {.pad.board = specimen(0)};
            Board *b = &d.pad.board;
            b->diode.fixed_pf = 3.8;
            b->diode.junction_scale = .98;
            b->diode.supply = 3.12;
            b->diode.sensitivity = .043;
            b->pull_kohm = 41.4;
            b->pull_up_kohm = 57.2;
            b->threshold = 1.60;
            b->physics.hysteresis = .28;
            b->physics.nonlinear_pull = true;
            b->background = 54 * b->diode.sensitivity;
            d.pad.environment = (Disturbance){.ripple_ua = 21.5 * b->diode.sensitivity,
                                              .hz = hz, .phase = 5.78, .trip_mv = 2, .seed = 501 + phase};
            d.responses = responses(&d.pad, 240);
            Sampler s = setup(&d, HEAVY);
            s.phase = phase;
            Receiver rx;
            s.tick = 8000 * 240;
            assert(ir_aim(&rx, IR_DISCOVERY, ask, &s));
            s.tick = 15000 * 240;
            ir_refresh(&rx, IR_DISCOVERY, ask, &s);
            uint8_t wire[PW_IR_CAPACITY], input = 0x56;
            transmit(&d.light, (Path){5, 1}, walker(36), s.tick / 240. + 65000, &input, 1);
            int n = listen_radio(&s, &rx, 100000, wire);
            assert(n == 1 && wire[0] == input &&
                   "Keep enough travel for the first probe as a hand leaves the daylight cone");
            free(d.responses);
        }
}

// A short electrical path and high sensitivity let the lamp alone
// discharge the pin early, even against the pull-up.
static void check_early(void) {
    uint8_t bytes[136];
    payload(bytes, 23);
    const Timing clocks[] = {GRID, HEAVY, APB, BUSY};
    for (unsigned c = 0; c < sizeof(clocks) / sizeof(*clocks); c++)
        for (unsigned phase = 0; phase < 8; phase++) {
            Source d = {.pad.board = specimen(0)};
            Board *b = &d.pad.board;
            b->diode.fixed_pf = 2.4;
            b->diode.sensitivity = .060;
            b->threshold = 1.85;
            b->pull_up_kohm = 55;
            b->physics.hysteresis = .2;
            b->background = 490 * b->diode.sensitivity;
            d.pad.environment = (Disturbance){.ripple_ua = .05 * b->background,
                                              .hz = 120,
                                              .phase = .7853981634 * phase,
                                              .trip_mv = 2.,
                                              .seed = 0x30175 + phase};
            d.responses = responses(&d.pad, 240);
            Sampler s = setup(&d, clocks[c]);
            s.phase = phase % 3;
            Receiver rx;
            assert(ir_aim(&rx, IR_REPLY, ask, &s));
            TrainScore a = send_train(&s, &rx, walker(36), 24000, bytes, sizeof(bytes));
            assert(a.correct && "Keep the crossing in reach through a full bright lamp cycle");
            free(d.responses);
        }
}

// A 14 µW/cm² pulse against 490 µW/cm² of steady background
// moves a fast crossing by only a few reads. Sweep a hundred mV
// of threshold and launch throughout a bank on the slow clock.
static void check_assist(void) {
    Part source = koi6002a;
    pulse_limit(&source, -1);
    source.tx.intensity = .025 * 14;
    source.tx.baud *= 1.007 / .993;
    for (int mv = 1500; mv <= 1600; mv += 10) {
        Source d = {.pad.board = specimen(0)};
        Board *b = &d.pad.board;
        b->diode.fixed_pf = 3.3;
        b->diode.sensitivity = .06;
        b->diode.junction_scale = .92;
        b->threshold = mv * .001;
        b->pull_up_kohm = 43;
        b->physics.nonlinear_pull = true;
        b->physics.tail_us = .03;
        b->background = 490 * b->diode.sensitivity;
        d.pad.environment = (Disturbance){.trip_mv = 2., .seed = 0x184b23};
        d.responses = responses(&d.pad, 240);
        Sampler s = setup(&d, HEAVY);
        Receiver rx;
        assert(ir_aim(&rx, IR_DISCOVERY, ask, &s));
        for (unsigned j = 0; j < 12; ++j) {
            TrainScore a = send_train(&s, &rx, source.tx, 24000 + j * 25, examples, sizeof(examples));
            assert(a.correct &&
                   "Use the last fraction of a quiet count for a short flash in daylight");
        }
        free(d.responses);
    }
}

// A low falling threshold and a large hysteresis make it easy to
// land on the rise but miss the preceding fall when the lamp dims.
static void check_latch(void) {
    for (int mv = 1175; mv <= 1215; mv += 5) {
        Source d = {.pad.board = specimen(0)};
        Board *b = &d.pad.board;
        b->diode.fixed_pf = 5.6;
        b->diode.supply = 3.43;
        b->diode.sensitivity = .031;
        b->diode.junction_scale = 1.014;
        b->pull_kohm = 46.8;
        b->pull_up_kohm = 50.3;
        b->threshold = .001 * mv;
        b->physics.hysteresis = .33;
        b->physics.nonlinear_pull = true;
        b->physics.tail_us = .03;
        b->background = 3.1;
        d.pad.environment = (Disturbance){.ripple_ua = .155, .hz = 100,
                                          .trip_mv = 2, .seed = 501};
        d.responses = responses(&d.pad, 240);
        Sampler s = setup(&d, HEAVY);
        Receiver rx;
        assert(ir_aim(&rx, IR_DISCOVERY, ask, &s));
        TrainScore a = send_train(&s, &rx, walker(72), 7400 * 240, examples, sizeof(examples));
        assert(a.correct && "Keep enough discharge for a fall before every rising crossing");
        free(d.responses);
    }
}

// Start floating while light from the previous turn is still arriving.
// A deliberately weak driver needs the voltage before the first bank.
// The ordinary one can forget that voltage but still sees the carriers.
static void first_float(void) {
    Exposure open = {OPEN, OPEN, OPEN, 0, 0, 43, 1};
    for (unsigned strength = 0; strength < 2; ++strength)
        for (unsigned load = OPEN; load <= UP; ++load) {
            Source a = {.pad = {.board = specimen(0), .load = load}};
            a.pad.board.strength = strength ? 1 : .04;
            a.pad.board.physics.tail_us = .04;
            a.pad.board.background = 18;
            a.pad.environment = (Disturbance){.seed = 717, .trip_mv = 2, .release_fc = 19};
            illuminate(&a.light, (Span){3, 5, 150, 0});
            illuminate(&a.light, (Span){9.5, 10.2, 0, 900});
            Source b = a;
            b.responses = responses(&b.pad, 240);
            Sampler direct = setup(&a, HEAVY), grouped = setup(&b, HEAVY);
            direct.pin_load = grouped.pin_load = load;
            direct.tick = grouped.tick = 2400;
            uint16_t x[IR_CAL], y[IR_CAL];
            ask(&direct, open, x);
            ask(&grouped, open, y);
            assert(direct.tick == grouped.tick && !memcmp(x, y, sizeof(x)) &&
                   a.pad.environment.seed == b.pad.environment.seed &&
                   "Preserve the load, clock and previous light at entry to a floating bank");
            free(b.responses);
        }
}

void check_radio(void) {
    first_float();
    check_latch();
    check_assist();
    check_wait();
    window_light();
    check_early();
    check_fading();
    check_dark();
    check_lamp();
    check_spacing();
    check_contrast();
    check_short_pulses();
    check_phase();
    check_marks();
    check_balance();
    check_turn();
    check_tracking();
    check_headroom();
    check_shadow();
    for (int unit = 0; unit < 4; ++unit) {
        Source d = {.pad.board = specimen(unit)};
        Sampler s = setup(&d, APB);
        Receiver rx;
        assert(ir_aim(&rx, IR_DISCOVERY, ask, &s) && "Calibrate the actual G5 specimen");
        for (int j = 0; j < 3; ++j) {
            d.pad.board.background = (double[]){.3, 22, 1}[j];
            ir_refresh(&rx, j ? IR_REPLY : IR_DISCOVERY, ask, &s);
            // Delay long enough to overwrite the ring in pre-roll. Losing
            // the first index to a delay clamp would terminate before light.
            TrainScore v = send_train(&s, &rx, walker(36), j == 0 ? 30000 * 240u : 24000u, examples,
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
                        if (!ir_aim(&r, IR_REPLY, ask, &s))
                            continue;
                        aimed++;
                        TrainScore v = send_train(&s, &r, walker(peak), 600000 + (103 * j) % r.period,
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
        if (width) pulse_limit(&part, width);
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
            TrainScore v = send_train(&s, &r, part.tx, 24000 + (101 * i) % 310, bytes, sizeof(bytes));
            printf("%u,%g,%g,%.3f,%.3f,%.3f,%.5f,%.4f,%s,%u,%u,%d,%d,%d,%d,%d,%d,%d,%u,%u,%u,%u,%d,"
                   "%d,%u,%u,%s,%d,%.2f\n",
                   i, base, peak, b->diode.fixed_pf, b->pull_kohm, b->pull_up_kohm, b->threshold,
                   b->diode.sensitivity, cost, s.calls, r.period, e.start, e.middle, e.finish,
                   e.stride, e.before, e.during, e.after, r.quiet, r.spread, s.trigger, s.words,
                   v.bytes, v.correct, v.lost, v.extra,
                   (const char *[]){"A", "AE", "BT"}[source], width, part.tx.baud);
        }
        free(d.responses);
    }
}
