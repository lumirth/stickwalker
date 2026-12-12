// What electrical question should we ask next? Each branch is an entire
// surviving set of worlds. Only the two observed edge times select a
// branch. No true state, byte, optical alignment or gain selects an action.
#include "peer.h"
#include "sampling.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { TIMES = 8, END_US = 100, PLAN = -1, PASSIVE = END_US };
typedef struct {
    Circuit c;
    double low, high, ambient;
    int mhz, lag;
} Rig;
typedef struct {
    Node n;
    int byte;
    double power, start;
    int fall, rise;
} Candidate;
typedef struct {
    int resolved, actions, deepest, first;
    int correct, wrong, ambiguous, absent;
} Result;

static void step(Rig b, Node *n, const Light *l, Load u, int to) {
    advance(b.c, n, l, u, (double)to / b.mhz);
    assert(!n->clipped);
}

// A high pad floats until the falling event or the requested timeout.
// Then pull down if needed. After detecting low, return to weak pull-up.
// Both reactions have a lag. Keep the residual state at every switch.
static void probe(Rig b, Candidate *v, int now, int wait) {
    int end = END_US * b.mhz;
    Light l;
    l.count = 0;
    Emitter tx = koi6002ae.tx;
    tx.intensity = v->power * .001;
    transmit(&l, (Path){1, 1}, tx, v->start, (uint8_t[]){v->byte}, 1);
    Node *n = &v->n;
    Load idle = {.background = b.ambient}, down = {b.ambient, 0, 1000. / 45, 0},
         up = {b.ambient, 3.3, 1000. / 45, 0};
    int i = now + wait;
    if (i > end)
        i = end;
    Node next = *n;
    advance(b.c, &next, &l, idle, (double)i / b.mhz);
    Load load = down;
    // During float the current only discharges. Bisect directly on
    // possible observation ticks. The continuous state is never rounded.
    if (next.charge <= b.low) {
        int a = now;
        while (i - a > 1) {
            int mid = (i + a) / 2;
            Node test = *n;
            advance(b.c, &test, &l, idle, (double)mid / b.mhz);
            if (test.charge <= b.low)
                i = mid;
            else
                a = mid;
        }
        load = idle;
    } else {
        *n = next;
        while (i < end && n->charge > b.low)
            step(b, n, &l, down, ++i);
    }
    // The terminal tick denotes "no such observation before deadline".
    v->fall = i;
    v->rise = end;
    if (i + b.lag >= end)
        return;
    i += b.lag;
    step(b, n, &l, load, i);
    while (i < end && n->charge < b.high)
        step(b, n, &l, up, ++i);
    v->rise = i;
    if (i + b.lag < end)
        step(b, n, &l, up, i + b.lag);
}

static int observed(const Candidate *a, const Candidate *b) {
    if (a->fall != b->fall)
        return a->fall - b->fall;
    if (a->rise != b->rise)
        return a->rise - b->rise;
    return 0;
}

static int order(const void *left, const void *right) {
    const Candidate *a = left, *b = right;
    int by_time = observed(a, b);
    return by_time ? by_time : a->byte - b->byte;
}

static int block(const Candidate *v, int n, int start) {
    int j = start + 1;
    while (j < n && v[j].fall == v[start].fall && v[j].rise == v[start].rise)
        j++;
    return j;
}

// Count unordered pairs with distinct bytes. Each edge group is
// sorted by byte. Uncertainty about arrival alone is free to survive.
static long long rivals(const Candidate *v, int n) {
    long long pairs = 0;
    for (int i = 0; i < n;) {
        int j = i + 1;
        while (j < n && v[i].byte == v[j].byte)
            j++;
        pairs += (long long)i * (j - i);
        i = j;
    }
    return pairs;
}

static void tree(Rig b, Candidate *set, int n, int now, int policy, int depth, Result *r,
                 Candidate *test, int count) {
    if (depth > r->deepest)
        r->deepest = depth;
    long long before = rivals(set, n);
    if (!before) {
        r->resolved += n;
        for (int i = 0; i < count; i++) {
            if (test[i].byte == set[0].byte)
                r->correct++;
            else
                r->wrong++;
        }
        return;
    }
    int end = b.mhz * END_US;
    if (now >= end) {
        r->ambiguous += count;
        return;
    }
    Candidate *best = malloc(n * sizeof *best), *trial = malloc(n * sizeof *trial);
    assert(best && trial);
    double score = -1;
    int choice = 0;
    // One-step lookahead. Evaluate all interventions on the SAME prior.
    // Score by rival pairs separated per elapsed tick. When none separate
    // yet, keep floating up to the last distinct action in this menu.
    for (int j = 0; j < (policy == PLAN ? 25 : 1); j++) {
        int wait = policy == PLAN ? j * b.mhz / 2 : policy * b.mhz;
        if (j && now + wait >= end)
            break;
        memcpy(trial, set, n * sizeof *set);
        for (int i = 0; i < n; i++)
            probe(b, trial + i, now, wait);
        qsort(trial, n, sizeof *trial, order);
        long long remain = 0, cost = 0;
        for (int i = 0; i < n;) {
            int k = block(trial, n, i);
            remain += rivals(trial + i, k - i);
            int finish = trial[i].rise + b.lag;
            cost += (long long)(k - i) * ((finish < end ? finish : end) - now);
            i = k;
        }
        bool passive = trial[n - 1].fall <= now + wait;
        double value = (double)(before - remain) / cost;
        if (value > score || score == 0) {
            score = value;
            choice = wait;
            Candidate *tmp = best;
            best = trial;
            trial = tmp;
        }
        if (passive)
            break;
    }
    free(trial);
    r->actions += n;
    if (depth == 0)
        r->first = choice;
    // Route unseen arrivals through the chosen action only. Never
    // let them vote on the intervention or an inferred byte.
    for (int i = 0; i < count; i++)
        probe(b, test + i, now, choice);
    if (count)
        qsort(test, count, sizeof *test, order);
    int cursor = 0;
    for (int i = 0; i < n;) {
        int k = block(best, n, i);
        while (cursor < count && observed(test + cursor, best + i) < 0) {
            cursor++;
            r->absent++;
        }
        int start = cursor;
        while (cursor < count && !observed(test + cursor, best + i))
            cursor++;
        tree(b, best + i, k - i, best[i].rise + b.lag, policy, depth + 1, r,
             test ? test + start : NULL, cursor - start);
        i = k;
    }
    r->absent += count - cursor;
    free(best);
}

