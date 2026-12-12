#include "pad.h"
#include "peer.h"
#include "world.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

typedef struct {
    unsigned right, wrong, phantom, rejected, unsupported, inconsistent, carried, checked;
} Score;

static void burst(Score *s, int unit, unsigned stride, Emitter tx, const uint8_t *wire,
                  unsigned size, double power, double offset, int error, bool carry) {
    InstrumentPad p;
    prepare_specimen(&p, unit);
    p.error = error;
    if (stride)
        use_joint(&p, stride);
    Light l = {0};
    Ray r = {&l, 0};
    double start = 150 + offset;
    tx.intensity = power * .001;
    Transmission t = transmit(&l, (Path){1, 1}, tx, start, wire, size);
    int last = -1;
    while (p.next < t.end + 100) {
        double end = p.next;
        int got = read_gate(&p, &r, false);
        if (!carry)
            p.joint.longest = 0;
        if (got < 0)
            continue;
        double pos = (end - start) * tx.baud / 1e7;
        int i = (int)lround(pos) - 1;
        if (i < 0 || i >= (int)size || i <= last || fabs(pos - i - 1) * 1e7 / tx.baud > 20)
            s->phantom++;
        else if (got != wire[i])
            s->wrong++;
        else
            s->right++;
        last = i;
    }
    s->rejected += p.reader.rejected + p.joint.rejected;
    s->unsupported += p.joint.unsupported;
    s->inconsistent += p.joint.inconsistent;
    s->carried += p.joint.borrowed;
    s->checked += p.joint.checked;
}

static void print_score(int unit, unsigned stride, double power, Score s) {
    printf("%c %3u %5.2f %3u %3u %3u %3u %3u %3u %3u %3u\n", 'A' + unit, stride, power, s.right,
           s.wrong, s.phantom, s.rejected, s.unsupported, s.inconsistent, s.carried, s.checked);
}
// Index 0 is the first drop. The reader has no access to these slots.
// For 201-cycle exposures a 2010-cycle bit is outside the clock search.
// Use a separate synthetic cadence of 207 cycles (2070-cycle bit).
static int synthetic(Joint *r, int first, int span, int gap, int depth) {
    int got = G5_LISTEN;
    for (int k = 0; k <= (int)r->deadline; k++) {
        int code = k < span ? 9 - depth : 9;
        got = joint_observe(r, (Sample){(first + k) * 207 / 240., code, k >= 10 && k < 10 + gap});
        if (k < (int)r->deadline)
            assert(got == G5_LISTEN);
    }
    return got;
}

// The electrical record can be identical even when the message differs.
// In one pair only the data flash dims. In the other, the true start
// falls inside local transmission and the first visible flash is data.
static void aliases(bool late) {
    InstrumentPad p[2];
    Light light[2] = {0};
    Ray rays[2] = {{light, 0}, {light + 1, 0}};
    Emitter tx = koi6002ae.tx;
    tx.intensity = .009;
    double bit = 1e6 / tx.baud;
    uint8_t bytes[] = {0xff, 0xfe};
    for (int j = 0; j < 2; j++) {
        prepare_specimen(&p[j], 0);
        use_joint(&p[j], 201);
        transmit(light + j, (Path){1, 1}, tx, late && j ? 150 - bit : 150, bytes + j, 1);
        if (!late && j)
            for (unsigned i = 0; i < light[j].count; i++) {
                Span *s = &light[j].spans[i];
                if (s->start > 155) {
                    s->from *= .25;
                    s->to *= .25;
                }
            }
    }
    int decisions = 0;
    while (p[0].next < 260) {
        bool muted = late && p[0].next > 130 && p[0].next < 146;
        int a = read_gate(p, rays, muted), b = read_gate(p + 1, rays + 1, muted);
        assert(p[0].last.code == p[1].last.code && a == b &&
               "Compare every available count before diagnosing a decoder mistake");
        if (a != G5_LISTEN) {
            assert(a == 255 && "Revisit the ambiguity when reception assumptions change");
            decisions++;
        }
    }
    assert(decisions == 1);
    printf("%s: FF and FE have identical records and both deliver FF\n",
           late ? "start during mute" : "one dimmer flash");
}

