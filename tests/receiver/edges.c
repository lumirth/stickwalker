// Independent observer. The reader receives a regular series of bits,
// a cadence and limits on edge movement. No byte or pulse timestamps.
#include "edges.h"
#include "headroom.h"
#include "peer.h"
#include "phase.h"
#include "world.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    Board b;
    int drive;
    int split; // duration of the early pull-down, if any
    int extra; // additional float before the early pull-down
    double up_kohm;
} Device;

typedef struct {
    int onset, read, off, drive, g;
} GatePlan;

// Match the aligned CPU schedule. Decision at the ninth calibration
// read, which becomes read seven when we move the window two ticks.
static GatePlan schedule(Device d, int read, int pull) {
    int f = (read - pull + 2) / 3 * 3;
    return (GatePlan){f, f + pull + 8, read + 19, read + 28, read + 28 + d.drive};
}

static const Light dark;
typedef enum { FLOAT, PULL_DOWN, DRIVE_HIGH, PULL_UP } Mode;

static void step(ReferenceNode *v, Device d, const Light *l, double t, Mode load) {
    Load x = {.background = d.b.background};
    if (load == PULL_DOWN)
        x.conductance = 1000 / d.b.pull_kohm;
    if (load == PULL_UP) {
        x.conductance = 1000 / d.up_kohm;
        x.bias = 3.3;
    }
    if (load == DRIVE_HIGH) {
        x.conductance = d.b.drive_conductance;
        x.bias = 3.3;
    }
    evolve(v, d.b, l, x, t / 240.);
}

static void expose(ReferenceNode *v, Device d, GatePlan p, const Light *l, int t) {
    if (d.split) {
        step(v, d, l, t + 12 + d.extra, FLOAT);
        step(v, d, l, t + 12 + d.extra + d.split, PULL_DOWN);
    }
    step(v, d, l, t + p.onset, d.split && d.up_kohm ? PULL_UP : FLOAT);
}

static void reset(ReferenceNode *v, Device d, GatePlan p, const Light *l, int t) {
    step(v, d, l, t + p.off, PULL_DOWN);
    step(v, d, l, t + p.drive, FLOAT);
    step(v, d, l, t + p.g, DRIVE_HIGH);
}

static int quiet(void *ctx, int read, int pull) {
    Device d = *(Device *)ctx;
    GatePlan p = schedule(d, read, pull);
    ReferenceNode v = {.high = true, .volts = 3.3};
    for (int i = 0; i < 5; i++) {
        int t = i * p.g;
        expose(&v, d, p, &dark, t);
        if (i == 4) {
            for (int j = 0; j < 10; j++) {
                step(&v, d, &dark, t + p.read - 8 + j, PULL_DOWN);
                if (!v.high)
                    return j;
            }
            return 10;
        }
        reset(&v, d, p, &dark, t);
    }
    return -1;
}

static Device specimen(int i, int drive) {
    Board b = reference;
    b.drive_conductance = 500;
    b.physics = (Physics){.step = .001, .figure5 = true, .forward = true, .extra_forward_pf = 40};
    if (i == 1) {
        b.diode.fixed_pf = 4;
        b.diode.sensitivity = .045;
        b.background = .3;
        b.pull_kohm = 37;
        b.threshold = 1.403;
    } else if (i == 2) {
        b.diode.fixed_pf = 5;
        b.pull_kohm = 52;
        b.background = .1;
        b.threshold = 1.32;
        b.physics.nonlinear_pull = true;
        b.physics.tail_us = .035;
        b.physics.bias_gain = true;
        b.drive_conductance = 250;
    } else if (i == 3) {
        b.diode.fixed_pf = 3;
        b.diode.sensitivity = .03;
        b.pull_kohm = 40;
        b.threshold = 1.8;
        b.background = .6;
        b.drive_conductance = 250;
    }
    b.physics.hysteresis = .58 * 3.3 - b.threshold;
    return (Device){.b = b, .drive = drive};
}

static void pulse(Light *l, double start, Emitter tx, double power) {
    tx.intensity = .001 * power;
    transmit(l, (Path){1, 1}, tx, start / 240., (uint8_t[]){255}, 1);
}

