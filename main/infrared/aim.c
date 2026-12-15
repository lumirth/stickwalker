// Calibrate the whole circuit, including the bus and the pad. Only this
// file chooses the loads and delays. The same sampler answers each query
// and acquires the reply. See infrared/design.md for the tradeoffs.
#include "radio.h"
#include "diode.h"

// Two unoccupied contacts on the same socket give the local RC scale.
// Allow 100 ns for capacitive mismatch and a fifth of the empty swing
// for pulls and thresholds. This hint never gates a conversation.
Diode diode_state(const DiodeReading *r)
{
    if (r->bias == DIODE_CLAMPED) return DIODE_REVERSED;
    if (r->bias != DIODE_HELD) return DIODE_READY;
    unsigned empty = (swing(r->g4) + swing(r->g6)) / 2;
    return swing(r->g5) < empty + 24 + empty / 5 ? DIODE_MISSING : DIODE_READY;
}

enum {
    TARGET = 5,      // retain headroom for an earlier crossing
    NOMINAL = 309,   // ~1.29 us per bank
    LONG_BANK = 384, // 1.60 µs, just over five banks per bit
    DELAY_TEST = 72, // additional loop iterations in the timing probe
    PULL_ONLY = 7,
    NO_SOLUTION = 100
};

typedef struct {
    IrDuty duty;
    Probe probe;
    void *ctx;
    Receiver best;
    // Time in cycles scaled by DELAY_TEST to retain the fractional estimate.
    int price, base;
    int cost;
    bool brightening;
    int min_stride; // spacing on a free slope, or PULL_ONLY
} Search;

typedef struct {
    int mean, low, high, period;
} Reading;

static Reading ask(Search *s, Exposure gate)
{
    uint16_t w[IR_CAL];
    s->probe(s->ctx, gate, w);
    int sum = 0, lo = IR_READS, hi = 0;
    unsigned total = 0;
    // Two sightings four banks apart. Keep the higher count.
    // An isolated flash can only depress one of the two readings.
    for (int i = 2; i < IR_CAL; ++i) {
        total += (w[i] - w[i - 1]) & IR_STAMP;
        if (i < 6) continue;
        int q = w[i] >> 12, other = w[i - 4] >> 12;
        if (q < other) q = other;
        if (q < lo) lo = q;
        if (q > hi) hi = q;
        sum += q;
    }
    return (Reading){(sum + 2) / 4, lo, hi, (total + 4) / 8};
}

static int distance(int d) { return d < 0 ? -d : d; }

static bool coarse(const Search *s) { return s->price >= 3 * DELAY_TEST / 2; }

// At steady current, T_free = Q_to_trip / I. Voltage per count on
// the final open slope is Q_to_trip / C_at_trip times stride / T_free.
// The first ratio is about 1.2–2.1 V across the assembly study. Ask
// which spacing gives us roughly 7 mV or more, enough to span a
// small supply step in one or two reads. Allow another eighth at
// the finest spacing to retain gain in sunlight. On the slow clock
// a pull can cost ~30 mV per read. Prefer a 5 mV open landing at
// the widest spacing over losing the weak flash to that pull.
static int spacing(Search *s)
{
    static const struct { int stride, span; } steps[] = {
        {1, 192}, {2, 341}, {3, 512}, {5, 853}
    };
    for (unsigned i = 0; i < sizeof(steps) / sizeof(*steps); ++i) {
        int span = steps[i].stride == 5 && coarse(s) ? 1280 : steps[i].span;
        Exposure e = {OPEN, OPEN, OPEN, 1, 1, span - 80, 1};
        if (ask(s, e).mean <= 3) return steps[i].stride;
    }
    return PULL_ONLY;
}

// Reserve about 42 ns in which to advance a falling read. At
// 35 µA this is 1.46 pC of adjustment, more than a 1 µA shift
// over a nominal bank. Spend the rest of the pull early.
static int finish_time(const Search *s)
{
    return (10 * DELAY_TEST + s->price / 2) / s->price;
}

static int advance(const Search *s, int period)
{
    return (period - IR_PERIOD_MIN) * DELAY_TEST / s->price;
}