// A later split can establish visibility for the whole byte. If two
// pulses place their deepest drops at opposite ends of three-sample
// runs, no single response can explain both at these clocks.
static int levels(bool reverse) {
    Joint r;
    joint_begin(&r, 207, 9, 0);
    joint_mute(&r);
    int got = G5_LISTEN;
    for (unsigned k = 0; k <= r.deadline; k++) {
        int code = 9;
        if (!reverse) {
            if (k == 0 || k == 10 || k == 11)
                code = 7;
        } else if (k <= 2 || (k >= 10 && k <= 12))
            code = k == 0 || k == 12 ? 1 : 7;
        got = joint_observe(&r, (Sample){k * 207 / 240., code, false});
    }
    return got;
}

static void checks(void) {
    aliases(false);
    aliases(true);
    assert(levels(false) == 254 && "Use later drops to resolve the start");
    assert(levels(true) == REFUSE && "Test magnitude consistency before trusting pulse positions");
    Joint r;
    joint_begin(&r, 207, 9, 0);
    assert(synthetic(&r, 0, 3, 0, 2) == G5_LISTEN &&
           "Require acquisition before interpreting a partial byte");
    joint_mute(&r);
    assert(synthetic(&r, 0, 1, 0, 2) == AMBIGUOUS_FRAME &&
           "An isolated hit cannot establish visibility");
    joint_mute(&r);
    assert(synthetic(&r, 0, 3, 0, 3) == 255);
    for (int i = (int)r.deadline + 1; i < 100; i++)
        joint_observe(&r, (Sample){i * 207 / 240., 9, false});
    Joint branch = r;
    assert(synthetic(&r, 100, 2, 1, 3) == 255 && "A single erasure cannot hide a two-gate minimum");
    assert(synthetic(&branch, 100, 2, 4, 3) == AMBIGUOUS_FRAME &&
           (branch.choices.flash & branch.choices.blank & 1) &&
           "Leave the first data bit open when a whole pulse fits in the gap");
    Joint interrupted = r;
    assert(joint_observe(&interrupted, (Sample){210 * 207 / 240., 8, false}) == G5_LISTEN &&
           interrupted.blocked && !interrupted.longest && "Reacquire after a timestamp gap");
    joint_mute(&r);
    assert(synthetic(&r, 0, 1, 0, 3) == AMBIGUOUS_FRAME &&
           "Forget coverage when transmission interrupts G5");
    for (int e = 0; e <= 2; e++) {
        joint_begin(&r, 207, 9, e);
        joint_mute(&r);
        assert(synthetic(&r, 0, 3, 0, 3 * e + 1) == 255 &&
               "Require a visible repeat even at the error bound");
        if (e) {
            joint_mute(&r);
            assert(synthetic(&r, 0, 3, 0, 3 * e) == AMBIGUOUS_FRAME &&
                   "A possible repeat in the quiet band leaves framing uncertain");
        }
    }
}

// Exercise all wire bytes at multiple initial alignments and clock rates.
static void alphabet(void) {
    for (int unit = 0; unit < 2; unit++) {
        for (int source = 0; source < 3; source++) {
            Emitter tx = source == 0 ? koi6002ae.tx : source == 1 ? koi6713bt.tx : koi6002a.tx;
            Score s = {0};
            for (int clock = -1; clock <= 1; clock++) {
                Emitter adjusted = tx;
                adjusted.baud /= 1 + clock * .017;
                for (int block = 0; block < 2; block++) {
                    uint8_t wire[128];
                    for (int i = 0; i < 128; i++)
                        wire[i] = (block * 128 + i) * 37 + clock * 11;
                    burst(&s, unit, 201, adjusted, wire, 128, 36, (3 * block + clock + 1) * .137, 0,
                          true);
                }
            }
            printf("alphabet source %d ", source);
            print_score(unit, 201, 36, s);
            assert(!s.wrong && !s.phantom && s.right == 768 &&
                   "Check every delivered byte across the three transmitter clocks");
        }
    }
}