// Offset of the target release from pulse onset. Start at the rail
// or from a heavily discharged node under continuous prior light.
// Earliest bit is 2045.83 ticks, longest modeled span is 426 ticks.
// Switch off that prior light 1619 ticks before the new pulse.
static bool hit(Device d, GatePlan p, Emitter tx, double power, double offset, bool low) {
    Light l;
    l.count = 0;
    int target = (int)ceil((1620 + offset) / p.g) * p.g + 2 * p.g;
    if (low)
        illuminate(&l, (Span){0, (target - offset - 1619) / 240., power, power});
    pulse(&l, target - offset, tx, power);
    ReferenceNode v = low ? (ReferenceNode){.volts = -.5, .flux = power}
                          : (ReferenceNode){.volts = 3.3, .high = true};
    int first = 0;
    if (isinf(d.b.drive_conductance) && !d.b.physics.tail_us) {
        first = target;
        v = (ReferenceNode){.volts = 3.3, .high = true, .time = target / 240.};
    }
    for (int t = first; t < target; t += p.g) {
        expose(&v, d, p, &l, t);
        reset(&v, d, p, &l, t);
    }
    expose(&v, d, p, &l, target);
    step(&v, d, &l, target + p.read, PULL_DOWN);
    return !v.high;
}

typedef struct {
    double lo, hi;
} Band;
static Band band(Device d, GatePlan p, Emitter tx, double power, bool low) {
    int first = 2000, last = -2000;
    for (int x = -1032; x <= 1032; x += 24) {
        if (!hit(d, p, tx, power, x, low))
            continue;
        assert((last == -2000 || last + 24 == x) && "Investigate disconnected phase response");
        if (x < first)
            first = x;
        last = x;
    }
    if (first > last)
        return (Band){1, 0};
    double lo = first, hi = last;
    for (double dx = 12; dx > .01; dx /= 2) {
        if (hit(d, p, tx, power, lo - dx, low))
            lo -= dx;
        if (hit(d, p, tx, power, hi + dx, low))
            hi += dx;
    }
    assert(lo >= -600 && hi <= 600 && "Widen the response support before assigning flashes");
    return (Band){lo, hi};
}

enum { FIRST = 216, N = 512 };

static const EdgeMotion allowance = {36, 72};
static const EdgeMotion symmetric = {72, 72};

typedef struct {
    int complete, universal, with_start, framed, split, wrong;
} Stats;

static void tally(Stats *s, EdgeDecision e, int byte) {
    s->with_start += (e.origins & 1) && !e.hidden;
    s->framed += e.origins == 1;
    s->complete += e.byte >= 0;
    s->wrong += e.byte >= 0 && e.byte != byte;
    s->universal += e.byte >= 0 && e.universal;
}

// Keep the detector hidden from the reader. Alternate the two ends
// of the waveform family in each character, including on the start.
static Stats alphabet(int g, Band a, Band b, EdgeMotion motion, int phases) {
    Stats s = {0};
    for (int j = 0; j < phases; j++) {
        double origin = FIRST * g + (j + .25) * g / phases;
        for (int rate = -1; rate <= 1; rate++) {
            double period = (1000000 + rate * PHASE_PPM) / (double)PHASE_DEN;
            int8_t slot[9][N];
            for (int k = 0; k <= 8; k++) {
                double t = origin + k * period;
                Band band = (k + j) % 2 ? a : b;
                for (int h = 0; h < N; h++) {
                    double z = h * g - t;
                    slot[k][h] = z >= band.lo && z <= band.hi;
                }
            }
            for (int byte = 0; byte < 256; byte++) {
                int8_t code[N];
                memset(code, 1, sizeof(code));
                int longest = 0;
                for (int k = 0; k <= 8; k++) {
                    if ((2 * byte) >> k & 1)
                        continue;
                    int n = 0;
                    int mid = (origin + k * period) / g;
                    for (int i = mid - 7; i <= mid + 7; i++)
                        if (slot[k][i]) {
                            code[i] = 0;
                            n++;
                        }
                    if (n > longest)
                        longest = n;
                }
                EdgeDecision e = edge_read(code, N, g, motion);
                tally(&s, e, byte);
                if (longest >= 2)
                    s.split++;
            }
        }
    }
    return s;
}