// A third more current brings an open crossing forward by a
// quarter of the integration time. Reserve that much travel on
// bright backgrounds. With an initial pull-down the useful exposure
// is about two thirds of the bank. Allow for a hand moving during
// discovery. Once exchanging, we can check quiet on every turn and
// budget 200 ns for a change within one turn.
static int travel(const Search *s, Exposure e, int period)
{
    if (e.start != DOWN) return period * DELAY_TEST / (4 * s->price);
    if (s->duty == IR_REPLY) return coarse(s) ? 24 : 48;
    // If the crossing has already moved earlier, price a 50% rise
    // in current. Losing a third of two thirds costs 2/9 of a bank.
    int unit = (s->brightening ? 9 : 6) * s->price;
    int span = (s->brightening ? 2 : 1) * period * DELAY_TEST;
    return (span + unit - 1) / unit;
}

static void consider(Search *s, Exposure e, Reading r)
{
    if (r.low < 3 || r.high > 7 || r.period < IR_PERIOD_MIN ||
        r.period > IR_PERIOD_MAX) return;
    // A 5% lamp can lengthen a free discharge by 10/95 from
    // crest to trough. The full bank bounds the discharge time.
    int reserve = (r.period * 2 + 18) / 19;
    if (!e.before) {
        if ((e.after - 1) * s->price >= reserve * DELAY_TEST &&
            r.period - IR_PERIOD_MIN >= reserve && IR_PERIOD_MAX - r.period >= reserve &&
            r.low >= 4 && r.high <= 6) {
            s->best = (Receiver){e, r.period, r.mean, r.high - r.low, 0, 0, s->duty};
            s->cost = 0;
        }
        return;
    }
    // Near balance a sustained pull-up can amplify that change.
    // Keep a usable open finish if even this much travel won't fit.
    if (e.start == UP && e.finish == UP && s->best.quiet >= 4 &&
        IR_PERIOD_MAX - r.period < reserve) return;

    // A controlled final slope and expensive reads can spend most of a
    // short flash on a single count. Integrate for more of the pulse.
    int cost = distance(TARGET - r.mean) * 4 + (r.high - r.low) * 5;
    // On a free discharge, the background alone sets the final
    // current. A count of quiet variation within tracking range
    // is cheap compared with giving up that gain for a steeper pull.
    if (e.finish == OPEN && r.low >= 4 && r.high <= 6) cost /= 3;
    int target = coarse(s) && e.start == DOWN ? LONG_BANK : 312;
    cost += distance(r.period - target) / 30;
    if (ir_direction(e) < 0) {
        if (e.after < 5 || r.low < 4 || r.high > 6) return;
        // Lengthen both pulls equally. If the falling pull wins, the
        // rising crossing is shallower and gives us more contrast.
        Exposure test = e;
        test.before += 3;
        test.after += 3;
        // At the earliest delay five quiet highs already buy one
        // count of travel. Keep that fall over a steeper return.
        // Four highs with no room to advance need the other edge.
        if (s->best.gate.start == DOWN && s->best.quiet >= 4 &&
            (s->best.gate.after > 1 || s->best.quiet >= TARGET) &&
            ask(s, test).mean > r.mean) return;
        cost += 5;
    } else if (e.finish == DOWN) {
        int margin = finish_time(s);
        cost += 10 + distance(e.after - margin) / 3;
        if (e.after < margin) cost += 2 * (margin - e.after);
        if (e.start == OPEN) cost += 4;
    } else {
        int target_time = travel(s, e, r.period);
        // Count the delay we can remove before falling below four
        // highs. On a widely spaced bank one more high buys five steps.
        int time = advance(s, r.period);
        int room = (e.after < time ? e.after : time) + (r.mean - 4) * e.stride;
        // Dimming moves the crossing later. At the long-period
        // limit a delay step costs at most 1/stride of a high.
        // Even a full bank of highs can still detect light. On
        // the early side a bank of lows is blind.
        int later = (IR_PERIOD_MAX - r.period) * DELAY_TEST / s->price +
                    (6 - r.mean) * e.stride;
        if (room < target_time) cost += target_time - room;
        if (later < target_time) cost += (target_time - later) / e.stride;
        if (e.stride > 1) cost += 2;
        if (e.start != UP && e.stride < s->min_stride) return;
    }
    if (cost < s->cost) {
        s->best = (Receiver){e, r.period, r.mean, r.high - r.low, 0, 0, s->duty};
        s->cost = cost;
    }
}

