// Move a portion of the pull-down inside the exposure. The input is a
// single stream of light, including during the changes of electrical load.
#include "pad.h"
#include "peer.h"
#include "phase.h"
#include "sampling.h"
#include <assert.h>
#include <stdio.h>

enum { PERIOD = 600, READ = 548, PHASES = 200 };
typedef struct {
    InstrumentPad *pad;
    int first, length, tail;
} Pulls;

// beta changes the duration of the early pull. delta moves the final
// pull's onset. The release and read slots stay fixed in both cases.
static int sample(Pulls s, const Light *l, double release, int read, int beta, int delta) {
    InstrumentPad *p = s.pad;
    Node n = {.time = release, .charge = p->full};
    Load idle = {.background = p->pull.background};
    if (s.length) {
        advance(p->circuit, &n, l, idle, release + s.first / 240.);
        advance(p->circuit, &n, l, p->pull, release + (s.first + s.length + beta) / 240.);
    }
    advance(p->circuit, &n, l, idle, release + (read - s.tail - delta) / 240.);
    for (int i = 0; i < 10; i++) {
        advance(p->circuit, &n, l, p->pull, release + (read + i) / 240.);
        if (n.charge <= p->threshold)
            return i;
    }
    return 10;
}

static void flash(Light *l, double start, double power) {
    Emitter tx = koi6002ae.tx;
    tx.intensity = .001 * power;
    l->count = 0;
    transmit(l, (Path){1, 1}, tx, start, (uint8_t[]){255}, 1);
}

// Independent trajectory in volts for the equal-dose comparison on A.
// Use 4.5 us to fit an entire walker pulse on either side of the pull.
static int voltage_code(Pulls s, const Light *l) {
    Board b = ideal.board;
    b.physics.step = .00025;
    ReferenceNode n = {.volts = 3.3, .high = true};
    Load pull = {.conductance = 1000 / b.pull_kohm};
    evolve(&n, b, l, (Load){0}, s.first / 240.);
    evolve(&n, b, l, pull, (s.first + s.length) / 240.);
    evolve(&n, b, l, (Load){0}, (1080 - s.tail) / 240.);
    for (int i = 0; i < 10; i++) {
        evolve(&n, b, l, pull, (1080 + i) / 240.);
        if (!n.high)
            return i;
    }
    return 10;
}

static void order(void) {
    Light l = {0};
    InstrumentPad p;
    prepare_specimen(&p, 0);
    Pulls settings[] = {{&p, 12, 0, 45}, {&p, 12, 27, 18}, {&p, 528, 27, 18}, {&p, 990, 27, 18}};
    puts("equal dose early/late: final only, front, middle, back");
    for (double power = 2.25; power <= 18; power *= 2) {
        printf("%5.2f", power);
        for (int j = 0; j < 4; j++) {
            int pair[2];
            for (int i = 0; i < 2; i++) {
                flash(&l, i ? 2.55 : .3, power);
                pair[i] = sample(settings[j], &l, 0, 1080, 0, 0);
                assert(pair[i] == voltage_code(settings[j], &l) &&
                       "Check both circuit calculations before inferring pulse order");
            }
            assert((j == 2 || pair[0] == pair[1]) &&
                   "Keep equal-dose pulses indistinguishable when they share the same float");
            if (j == 2 && power == 9)
                assert(pair[1] < pair[0] && "Check the change in sensitivity across the pull");
            printf("    %d/%d", pair[0], pair[1]);
        }
        puts("");
    }
}

// Search during incoming traffic. Use a fresh group of gates at each
// setting. Every probe takes place on a later part of the same burst.
static int tune(Pulls s, const Light *l, unsigned *used) {
    unsigned span = quiet_span(PERIOD, 1);
    assert(span);
    int lo = 7, hi = 71;
    while (hi - lo > 1) {
        s.tail = (lo + hi) / 2;
        int peak = 0;
        for (unsigned i = 0; i < span; i++) {
            int x = sample(s, l, (*used)++ * PERIOD / 240., READ, 0, 0);
            if (x > peak)
                peak = x;
        }
        if (peak > 8)
            lo = s.tail;
        else
            hi = s.tail;
    }
    assert(hi < 71 && "Expand the final-pull search for this specimen");
    return hi;
}

// Enumerate actual pull timings. A repeated offset can be compared
// against itself. For a changing offset insist that even the largest
// illuminated code falls below the smallest possible quiet code.
typedef struct {
    int nominal, low_tail, high_tail, low_both, high_both, low_swap, high_swap;
    int tail[3];
} Range;

static Range variation(Pulls s, const Light *l, double release) {
    Range r = {.low_tail = 10, .low_both = 10, .low_swap = 10};
    int limit = s.length ? 1 : 0;
    for (int early = -limit; early <= limit; early++) {
        for (int late = -1; late <= 1; late++) {
            int x = sample(s, l, release, READ, early, late);
            if (!early) {
                r.tail[late + 1] = x;
                if (!late)
                    r.nominal = x;
                if (x < r.low_tail)
                    r.low_tail = x;
                if (x > r.high_tail)
                    r.high_tail = x;
            }
            if (early == -late) {
                if (x < r.low_swap)
                    r.low_swap = x;
                if (x > r.high_swap)
                    r.high_swap = x;
            }
            if (x < r.low_both)
                r.low_both = x;
            if (x > r.high_both)
                r.high_both = x;
        }
    }
    return r;
}