static int high(Device d, GatePlan p) {
    ReferenceNode v = {.high = true, .volts = 3.3};
    for (int i = isinf(d.b.drive_conductance) ? 5 : 0; i < 6; i++) {
        if (i == 5 && isinf(d.b.drive_conductance))
            v.time = 5 * p.g / 240.;
        int t = i * p.g;
        expose(&v, d, p, &dark, t);
        if (i == 5) {
            step(&v, d, &dark, t + p.read, PULL_DOWN);
            return v.high;
        }
        reset(&v, d, p, &dark, t);
    }
    return -1;
}

// Probe one bit on a settled periodic trajectory. Find a pull length
// in whole APB ticks that passes the crossing. Move just the read
// back to the last high. Split trials need room for the paired read.
static GatePlan fast_gate(Device d, int f) {
    int lo = 4, hi = 64;
    while (hi - lo > 1) {
        int x = (lo + hi) / 2;
        int off = f + 3 * x;
        GatePlan p = {f, off - 4, off, off + 9, off + 9 + d.drive};
        if (high(d, p))
            lo = x;
        else
            hi = x;
    }
    int off = f + 3 * hi + (d.split ? 6 : 0);
    GatePlan p = {f, off - 4, off, off + 9, off + 9 + d.drive};
    while (!high(d, p)) {
        p.read--;
        assert(p.read >= f + 7);
    }
    return p;
}

static GatePlan later(GatePlan p, int dt) {
    return (GatePlan){p.onset + dt, p.read + dt, p.off + dt, p.drive + dt, p.g + dt};
}

static int boundary_ticks(Device d, GatePlan p) {
    int lo = 0, hi = 640;
    if (high(d, later(p, 3 * hi)))
        return -1;
    while (hi - lo > 1) {
        int m = (lo + hi) / 2;
        if (high(d, later(p, 3 * m)))
            lo = m;
        else
            hi = m;
    }
    return 3 * lo;
}

// Each candidate drive is held fixed throughout its two boundary
// measurements. Select by cadence using only quiet evidence.
static GatePlan choose(Device d, int divisor, int *reserve) {
    GatePlan best = {.g = 10000};
    *reserve = 0;
    for (d.drive = 18; d.drive <= 48; d.drive += 3) {
        GatePlan p = fast_gate(d, 12);
        if (p.g >= best.g)
            continue;
        int a = boundary_ticks(d, p);
        if (a < 0)
            continue;
        for (int k = 0; k < 2; k++) {
            GatePlan earlier = p;
            earlier.read--;
            int b = boundary_ticks(d, earlier);
            if (b <= a)
                break;
            int r = 3 * ((b - a + 3 * divisor / 2) / (3 * divisor));
            if (a >= r && r > 0) {
                GatePlan u = later(p, a - r);
                if (u.g < best.g && u.g >= 108 && high(d, u)) {
                    best = u;
                    *reserve = r;
                }
                break;
            }
            a = b;
            p = earlier;
        }
    }
    if (!*reserve) {
        d.drive = 30;
        best = fast_gate(d, 12);
    }
    return best;
}

static GatePlan extend(GatePlan p, int n) {
    p.off += 3 * n;
    p.drive += 3 * n;
    p.g += 3 * n;
    return p;
}
// Change how long the previous gate keeps pulling AFTER the read.
// Spend one step of the observed reserve. Ideal reset erases the effect.
static GatePlan dark_gate(Device d, int *reserve) {
    GatePlan best = {.g = 10000};
    *reserve = 0;
    for (d.drive = 12; d.drive <= 30; d.drive += 3) {
        GatePlan p = fast_gate(d, 12);
        if (p.g >= best.g)
            continue;
        for (int j = 0; j < 4; j++, p.read--) {
            int lo = 0, hi = 24;
            if (high(d, extend(p, hi)))
                break;
            while (hi - lo > 1) {
                int mid = (lo + hi) / 2;
                if (high(d, extend(p, mid)))
                    lo = mid;
                else
                    hi = mid;
            }
            if (lo < 1)
                continue;
            GatePlan u = extend(p, lo - 1);
            if (u.g < 108)
                u = later(u, 108 - u.g);
            if (u.g < best.g) {
                best = u;
                *reserve = d.drive;
            }
        }
    }
    if (!*reserve) {
        d.drive = 30;
        best = fast_gate(d, 12);
    }
    return best;
}