static void center(Search *s, Exposure e, Reading r)
{
    // Changing only the last delay moves the read head along the same
    // voltage trajectory. While clipped, search for the crossing.
    int lo = 1, hi = e.after + (e.start == OPEN ? 112 : 64);
    for (int i = 0; i < 9; i++) {
        consider(s, e, r);
        int shift = ir_direction(e) * (r.mean - TARGET);
        if (!shift) break;
        if (shift > 0)
            lo = e.after + 1;
        else
            hi = e.after - 1;
        if (lo > hi) break;
        int next = e.after + shift * e.stride;
        if (r.mean == IR_READS || !r.mean || next < lo || next > hi)
            next = (lo + hi) / 2;
        e.after = next;
        r = ask(s, e);
    }
    // Pay for the spacing the slope requires. Seeking a quieter
    // count by widening it further would also shrink the signal.
    // Aim at 4.5 highs and leave at least six steps of trim.
    if (e.finish == OPEN && s->min_stride > 1 && s->min_stride < PULL_ONLY) {
        int shift = 9 * (s->min_stride - 1) / 2;
        if (e.after < shift + 6) return;
        e.stride = s->min_stride;
        e.after -= shift;
        consider(s, e, ask(s, e));
    }
}

static int loops(Search *s, int cadence)
{
    int n = (cadence * DELAY_TEST - s->base) / s->price;
    return n < 19 ? 19 : n;
}

// Trade time on the initial load against time on the lighter one.
// With DOWN, a longer pull brings the crossing forward. With UP it
// pushes the crossing back. Hold the length of the bank fixed here.
static void balance(Search *s, Exposure base)
{
    int lo = 1, hi = (base.finish == OPEN ? base.after : base.during) - 1;
    while (lo <= hi) {
        int change = lo + (hi - lo) / 2;
        Exposure e = base;
        if (e.middle == UP)
            e.during += change;
        else
            e.before += change;
        if (e.finish == OPEN)
            e.after -= change;
        else
            e.during -= change;
        Reading r = ask(s, e);
        if ((r.mean > TARGET) == (base.start == DOWN))
            lo = change + 1;
        else
            hi = change - 1;
        if ((r.mean > 0 && r.mean < IR_READS) || lo > hi) {
            center(s, e, r);
            // On a shallow landing, the nearest two pull durations
            // can put the crossing on opposite sides of all eight
            // reads. Try centering from both directions.
            if (e.start == DOWN && e.finish == OPEN && coarse(s)) {
                int delta = r.mean > TARGET ? 1 : -1;
                Exposure adjacent = e;
                adjacent.before += delta;
                adjacent.after -= delta;
                if (s->cost > 4 && adjacent.before > 0 && adjacent.after > 0)
                    center(s, adjacent, ask(s, adjacent));
                // At two cycles per step, adjacent pulls can hit
                // the same APB edge. Back off by two to guarantee
                // a shorter pull and make room for wider reads.
                if (s->cost > 4 && s->min_stride > 1 &&
                    s->min_stride < PULL_ONLY && e.before > 2) {
                    e.before -= 2;
                    e.after += 2;
                    center(s, e, ask(s, e));
                }
            }
            return;
        }
    }
}

// A strong pull-down or a long delay instruction can spend a lot of
// charge in one read. Try the other edge of the Schmitt input.
// Find just enough initial pull to *pass* the falling crossing, add
// clearance, then center the reads on the return under a pull-up.
static void rising(Search *s)
{
    // The upward pull adds time beyond n. Budget 100 ns for it on
    // the slower schedule. A bank near 417 cycles would meet the
    // same part of every bit, even when the flashes split poorly.
    int n = loops(s, coarse(s) ? LONG_BANK - 24 : 325);
    Exposure e = {DOWN, OPEN, UP, 1, n, 1, 1};
    int lo = 1, hi = n;
    while (lo < hi) {
        int mid = (lo + hi) / 2;
        e.before = mid;
        e.during = n + 1 - mid;
        if (ask(s, e).mean) lo = mid + 1;
        else hi = mid;
    }
    e.before = lo;
    e.during = n + 1 - lo;
    // The search can run out of float without ever seeing a low.
    // Establish the fall before spending the extra discharge on
    // margin. Dimming during the next turn can otherwise keep the
    // Schmitt input high through the entire bank.
    int margin = (6 * DELAY_TEST + s->price / 2) / s->price;
    if (lo == n && ask(s, e).high) {
        e.before += margin;
        if (ask(s, e).high) return;
    }
    // 25 ns at 35 µA buys 0.88 pC beyond the observed low.
    e.before += margin;
    if (ask(s, e).mean > 1) return;
    e.after = 16;
    center(s, e, ask(s, e));
}