static Rig sensor(double ambient) {
    Rig b = {.c = {3.3, 2, 1, .055}, .ambient = ambient, .mhz = 80, .lag = 4};
    b.low = charge(b.c, 1.55);
    b.high = charge(b.c, 1.75);
    return b;
}

// Common origin after a detected fall. Prepare by weak pull-up to the
// first observed rise and keep charging for the assumed response delay.
static Node initial(Rig b, int *now) {
    Light dark = {0};
    Node start = {.charge = b.low};
    Load up = {b.ambient, 3.3, 1000. / 45, 0};
    *now = 0;
    while (start.charge < b.high)
        step(b, &start, &dark, up, ++*now);
    *now += b.lag;
    step(b, &start, &dark, up, *now);
    return start;
}

static int run(double ambient, double power, int policy) {
    Rig b = sensor(ambient);
    int now;
    Node start = initial(b, &now);
    int n = 256 * TIMES * (power ? 1 : 2);
    Candidate *set = calloc(n, sizeof *set);
    assert(set);
    for (int i = 0; i < n; i++)
        set[i] = (Candidate){.byte = i / (n / 256),
                             .n = start,
                             .power = power ? power : ((i / TIMES) % 2 ? 9 : 2.25),
                             .start = 4. + i % TIMES};
    Result r = {0};
    Candidate *test = NULL;
    int held = 0;
    if (!power) {
        test = malloc(n * sizeof *test);
        assert(test);
        // Strictly between the planning points. No extrapolation.
        for (int i = 0; i < n; i++) {
            if (i % TIMES == TIMES - 1)
                continue;
            test[held] = set[i];
            test[held++].start += .5;
        }
    }
    tree(b, set, n, now, policy, 0, &r, test, held);
    printf("%5.2f %5.2f  %3d  %5.2f  %4d/%d  %.2f %d\n", ambient, power, policy,
           r.first / (double)b.mhz, r.resolved, n, (double)r.actions / n, r.deepest);
    if (test) {
        assert(r.correct + r.wrong + r.ambiguous + r.absent == held &&
               "Account for every off-grid case including unsupported histories");
        printf("    +0.5 us: %d correct, %d wrong, %d ambiguous, %d absent\n", r.correct, r.wrong,
               r.ambiguous, r.absent);
        free(test);
    }
    free(set);
    return r.resolved;
}

// Same command log, different electrical time of release. Can a flash
// erase the entire analog difference before either path gives an edge?
static void cancellation(void) {
    Rig b = sensor(.4);
    int now;
    Node a = initial(b, &now), extra = a;
    Light l = {0};
    Load idle = {.background = b.ambient};
    step(b, &a, &l, idle, now + 1);
    step(b, &extra, &l, (Load){b.ambient, 3.3, 1000. / 45, 0}, now + 1);
    double diff = extra.charge - a.charge;
    Emitter tx = koi6002ae.tx;
    double power = diff / (tx.width * b.c.sensitivity);
    tx.intensity = power * .001;
    step(b, &a, &l, idle, 4 * b.mhz);
    transmit(&l, (Path){1, 1}, tx, 1, (uint8_t[]){255}, 1);
    step(b, &extra, &l, idle, 4 * b.mhz);
    assert(a.charge > b.low && fabs(a.charge - extra.charge) < 1e-9 &&
           "Check equal net dose while both inputs stay above the falling threshold");
    printf("One extra pull-up tick: %.4f pC, %.4f uW/cm^2, %.3f us of background\n", diff, power,
           diff / b.ambient);
}

void feedback(bool plan) {
    cancellation();
    puts("ambient  light wait  first   resolved    mean/max questions (-1 planned, 100 passive, "
         "light 0 both)");
    for (int i = 0; i < 3; i++) {
        double ambient = (double[]){0, .3, .4}[i];
        for (double power = 2.25; power <= 9; power *= 4) {
            int passive = run(ambient, power, PASSIVE);
            if (!i && power == 2.25)
                assert(!passive && "Keep a silent edge history ambiguous");
            if (plan) {
                run(ambient, power, 5);
                run(ambient, power, 10);
                run(ambient, power, PLAN);
            }
        }
    }
    if (plan)
        run(.3, 0, PASSIVE);
    // Exercise action selection and held-out arrivals in the usual sweep.
    run(.3, 0, PLAN);
}