// Trade three cycles between the early and late pull-downs.
// Shorten or lengthen the pull-up to hold the final onset fixed.
// Prefer similar early down and up durations, then shorter cadences.
static GatePlan trim(Device d, int *reserve) {
    GatePlan best = {.g = 10000};
    *reserve = 0;
    d.drive = 30;
    for (int gap = 3; gap <= 24; gap += 3) {
        for (int a = 12; a <= 33; a += 3) {
            for (int sign = -1; sign <= 1; sign += 2) {
                d.split = a;
                int up = a + gap;
                int f = 12 + a + up;
                if (sign < 0)
                    d.split += 3;
                GatePlan p = fast_gate(d, f);
                if (p.g < 108 || p.g >= best.g)
                    continue;
                GatePlan z = p;
                z.read -= 3 * sign;
                if (z.read < f + 7 || z.read > z.off - 4)
                    continue;
                Device alt = d;
                alt.split += 3 * sign;
                if (!high(alt, z)) {
                    best = p;
                    *reserve = d.split;
                }
            }
        }
        if (*reserve)
            break;
    }
    if (!*reserve) {
        d.split = 0;
        best = fast_gate(d, 12);
    }
    return best;
}

static Emitter brief(void) {
    Part t = koi6002ae;
    pulse_limit(&t, -1);
    return t.tx;
}

static double width(Band b) {
    return b.lo > b.hi ? 0 : b.hi - b.lo;
}

// Observer only. Never used to select a schedule.
static double slack(Device d, GatePlan p) {
    ReferenceNode v = {.high = true, .volts = 3.3};
    for (int i = 0; i < 6; i++) {
        int t = i * p.g;
        expose(&v, d, p, &dark, t);
        if (i == 5) {
            step(&v, d, &dark, t + p.read, PULL_DOWN);
            return (v.volts - d.b.threshold) * 1000;
        }
        reset(&v, d, p, &dark, t);
    }
    return -1;
}

static int fits(Band a, Band b) {
    return width(b) > 0 && b.lo >= a.lo && a.hi >= b.hi && b.lo - a.lo <= allowance.left &&
           a.hi - b.hi <= allowance.right;
}

static void compare(int i, int drive, int split, int divisor) {
    Device d = specimen(i, drive);
    d.split = split;
    GatePlan p;
    int reserve;
    if (divisor) {
        p = choose(d, divisor, &reserve);
    } else {
        Exposure e = place_after(quiet, &d, 6, split ? 40 + split : 28);
        assert(e.pull && e.read - e.pull >= (split ? 40 + split : 28));
        p = schedule(d, e.read, e.pull);
        reserve = e.reserve;
    }
    Band a = band(d, p, koi6002ae.tx, 4.5, true);
    Band b = band(d, p, koi6002ae.tx, 4.5, false);
    Band c = band(d, p, brief(), 3.6, false);
    Stats r = alphabet(p.g, a, c, allowance, 16);
    Stats y = alphabet(p.g, a, c, symmetric, 16);
    if (fits(a, c))
        assert(!r.wrong && !y.wrong && "Retain every in-family byte");
    printf("%c drive %d split %d divisor %d G %d read %d reserve %d quiet %.3f mV widths %.1f %.1f "
           "history %.3f wings %.1f %.1f fits %d: %d split %d start-known %d framed %d universal "
           "%d complete %d wrong %d symmetric\n",
           'A' + i, p.g - p.drive, split, divisor, p.g, p.read, reserve, slack(d, p), width(a),
           width(c), fmax(fabs(a.lo - b.lo), fabs(a.hi - b.hi)), width(c) ? c.lo - a.lo : 0,
           width(c) ? a.hi - c.hi : 0, fits(a, c), r.split, r.with_start, r.framed, r.universal,
           r.complete, r.wrong, y.complete);
    fflush(stdout);
}