static void coverage(Pulls s, double power) {
    Light l = {0};
    Range q = variation(s, &l, 0);
    int hit = 0, two = 0, fixed = 0, varying = 0, independent = 0, exchanged = 0;
    for (int i = 0; i < PHASES; i++) {
        flash(&l, (i + .5) * PERIOD / (240. * PHASES), power);
        unsigned visible = 0;
        bool tail = false, both = false, swap = false;
        int drop = 0;
        for (int gate = 0; gate < 2; gate++) {
            Range r = variation(s, &l, gate * PERIOD / 240.);
            for (int j = 0; j < 3; j++)
                if (r.tail[j] < q.tail[j])
                    visible |= 1u << j;
            if (q.nominal - r.nominal > drop)
                drop = q.nominal - r.nominal;
            tail |= r.high_tail < q.low_tail;
            both |= r.high_both < q.low_both;
            swap |= r.high_swap < q.low_swap;
        }
        assert((!both || (tail && swap)) && (!tail || visible == 7) &&
               "Widening timing uncertainty cannot create a separation");
        hit += drop >= 1;
        two += drop >= 2;
        fixed += visible == 7;
        varying += tail;
        independent += both;
        exchanged += swap;
    }
    printf(" %5.2f  %3d %3d %3d %3d %3d", power, hit, two, fixed, varying, independent);
    if (s.length)
        printf(" %3d", exchanged);
    puts("");
}

// Shift the single pull by up to two bus ticks. Which observations
// could also have come from quiet? Compare the actual sets of codes,
// including holes. A hypothetical second observation dates the pull
// on a three-cycle grid. Grant a fixed clock phase and vary the
// difference between the electrical action and its marker each time.
typedef struct {
    int step, phase, skew;
    bool marker;
} PullClock;

static bool overlap(PullClock c, const int quiet[7], const int lit[7]) {
    for (int i = 0; i <= 6; i += c.step)
        for (int j = 0; j <= 6; j += c.step) {
            if (quiet[i] != lit[j])
                continue;
            if (!c.marker)
                return true;
            // Inclusive capture bins for the earlier and later action.
            // Shift one bus period to keep division nonnegative.
            int a = i < j ? i : j, b = i < j ? j : i;
            if ((3 + a + c.phase + c.skew) / 3 >= (3 + b + c.phase - c.skew) / 3)
                return true;
        }
    return false;
}

static void responses(Pulls s, const Light *l, int gate, int codes[7]) {
    for (int i = 0; i <= 6; i++)
        codes[i] = sample(s, l, gate * PERIOD / 240., READ, 0, -i);
}

static void timing(Pulls s, int unit) {
    Light l = {0};
    int quiet[7];
    responses(s, &l, 0, quiet);
    for (int i = 0; i <= 6; i++)
        assert(quiet[i] == 3 + i && "Place all quiet crossings inside the read window");
    printf("%c single pull %d cycles. Power, APB alone/marked/skew edge/skew center, "
           "CPU alone/marked at phases 0/1/2\n",
           'A' + unit, s.tail);
    const PullClock clocks[] = {
        {.step = 3},
        {.step = 3, .marker = true},
        {.step = 3, .marker = true, .skew = 1},
        {.step = 3, .marker = true, .skew = 1, .phase = 1},
        {.step = 1},
        {.step = 1, .marker = true},
        {.step = 1, .marker = true, .phase = 1},
        {.step = 1, .marker = true, .phase = 2},
    };
    enum { N = sizeof clocks / sizeof *clocks };
    for (double power = 2.25; power <= 36; power *= 2) {
        int count[N] = {0};
        for (int i = 0; i < PHASES; i++) {
            flash(&l, (i + .5) * PERIOD / (240. * PHASES), power);
            int a[7], b[7];
            responses(s, &l, 0, a);
            responses(s, &l, 1, b);
            bool distinct[N];
            for (int j = 0; j < N; j++) {
                distinct[j] = !overlap(clocks[j], quiet, a) || !overlap(clocks[j], quiet, b);
                count[j] += distinct[j];
            }
            assert((!distinct[0] || distinct[2]) && (!distinct[2] || distinct[1]) &&
                   distinct[1] == distinct[3] &&
                   "A centered marker must resolve all bus shifts even with one cycle of skew");
            for (int j = 5; j < N; j++)
                assert((!distinct[4] || distinct[j]) && (!distinct[j] || distinct[1]) &&
                       "Keep the full CPU delay set and its whole-bus subset consistent");
        }
        printf(" %5.2f", power);
        for (int j = 0; j < N; j++)
            printf(" %3d", count[j]);
        puts("");
    }
}

void shaping(void) {
    order();
    InstrumentPad p;
    Light l = {0};
    for (int unit = 0; unit < 2; unit++) {
        prepare_specimen(&p, unit);
        const int lengths[] = {0, 18, 27, 36};
        for (unsigned k = 0; k < sizeof lengths / sizeof *lengths; k++) {
            int early = lengths[k];
            Pulls s = {&p, 12, early, 0};
            unsigned used = 0;
            l.count = 0;
            s.tail = tune(s, &l, &used);
            int q = sample(s, &l, 0, READ, 0, 0);
            if (!early)
                timing((Pulls){&p, 0, 0, s.tail + q - 3}, unit);
            for (int i = 0; i < 32; i++) {
                l.count = 0;
                transmit(&l, (Path){1, 1}, koi6002ae.tx, i * 2.5 / 32, (uint8_t[]){0}, 1);
                unsigned gates = 0;
                assert(tune(s, &l, &gates) == s.tail && gates == used &&
                       "Revisit the unaffected-gate bound during the pull search");
            }
            printf("%c pulls %d + %d, quiet %d after %u gates. Power, one/two, common, varying, "
                   "independent, exchanged\n",
                   'A' + unit, early, s.tail, q, used);
            for (double power = 2.25; power <= 18; power *= 2)
                coverage(s, power);
        }
    }
}
