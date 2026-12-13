#include "radio.h"

typedef struct {
    Probe run;
    void *context;
    Receiver result;
    int cost;
} Search;

static int absolute(int x)
{
    return x < 0 ? -x : x;
}

static int question(Search *s, Exposure gate, unsigned *period)
{
    uint16_t w[IR_CAL];
    s->run(s->context, gate, w);
    unsigned total = 0;
    int lo = IR_READS, hi = 0, sum = 0;
    // Skip the initial release. Use four pairs, spaced nearly half a bit.
    // Even as a peer joins discovery, a flash normally touches one of two.
    for (int i = 2; i < IR_CAL; ++i) {
        total += (w[i] - w[i - 1]) & IR_STAMP;
        if (i < 6) continue;
        int q = w[i] >> 12, other = w[i - 4] >> 12;
        if (other > q) q = other;
        if (q < lo) lo = q;
        if (q > hi) hi = q;
        sum += q;
    }
    unsigned g = (total + 4) / 8;
    if (period) *period = g;
    int q = (sum + 2) / 4;
    int cost = absolute(sum - 20) + 3 * (hi - lo);
    if (g >= 224 && g <= 520 && lo > 0 && hi < IR_READS && cost < s->cost) {
        s->cost = cost;
        s->result = (Receiver){gate, g, q, hi - lo};
    }
    return q;
}

static Exposure load(int n, int x)
{
    // Increasing x discharges more. Vary the length of the early
    // pull, leaving a float in the middle and a short, repeatable
    // falling slope just before the reads.
    if (x <= 0) return (Exposure){UP, UP, UP, 1, n - 2, 1};
    if (x < n) return (Exposure){UP, UP, OPEN, 1, n - x, x};
    if (x < 2*n) return (Exposure){UP, OPEN, OPEN, 2*n - x, x - n + 1, 1};
    if (x == 2*n) return (Exposure){OPEN, OPEN, OPEN, 1, n - 2, 1};
    if (x <= 2*n + 8) return (Exposure){OPEN, OPEN, DOWN, 1, n - (x - 2*n), x - 2*n};
    int early = x - 2*n - 8;
    if (early < n - 8) return (Exposure){DOWN, OPEN, DOWN, early, n - early - 8, 8};
    return (Exposure){DOWN, DOWN, DOWN, 1, n - 2, 1};
}

bool ir_aim(Receiver *rx, Probe probe, void *context)
{
    Search s = {.run = probe, .context = context, .cost = 100};
    unsigned a, b;
    question(&s, load(12, 24), &a);
    question(&s, load(84, 168), &b);
    if (b <= a || b - a > 288) return false;
    // Price a hardware loop on this core. The launch, APB writes,
    // bookkeeping and reads all contribute to the intercept.
    int scale = b - a;
    int target = 303;
    for (int pass = 0; pass < 3; ++pass) {
        int n = 12 + (target - (int)a) * 72 / scale;
        if (n < 15) n = 15;
        int lo = 0, hi = 3*n;
        int x = 2*n, q;
        Exposure test;
        for (;;) {
            test = load(n, x);
            q = question(&s, test, NULL);
            if (q == 5 || lo == hi) break;
            if (q > 5) lo = x + 1;
            else hi = x - 1;
            if (hi < lo) break;
            x = (lo + hi) / 2;
        }
        // Between APB settings the crossing may move through several
        // reads at once. Keep the load transitions and slide only the reads.
        for (int k = 0; k < 4 && s.cost > 0; ++k) {
            int move = q - 5;
            if (!move) break;
            test.after += move;
            if (test.after < 1) break;
            q = question(&s, test, NULL);
        }
        if (s.cost < 100) {
            *rx = s.result;
            return true;
        }
        if (x <= 1) target = 231;
        else if (x >= 3*n-1) target += 96;
        else target += 36;
    }
    return false;
}