static void darkness(int i, int up, int pad) {
    int bracketed = 0, coverage = 0, inside = 0, thin = 0, replies = 0, wrong = 0;
    for (int m = -16; m <= 16; m++) {
        Device d = specimen(i, 30);
        d.b.threshold += m * .001;
        d.b.background = 0;
        int mark = 0;
        GatePlan p;
        if (up < 0) {
            p = dark_gate(d, &mark);
        } else {
            d.b.drive_conductance = INFINITY;
            if (up) {
                d.up_kohm = up;
                p = trim(d, &mark);
                d.split = mark;
            } else
                p = fast_gate(d, 12);
        }
        d.extra = pad;
        p = later(p, pad);
        bracketed += mark != 0;
        double mv = slack(d, p);
        assert(mv > 0 && "Recheck steady quiet after choosing a timing pair");
        thin += mv < 1;
        Band a = band(d, p, koi6002ae.tx, 4.5, true);
        Band c = band(d, p, brief(), 3.6, false);
        coverage += width(c) >= p.g;
        inside += fits(a, c);
        Stats r = alphabet(p.g, a, c, allowance, 4);
        if (fits(a, c))
            assert(!r.wrong && "Check decisions against the whole motion assumption");
        replies += r.complete;
        wrong += r.wrong;
    }
    printf("%c dark up %d extra %d bracketed %d quiet under 1mV %d coverage %d fits %d decisions "
           "%d wrong %d\n",
           'A' + i, up, pad, bracketed, thin, coverage, inside, replies, wrong);
    fflush(stdout);
}

// Run the actual voltage integrator across the entire capture without
// resetting electrical state at slots or consulting the offset tables.
static EdgeDecision record(Device d, GatePlan p, const Light *light, int8_t code[N]) {
    ReferenceNode v = {.volts = 3.3, .high = true};
    for (int h = 0; h < N; h++) {
        int t = h * p.g;
        expose(&v, d, p, light, t);
        step(&v, d, light, t + p.read, PULL_DOWN);
        code[h] = v.high;
        reset(&v, d, p, light, t);
    }
    return edge_read(code, N, p.g, allowance);
}

// With an ideal reset, threshold changes can only move these crossings
// in one direction. Count changes along the threshold sweep.
static void fingerprints(int i) {
    enum { SIDE = 13 };
    int prev[SIDE * SIDE], last = 0, plain = 1, shaped = 1, separated = 0;
    double margin[SIDE * SIDE];
    for (int m = -16; m <= 16; m++) {
        Device d = specimen(i, 30);
        d.b.drive_conductance = INFINITY;
        d.b.background = 0;
        d.b.threshold += m * .001;
        d.up_kohm = 45;
        int n = 0, changed = 0, clear = 0;
        int t = fast_gate(d, 12).read;
        plain += m > -16 && t != last;
        last = t;
        for (int a = 12; a < 12 + 3 * SIDE; a += 3) {
            d.split = a;
            for (int u = 12; u < 12 + 3 * SIDE; u += 3) {
                GatePlan p = fast_gate(d, 12 + a + u);
                if (m > -16 && p.read != prev[n]) {
                    assert(p.read == prev[n] - 1 && "Recheck monotonicity across the 1 mV step");
                    changed = 1;
                    // Same trajectory at the old read. Raising the threshold
                    // by 1 mV subtracts exactly 1 mV of margin there.
                    clear |= margin[n] > .25 && margin[n] < .75;
                }
                margin[n] = slack(d, p);
                prev[n++] = p.read;
            }
        }
        shaped += changed;
        separated += clear;
    }
    printf("%c distinct dark signatures: plain %d, down/up/down %d of 33, %d/32 clear by 0.25 mV\n",
           'A' + i, plain, shaped, separated);
}

