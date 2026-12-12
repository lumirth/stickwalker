#include "headroom.h"
#include "phase.h"
#include <assert.h>
#include <math.h>

// Same delay budget as the compact LX7 schedule. Allow a shorter
// measurement at fixed cadence by spending the surplus on recharge.
// Reserve 44 cycles of timestamp overhead and six for aligned writes
// within the 11-bit span of a compiled quiet probe.
enum { EARLIEST = 92, NORMAL = 149, LATEST = 323, LIMIT = 1997, STEP = 3 };

static int uncensored(QuietCount *count, void *ctx, int read, int lead) {
    int lo = 7, hi = read - lead;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (count(ctx, read, mid) == 10)
            lo = mid + 1;
        else
            hi = mid;
    }
    return count(ctx, read, lo) == 9 ? lo : 0;
}

// Find the last float length still giving a high at a selected read.
// Change only the time before enabling the pull, in whole bus ticks.
static int bracket(QuietCount *count, void *ctx, int read, int pull, int level) {
    int lo = 0, hi = (LIMIT - read) / STEP;
    if (count(ctx, read, pull) < level || count(ctx, read + STEP * hi, pull) >= level)
        return -1;
    while (hi - lo > 1) {
        int mid = (lo + hi) / 2;
        if (count(ctx, read + STEP * mid, pull) >= level)
            lo = mid;
        else
            hi = mid;
    }
    return STEP * lo;
}

Exposure place_reads(QuietCount *count, void *ctx, int divisor) {
    return place_after(count, ctx, divisor, 28);
}

Exposure place_after(QuietCount *count, void *ctx, int divisor, int lead) {
    assert(divisor >= 0 && lead >= 28 && lead <= EARLIEST - 7);
    int first = EARLIEST;
    // Look for two successive transitions. If the first leaves too
    // little room for the reserve, try one cycle less under pull.
    if (divisor) {
        // Keep the same maximum trial pull when reserving an early action.
        while (first - lead < NORMAL - 28 && count(ctx, first, first - lead) == 10)
            first += STEP;
        int pull = uncensored(count, ctx, first, lead);
        for (int i = 0; i < 2 && pull >= 7; i++, pull--) {
            int a = bracket(count, ctx, first, pull, 9);
            int b = bracket(count, ctx, first, pull, 8);
            if (a < 0 || b <= a)
                break;
            int steps = ((b - a) / STEP + divisor / 2) / divisor;
            int read = first + a - steps * STEP;
            if (read < first)
                continue;
            if (read > LATEST)
                read = LATEST;
            if (count(ctx, read, pull) == 9)
                return (Exposure){read < NORMAL ? 201 : read + 52, read, pull, first + a - read};
        }
    }
    int read = first > NORMAL ? first : NORMAL;
    int pull = uncensored(count, ctx, read, lead);
    return pull ? (Exposure){read + 52, read, pull, 0} : (Exposure){0};
}

Boundaries probe_boundaries(QuietCount *count, void *ctx, Exposure s) {
    Boundaries out = {0};
    assert(s.pull && count(ctx, s.read, s.pull) == 9);
    for (int d = 1; d <= 9; d++) {
        int extra = bracket(count, ctx, s.read, s.pull, 10 - d);
        if (extra < 0)
            break;
        out.extra[d] = extra;
    }
    return out;
}

Visibility visibility(const int8_t *code, int count, int quiet, int cadence) {
    assert(count >= 0 && count <= 128 && quiet > 0 && quiet <= 9 && cadence > 0 && cadence <= 600);
    Visibility result = {0};
    for (int i = 0; i < count; i++) {
        if (code[i] < 0 || code[i] >= quiet)
            continue;
        for (int j = 0; j < i; j++) {
            if (code[j] < 0 || code[j] >= quiet)
                continue;
            // The separation is k bit periods plus the difference
            // in response offsets. Even the nearest admissible slot
            // separation leaves at least this much width to explain.
            int dt = (i - j) * cadence * PHASE_DEN;
            int residual = dt;
            for (int k = 1; k <= 8; k++) {
                int distance = dt < k * PHASE_MIN   ? k * PHASE_MIN - dt
                               : dt > k * PHASE_MAX ? dt - k * PHASE_MAX
                                                    : 0;
                if (distance < residual)
                    residual = distance;
            }
            int depth = quiet - (code[i] > code[j] ? code[i] : code[j]);
            for (int d = 1; d <= depth; d++)
                if (result.width[d] < residual / PHASE_DEN)
                    result.width[d] = residual / PHASE_DEN;
        }
    }
    return result;
}

double retention(Exposure s, Boundaries b, int depth, double minimum_rc) {
    assert(depth >= 1 && depth <= 9 && minimum_rc > 0);
    if (!b.extra[1] || !b.extra[depth])
        return 1;
    // A lit low at the earlier read requires at least the missing
    // charge from an extra quiet float, discounted by the most
    // contraction possible from pull onset to that read.
    double earlier = s.pull + 9 - depth;
    double lower = b.extra[depth] * exp(-earlier / minimum_rc);
    return fmin(1, (b.extra[1] + STEP) / lower);
}