// A paired maximum hides low excursions. Insist on 48 individual
// readings here. A landing that dips once in ten banks slips through
// eight independent observations 43% of the time, through 48 only 0.6%.
static bool steady(Search *s, Exposure e)
{
    for (int i = 0; i < 6; ++i) {
        uint16_t w[IR_CAL];
        s->probe(s->ctx, e, w);
        for (unsigned j = 2; j < IR_CAL; ++j)
            if ((w[j] >> 12) != TARGET) return false;
    }
    return true;
}

// On the two-cycle schedule a bus clock lasts one and a half
// reads. Move one delay step from OPEN to DOWN. When that costs
// two highs instead of one, the earlier setting offers a sensitive
// landing. Recenter it in whole reads, keeping the original cadence
// as close as possible. See infrared/design.md.
static void trim(Search *s)
{
    Exposure e = s->best.gate;
    if (!coarse(s) || e.start != DOWN || e.middle != OPEN || e.finish == OPEN) return;
    Reading current = {0};
    int best = 8;
    // When the search used its last slot, preserve all the clearance
    // rising() established below the lower trip.
    if (e.finish == UP && e.during == 1) return;
    int first = e.finish == UP ? -1 : -3;
    for (int d = first; d <= 3; ++d) {
        Exposure next = e;
        next.before += d;
        next.during -= d;
        if (next.before < 1 || next.during < 1) continue;
        Reading previous = current;
        current = ask(s, next);
        int drop = previous.mean - current.mean;
        // Prefer a two-count step, then the closest candidate.
        // Keep the other half of the bus clock if it alone is quiet.
        int cost = distance(d - 1) + (drop < 2 ? 4 : 0);
        // For equally good rising edges keep the deeper discharge.
        if (d == 0 && e.finish == UP) ++cost;
        if (drop < 1 || previous.low != previous.high || previous.mean > 7 ||
            cost >= best) continue;
        --next.before;
        ++next.during;
        next.after += (previous.mean - TARGET) * ir_direction(next);
        // Keep a step of advance if we have it. At the minimum
        // delay, preserve access to both halves of the bus clock.
        int minimum = next.finish == UP ? 5 : (e.after > 1 ? 2 : 1);
        if (next.after < minimum) continue;
        Reading check = ask(s, next);
        if (check.low != TARGET || check.high != TARGET ||
            check.period < IR_PERIOD_MIN || check.period > IR_PERIOD_MAX) continue;
        if (steady(s, next)) {
            s->best = (Receiver){next, check.period, TARGET, 0, 0, 0, s->duty};
            best = cost;
        }
    }
}

static void try_stable(Search *s, Exposure e)
{
    Reading r = ask(s, e);
    if (r.period >= IR_PERIOD_MIN && r.period <= IR_PERIOD_MAX &&
        r.low == TARGET && r.high == TARGET && steady(s, e))
        s->best = (Receiver){e, r.period, TARGET, 0, 0, 0, s->duty};
}

// A stable five can be very close to a boundary. Vary the open
// interval by about a tenth of a bank to ask what a change of light
// would do. Multiples of three preserve APB phase and both pulls.
// If only one end crosses a boundary, move halfway toward the other
// end. Require a stable five there too.
static void center_float(Search *s)
{
    Receiver *r = &s->best;
    Exposure e = r->gate;
    // On either return a longer float removes more charge.
    // Both an earlier fall and a later rise cost us highs.
    if (e.start != DOWN || e.finish == OPEN || r->quiet != TARGET) return;
    int extension = 3 * ((int)r->period * DELAY_TEST / (60 * s->price));
    if (e.during <= 2 * extension) return;
    Exposure short_gate = e, long_gate = e;
    short_gate.during -= 2 * extension;
    long_gate.during += 2 * extension;
    Reading a = ask(s, short_gate), b = ask(s, long_gate);
    if (a.high > TARGET && b.low >= TARGET)
        e.during += extension;
    else if (b.low < TARGET && a.high <= TARGET)
        e.during -= extension;
    else
        return;

    try_stable(s, e);
}

// In the dark, the final pull also drains part of the flash. When
// it takes at least a third of the programmed pull time, trade some
// travel for gain. Move whole groups of three steps to preserve bus
// phase. Keep one step of advance and extend the float by one group
// (25 ns at two cycles per step). Keep the old timing if quiet moves.
static void shorten_tail(Search *s)
{
    Exposure e = s->best.gate;
    if (s->min_stride != PULL_ONLY || !coarse(s) ||
        e.start != DOWN || e.finish != DOWN || e.after < 5 ||
        e.before > 2 * e.after) return;
    int move = (e.after - 2) / 3 * 3;
    e.before += move;
    e.after -= move;
    e.during += 3;
    try_stable(s, e);
}