static void ambiguity(double step_us) {
    Device d = specimen(0, 30);
    d.b.physics.step = step_us;
    d.b.drive_conductance = INFINITY;
    d.b.threshold -= .005;
    d.up_kohm = 45;
    int early;
    GatePlan p = trim(d, &early);
    d.split = early;
    assert(early && "Find a dark timing pair before testing its optical limit");
    Light l = {0};
    // Choose a phase with three start hits. All following light is
    // identical except for one short data pulse.
    double start = FIRST * p.g + 10.;
    pulse(&l, start, koi6002ae.tx, 4.5);
    unsigned spans = l.count;
    int8_t a[N], b[N];
    EdgeDecision x = record(d, p, &l, a);
    pulse(&l, start + 6250. / 3, brief(), 3.6);
    EdgeDecision y = record(d, p, &l, b);
    assert(x.byte == 255 && y.byte == 255 && !memcmp(a, b, N) &&
           "Retain the false blank outside the edge model as a counterexample");
    Device neighbor = d;
    neighbor.b.threshold += .001;
    int other;
    GatePlan q = trim(neighbor, &other);
    assert(other == early && p.read == q.read && p.onset == q.onset && p.off == q.off &&
           p.g == q.g && "Compare the same quiet setting on both thresholds");
    assert(record(neighbor, q, &l, b).byte == 254 && "Test sensitivity on the neighboring unit");
    Device probe = d;
    probe.split = 48;
    GatePlan test = fast_gate(probe, 12 + 48 + 27);
    double margin = slack(probe, test);
    assert(high(probe, test));
    probe.b = neighbor.b;
    assert(!high(probe, test) && "Probe the boundary independently of the operating count");
    printf("FF/FE identical on A -5 mV, FE visible at -4 mV. Probe at %d: %.3f / %.3f mV\n",
           test.read, margin, slack(probe, test));
    d.extra = 60;
    p = later(p, 60);
    record(d, p, &l, b);
    l.count = spans;
    record(d, p, &l, a);
    assert(memcmp(a, b, N) && "Check whether extra float still recovers the short pulse");
}

// Continuous histories, including light in the following character.
// Exercise the voltage model without constructing or using response bands.
static void consecutive(void) {
    const int bytes[] = {0, 0x40, 0x91, 255};
    for (int i = 1; i <= 3; i++) {
        Device d = specimen(i, 30);
        int reserve, complete = 0;
        GatePlan p = choose(d, i == 3 ? 12 : 6, &reserve);
        assert(reserve && "Find a quiet boundary before comparing direct illumination");
        for (int rate = -1; rate <= 1; rate++) {
            double period = (1000000 + rate * PHASE_PPM) / (double)PHASE_DEN;
            for (int j = 0; j < 4; j++) {
                Light l = {0};
                double start = FIRST * p.g + (j + .25) * p.g / 4;
                for (int k = 0; k <= 18; k++) {
                    if (k == 9 || (k < 9 && (2 * bytes[j] >> k & 1)))
                        continue;
                    bool strong = (k + j) % 2;
                    pulse(&l, start + k * period, strong ? koi6002ae.tx : brief(),
                          strong ? 4.5 : 3.6);
                }
                int8_t code[N];
                EdgeDecision e = record(d, p, &l, code);
                assert((e.origins & 1) && e.lit == (unsigned)(255 - bytes[j]) &&
                       (e.byte < 0 || e.byte == bytes[j]) &&
                       "Recheck phase coverage and memory against continuous illumination");
                complete += e.byte >= 0;
            }
        }
        assert(complete && "Check the fast gate against continuous voltage histories");
        printf("%c continuous %d/12 determined\n", 'A' + i, complete);
    }
}

static int draw(uint32_t *state, int n) {
    *state = *state * 1664525u + 1013904223u;
    return (*state >> 8) % n;
}