// A neat count of nine says nothing about where the threshold sits
// between the last high and first low. Move it in 1 mV steps, recalibrate
// and slide a lone start across one sample period on every specimen.
static void thresholds(void) {
    const uint8_t blank = 255;
    const unsigned strides[] = {180, 201, 249, 300, 375, 600};
    for (int unit = 0; unit <= 1; unit++)
        for (unsigned i = 0; i < sizeof strides / sizeof *strides; i++) {
            unsigned g = strides[i];
            for (double power = 4.5; power <= 36; power *= 2) {
                unsigned all = 0, some = 0, none = 0, visible = 0;
                Emitter tx = koi6002ae.tx;
                tx.intensity = power * .001;
                for (int mv = -16; mv <= 16; mv++) {
                    InstrumentPad p;
                    prepare_specimen(&p, unit);
                    use_joint(&p, g);
                    p.threshold = charge(p.circuit, (unit ? 1.4 : 1.65) + mv * .001);
                    while (p.next < 220)
                        sample_pad(&p, (Span){p.release, p.next, 0, 0}, false);
                    assert(p.joint.cadence && !p.joint.blocked);
                    unsigned count = 0, seen = 0;
                    InstrumentPad calibrated = p;
                    for (int phase = 0; phase < 32; phase++) {
                        p = calibrated;
                        Light l = {0};
                        Ray r = {&l, 0};
                        double t = p.next + phase * g / (32. * 240);
                        transmit(&l, (Path){1, 1}, tx, t, &blank, 1);
                        unsigned hits = 0;
                        while (p.next < t + 5) {
                            read_gate(&p, &r, false);
                            hits += p.last.code < p.reader.quiet;
                        }
                        count += hits >= 2;
                        seen += hits >= 1;
                    }
                    visible += seen == 32;
                    if (count == 32)
                        all++;
                    else if (count)
                        some++;
                    else
                        none++;
                }
                printf("split %c %3u %5.2f all/some/no phases %2u %2u %2u visible at all %2u\n",
                       'A' + unit, g, power, all, some, none, visible);
            }
        }
}

void joint_trials(void) {
    thresholds();
    checks();
    alphabet();
    uint8_t wire[136];
    for (unsigned i = 0; i < 136; i++)
        wire[i] = i * 97;
    puts("unit stride power correct wrong phantom rejected unsupported inconsistent carried "
         "checked");
    unsigned strides[] = {0, 600, 375, 300, 249, 201, 180};
    for (int unit = 0; unit <= 1; unit++)
        for (unsigned i = 0; i < sizeof strides / sizeof *strides; i++)
            for (double power = 2.25; power <= 36; power *= 2) {
                Score s = {0};
                burst(&s, unit, strides[i], koi6002ae.tx, wire, 136, power, .17, 0, true);
                print_score(unit, strides[i], power, s);
                if (strides[i])
                    assert(!s.wrong && !s.phantom &&
                           "Check timing and visibility on the stationary burst");
            }

    puts("forget coverage after each byte");
    for (int unit = 0; unit < 2; unit++) {
        Score s = {0};
        burst(&s, unit, 201, koi6002ae.tx, wire, 136, 4.5, .17, 0, false);
        print_score(unit, 201, 4.5, s);
    }

    puts("one-count error allowance");
    for (int unit = 0; unit < 2; unit++)
        for (double power = 9; power <= 144; power *= 2) {
            Score s = {0};
            burst(&s, unit, 201, koi6002ae.tx, wire, 136, power, .17, 1, true);
            print_score(unit, 201, power, s);
        }
}
