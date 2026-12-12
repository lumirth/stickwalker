#include "joint.h"
#include <assert.h>
#include <math.h>
#include <string.h>

enum { IDLE_LIMIT = 11 * PHASE_MAX / PHASE_DEN };

// Bound the difference between the first affected sample and the
// last possible data sample. T in [12275/6,12725/6] CPU cycles.
// Leave enough room before the earliest following start to acquire
// a prefix without borrowing any observations from the next byte.
void joint_begin(Joint *r, unsigned cadence, int quiet, int error) {
    assert(cadence >= 180 && cadence <= 600 && error >= 0 && error <= 2 && quiet >= 3 &&
           quiet < 10);
    *r = (Joint){.cadence = cadence, .quiet = quiet, .error = error};
    r->lead = (PHASE_SUPPORT / 2 + cadence - 1) / cadence;
    unsigned bound = 8 * PHASE_MAX + PHASE_DEN * PHASE_SUPPORT;
    r->deadline = (bound + PHASE_DEN * cadence - 1) / (PHASE_DEN * cadence);
    assert(PHASE_DEN * (r->deadline * cadence + PHASE_SUPPORT) < 10 * PHASE_MIN &&
           r->lead + r->deadline < sizeof r->code / sizeof *r->code);
    joint_mute(r);
    // Cold acquisition can begin halfway through data.
    r->blocked = true;
}

void joint_mute(Joint *r) {
    r->active = r->timed = false;
    // Half-duplex turn. Assume the reply starts after listening resumes.
    r->blocked = false;
    r->idle = r->longest = 0;
    r->used = r->lead;
    for (unsigned i = 0; i < r->lead; i++)
        r->code[i] = -1;
}

// Independent reduction for uninterrupted noiseless frames. Under a
// common threshold interval, first-hit indices differ from the slot
// separation by < one cadence. Eight slots of drift add <=300 cycles.
// Even at 600+300 the nearest nominal slot is unique.
static int runs(const Joint *r) {
    int byte = 255;
    for (unsigned i = r->lead + 1; i < r->used; i++) {
        if (r->code[i] >= r->quiet || r->code[i - 1] < r->quiet)
            continue;
        unsigned k = ((i - r->lead) * r->cadence * 3 + 3125) / 6250;
        if (!k || k > 8)
            return REFUSE;
        byte &= ~(1 << (k - 1));
    }
    return byte;
}

// Conditional on identical flashes and a stable response, two adjacent
// drops must belong to the same pulse. Its first-level interval spans
// at least one whole cadence. Every phase must then affect some gate.
// Without that evidence the first observed drop could itself be data.
static int decide(Joint *r) {
    unsigned span = 0, lost = 0, run = 0, gap = 0;
    int code[128];
    for (unsigned i = 0; i < r->used; i++) {
        code[i] = r->code[i];
        run = code[i] >= 0 && code[i] < r->quiet - 3 * r->error ? run + 1 : 0;
        gap = code[i] < 0 ? gap + 1 : 0;
        if (run > span)
            span = run;
        if (gap > lost)
            lost = gap;
    }
    // For per-reading error e, a measured drop >=3e+1 forces
    // true depth >=2e+1, so even the least favorable repeat
    // would measure >=e+1 and rule out a quiet reading.
    // A run of m drops at cadence G spans (m-1)G. A repeated
    // flash then touches at least m-1 gates anywhere on the grid.
    // Even an erasure cannot hide it if the longest gap is shorter.
    unsigned witness = span > r->longest ? span : r->longest;
    r->choices = phase_frame(code, r->used, r->cadence, r->quiet, r->error, witness > lost + 1);
    if (!r->choices.feasible) {
        r->inconsistent++;
        return REFUSE;
    }
    if (witness < 2) {
        r->unsupported++;
        return AMBIGUOUS_FRAME;
    }
    if (r->choices.flash & r->choices.blank) {
        r->ambiguous++;
        return AMBIGUOUS_FRAME;
    }
    if (!lost && !r->error) {
        assert(runs(r) == (int)r->choices.blank &&
               "Compare first drops against every compatible clock on intact frames");
        r->checked++;
    }
    if (span < 2)
        r->borrowed++;
    r->longest = witness;
    return (int)r->choices.blank;
}

int joint_observe(Joint *r, Sample x) {
    assert(x.missing || (x.code >= 0 && x.code <= 10));
    if (r->timed && fabs((x.center - r->last) * 240 - r->cadence) > .01) {
        joint_mute(r);
        r->blocked = true;
    }
    r->last = x.center;
    r->timed = true;
    int value = x.missing ? -1 : x.code;
    bool quiet = value >= r->quiet - r->error && value <= r->quiet + r->error;
    if (quiet) {
        if (r->idle <= IDLE_LIMIT / r->cadence)
            r->idle++;
    } else
        r->idle = 0;
    if (r->idle > r->deadline)
        r->blocked = false;
    if (r->idle * r->cadence > IDLE_LIMIT)
        r->longest = 0;
    if (!r->active) {
        if (x.missing || value > r->quiet + r->error) {
            r->blocked = true;
            r->longest = 0;
        }
        if (r->blocked || quiet) {
            memmove(r->code, r->code + 1, r->lead - 1);
            r->code[r->lead - 1] = value;
            return G5_LISTEN;
        }
        // Carry visibility only within a train of characters. Do not
        // use evidence from a previous burst after a quiet interval.
        r->active = true;
        r->starts++;
    }
    r->code[r->used++] = value;
    if (r->used <= r->lead + r->deadline)
        return G5_LISTEN;
    int result = decide(r);
    if (result < 0) {
        r->rejected++;
        r->longest = 0;
        r->blocked = true;
    }
    r->active = false;
    memmove(r->code, r->code + r->used - r->lead, r->lead);
    r->used = r->lead;
    return result;
}