// In bright light the diode can still discharge against UP.
// Extend the assist by two bus clocks. That small discharge can
// move an uncertain crossing off the read boundary. Recenter by
// a whole read only when the old setting itself was unsteady.
static void extend_assist(Search *s)
{
    Receiver *r = &s->best;
    Exposure hold = r->gate;
    if (!coarse(s) || hold.middle != UP || hold.finish != OPEN) return;
    hold.during += 3;
    Reading extra = ask(s, hold);
    if (extra.mean != TARGET && (r->spread || r->quiet != TARGET || !steady(s, r->gate))) {
        --hold.during;
        extra = ask(s, hold);
        hold.after += (extra.mean - TARGET) * hold.stride;
        if (hold.after < 1) return;
        extra = ask(s, hold);
    }
    if (extra.high == TARGET && extra.low == TARGET && extra.period <= IR_PERIOD_MAX &&
        extra.period >= IR_PERIOD_MIN && steady(s, hold))
        *r = (Receiver){hold, extra.period, TARGET, 0, 0, 0, s->duty};
}

static bool aim(Receiver *rx, IrDuty duty, Probe probe, void *context, bool brightening)
{
    Search s = {.duty = duty, .probe = probe, .ctx = context,
                .cost = NO_SOLUTION, .brightening = brightening};
    // The difference prices the delay instruction. The intercept includes
    // recharge, bookkeeping, branch cost and register transactions.
    int a = ask(&s, (Exposure){OPEN, OPEN, OPEN, 1, 1, 10, 1}).period;
    int b = ask(&s, (Exposure){OPEN, OPEN, OPEN, 1, 1, 10 + DELAY_TEST, 1}).period;
    if (b - a < DELAY_TEST * 3 / 4 || b - a > 4 * DELAY_TEST) return false;
    s.price = b - a;
    s.base = DELAY_TEST * a - 12 * s.price;
    int n = loops(&s, NOMINAL);
    Exposure open = {OPEN, OPEN, OPEN, 1, 1, n - 2, 1};
    Reading r = ask(&s, open);
    // If the free discharge already passed the reads, its slope is
    // adequate. Otherwise find the shortest useful spacing. At one
    // cycle per step even a three-step spacing can sometimes land
    // on an entirely free discharge within the UART time budget.
    s.min_stride = r.mean == IR_READS ? spacing(&s) : 1;
    // At two cycles per read a weak flash can move the crossing
    // just two counts. Spend all the light on an open pin when
    // ambient can supply the slope. Eliminating three writes lets
    // us start reading earlier and avoids leaking signal through UP.
    if (coarse(&s) && s.min_stride == 1) {
        Exposure free = {OPEN, OPEN, OPEN, 0, 0, 40, 1};
        center(&s, free, ask(&s, free));
    }
    if (s.cost && (s.min_stride == 1 || (s.min_stride <= 3 && !coarse(&s))))
        center(&s, open, r);
    if (s.cost > 2 && r.mean < TARGET) {
        // Ambient light alone discharges the pad too soon. Oppose it,
        // then let it finish the job. Try the shortest possible hold
        // near the point where even steady pull-up can no longer keep up.
        balance(&s, (Exposure){UP, UP, OPEN, 1, 1, n - 2, 1});
        if (s.cost > 4) balance(&s, (Exposure){UP, OPEN, OPEN, 1, 1, n - 2, 1});
        if (s.cost >= 10) {
            Exposure brief = {UP, OPEN, OPEN, 1, 1, n - 2, 1};
            center(&s, brief, ask(&s, brief));
        }
        if (s.cost >= 10) {
            // Leave the assist before it can nearly balance the
            // diode. Budget ten cycles of trim above the storage limit.
            int short_bank = loops(&s, IR_PERIOD_MIN + 10);
            balance(&s, (Exposure){UP, UP, OPEN, 1, 1, short_bank - 2, 1});
            if (s.cost >= 10) {
                Exposure edge = {UP, UP, OPEN, 1, short_bank - 10, 9, 1};
                center(&s, edge, ask(&s, edge));
            }
        }
        if (s.cost >= 10) {
            Exposure quick = {UP, UP, OPEN, 1, 1, 1, 1};
            center(&s, quick, ask(&s, quick));
        }
        if (s.cost == NO_SOLUTION || s.best.quiet < 4 ||
            (s.best.gate.after == 1 && s.best.quiet < TARGET)) {
            // Even the earliest release from UP can leave us reading
            // too late. Try holding it through the crossing. Near balance
            // the voltage changes slowly, so spread the reads first.
            Exposure held = {UP, UP, UP, 1, 1, n - 2, 5};
            center(&s, held, ask(&s, held));
            if (s.cost == NO_SOLUTION) {
                held.stride = 1;
                center(&s, held, ask(&s, held));
            }
        }
    } else if (s.cost > 2 && r.mean == IR_READS) {
        // In low light, take charge off early to preserve the whole
        // signal. If the landing is too flat add a short final pull.
        if (s.min_stride != PULL_ONLY) balance(&s, (Exposure){DOWN, OPEN, OPEN, 1, 1, n - 2, 1});
        if (coarse(&s)) {
            n = loops(&s, LONG_BANK);
            if (s.min_stride != PULL_ONLY && s.cost > 2)
                balance(&s, (Exposure){DOWN, OPEN, OPEN, 1, 1, n - 2, 1});
        }
        int tail = finish_time(&s);
        if (s.cost > 4) balance(&s, (Exposure){DOWN, OPEN, DOWN, 1, n - tail - 1, tail, 1});
        if (s.cost >= 10) {
            if (!coarse(&s)) {
                n = loops(&s, 365);
                balance(&s, (Exposure){DOWN, OPEN, DOWN, 1, n - tail - 1, tail, 1});
            }
            rising(&s);
        }
        // A late pull attenuates all the integrated signal. Reserve
        // it for a board with no stable crossing on the other slopes.
        if (s.cost == NO_SOLUTION) {
            Exposure late = {OPEN, OPEN, DOWN, 1, n - tail - 1, tail, 1};
            center(&s, late, ask(&s, late));
        }
    }
    extend_assist(&s);
    trim(&s);
    center_float(&s);
    shorten_tail(&s);
    *rx = s.best;
    if (s.cost == NO_SOLUTION) return false;

    // Only a partial discharge followed by an open finish scores
    // differently on discovery. Keep a good setting in darkness
    // where a pull must supply the final slope for either purpose.
    if (s.min_stride == PULL_ONLY || rx->gate.start != DOWN) rx->duty = IR_EITHER;

    // While waiting for a partner the background can move a long way.
    // Spend the actual time between this landing and each cadence limit.
    // LOOP requires at least one step. No divisions in the listening loop.
    int earlier = advance(&s, rx->period);
    int later = (IR_PERIOD_MAX - rx->period) * DELAY_TEST / s.price;
    if (earlier > IR_ADVANCE) earlier = IR_ADVANCE;
    if (later > IR_RETARD) later = IR_RETARD;
    rx->min_after = rx->gate.after > earlier ? rx->gate.after - earlier : 1;
    rx->max_after = rx->gate.after + later;
    return true;
}