// Build records from a common core with arbitrary fringe hits. Include
// the next character so a late first hit cannot borrow its evidence.
static void mixed_records(void) {
    enum { LENGTH = 768 };
    uint32_t state = 431;
    int hidden = 0, decided = 0;
    for (int trial = 0; trial < 200000; trial++) {
        int g = 90 + draw(&state, 511);
        int a = draw(&state, g);
        int b = draw(&state, g);
        if (g + a + 300 >= 1041)
            continue;
        int left = -600 + a + draw(&state, 1200 - a - b);
        int right = left + draw(&state, 601 - b - left);
        int period = PHASE_MIN + draw(&state, PHASE_MAX - PHASE_MIN + 1);
        int dt = g * PHASE_DEN;
        int start = FIRST * dt + draw(&state, dt);
        int bytes[2];
        bytes[0] = draw(&state, 256);
        bytes[1] = draw(&state, 256);
        int8_t code[LENGTH];
        memset(code, 1, sizeof code);
        int origin = -1;
        for (int k = 0; k <= 18; k++) {
            if (k == 9 || ((2 * bytes[k / 10] >> (k % 10)) & 1))
                continue;
            int t = start + k * period;
            for (int i = t / dt - 7; i <= t / dt + 7; i++) {
                int z = i * dt - t;
                if (z < (left - a) * PHASE_DEN || z > (right + b) * PHASE_DEN)
                    continue;
                if ((z < left * PHASE_DEN || z > right * PHASE_DEN) && !draw(&state, 2))
                    continue;
                code[i] = 0;
                if (origin < 0)
                    origin = k;
            }
        }
        if (origin < 0 || origin > 8)
            continue;
        EdgeDecision e = edge_read(code, LENGTH, g, (EdgeMotion){a, b});
        assert((e.origins & (1u << origin)) && "Preserve a hidden start despite following traffic");
        assert((e.byte < 0 || (!origin && e.byte == bytes[0])) &&
               "Keep the true character under all allowed edge movements");
        hidden += origin != 0;
        decided += e.byte >= 0;
    }
    assert(hidden && decided && "Exercise both missed starts and definitive answers");
}

static void geometry(void) {
    mixed_records();
    int known = 0, unique = 0;
    for (int phase = 0; phase < 201; phase += 15) {
        for (int byte = 0; byte < 256; byte++) {
            int8_t code[N];
            memset(code, 1, sizeof code);
            for (int k = 0; k <= 8; k++)
                if (!(2 * byte >> k & 1))
                    code[FIRST + (k * 6250 / 3 + phase) / 201] = 0;
            EdgeDecision e = edge_read(code, N, 201, (EdgeMotion){0});
            assert((e.origins & 1) && e.lit == (unsigned)(255 - byte) &&
                   "Preserve the true start and all forced bits");
            known += !e.hidden;
            unique += e.byte >= 0;
            if (!phase && byte == 0x40)
                assert(e.byte == byte && !e.universal &&
                       "Use local visibility when a split is absent");
            if (!phase && byte == 1)
                assert(!e.hidden && (e.origins & 256) && e.byte < 0 &&
                       "Check for an earlier hidden start before decoding");
        }
    }
    printf("single hits: %d with start, %d without, of 3584\n", known, unique);
    int8_t x[N];
    memset(x, 1, sizeof x);
    x[FIRST] = x[FIRST + 1] = x[FIRST + 2] = 0;
    assert(edge_read(x, N, 108, allowance).byte == 255 &&
           "Three hits span one cadence after losing 108 ticks");
    assert(edge_read(x, N, 108, (EdgeMotion){37, 72}).byte < 0 &&
           "Keep the open gap when the edges can retreat farther");
    x[FIRST + 9] = -1;
    assert(edge_read(x, N, 108, allowance).byte < 0 &&
           "Require intact records before interpreting silence");
}

static void survey(void) {
    for (int i = 0; i < 4; i++) {
        for (int drive = 30; drive <= 87; drive += drive == 60 ? 27 : 15) {
            compare(i, drive, 0, 0);
            compare(i, drive, 27, 0);
        }
        if (i)
            for (int k = 6; k <= 12; k += 6)
                compare(i, 30, 0, k);
    }
    for (int i = 0; i < 2; i++) {
        fingerprints(i);
        darkness(i, -1, 0);
        darkness(i, 0, 0);
        for (int up = 30; up <= 60; up += 15) {
            darkness(i, up, 0);
            darkness(i, up, 60);
        }
    }
}

void edge_trials(bool expanded) {
    geometry();
    ambiguity(.001);
    if (expanded) {
        ambiguity(.00025);
        consecutive();
        survey();
    }
}