bool ir_aim(Receiver *rx, IrDuty duty, Probe probe, void *context)
{
    return aim(rx, duty, probe, context, false);
}

// Check the landing point while we still own the turn. The handset or
// a hand may have moved since the last exchange. A ten-bank query is
// normally enough. Search again only if the old slope has lost its range.
IrCheck ir_refresh(Receiver *rx, IrDuty duty, Probe probe, void *context)
{
    Search s = {.duty = duty, .probe = probe, .ctx = context};
    Reading r = ask(&s, rx->gate);
    IrCheck check = {r.low, r.high, IR_CENTERED};
    // A long wait favors travel. Reconsider the downward pull when
    // we take the turn, even if it still reads five in quiet.
    // A hand leaving the beam can consume the last few steps of
    // advance while we wait for a probe. Compare the new range with
    // the old center and spread before committing to a partial pull.
    bool earlier = duty == IR_DISCOVERY && rx->gate.start == DOWN &&
                   rx->gate.finish == OPEN &&
                   (r.high < rx->quiet || r.low + rx->spread < rx->quiet);
    if (earlier || r.low < 4 || r.high > 6 || (rx->duty != IR_EITHER && duty != rx->duty)) {
        Receiver candidate;
        if (aim(&candidate, duty, probe, context, earlier)) {
            *rx = candidate;
            check.action = IR_RETUNED;
        } else {
            check.action = IR_KEPT;
        }
    }
    return check;
}
