#include "infrared_decoder.h"
#include "ir_physics.h"
#include "infrared.h"

#include <string.h>
#ifdef IR_REFINE_DEBUG
#include <stdio.h>
#endif

/* Turns sampler readings into 8N1 bytes. docs/infrared-receiver.md gives the
 * physics; in short:
 *
 * A reading says the pad collected one trip charge between its release and its
 * crossing: photocharge plus, while the pad was pulled down, the pull-down's
 * charge. Taking the pull-down's share out leaves the photocharge q the reading
 * collected over its duration d.
 *
 * A byte is ten bit slots of T = 2083 cycles (115200 baud, within 2.5%). A slot
 * holding a 0 starts with a pulse of light; a slot holding a 1 is dark. The
 * start slot is a 0, the stop slot a 1, and the slot before the start is dark
 * too. Every pulse of a byte comes from the same emitter at the same distance,
 * so lit slots carry the same charge.
 *
 * The scan follows the background between bytes and looks for a start: a
 * reading, or two neighbours, with more charge than the background explains.
 * Once readings through the stop slot have arrived, the decision lays a slot
 * lattice over them. Each slot opens a pulse window at its onset; the rest of
 * the slot is its flank. A reading that touches a pulse window gives that slot
 * all its charge; a reading wholly in a flank measures the background there.
 * A slot's evidence is its pulse window's charge over the background of the
 * flanks either side. Light in a flank beyond what its neighbours show is light
 * where the byte has none. */

enum {
    RING_MASK = INFRARED_READING_RING - 1u,
    /* Bit periods: 115200 baud within +-2.5%. */
    BIT_MIN = 2031,
    BIT_NOMINAL = 2083,
    BIT_MAX = 2135,
    /* A lit run lasting longer than any pulse is background. A burst of
     * light that lasts longer than a pulse but ends within two bits is another
     * emitter (a remote control's carrier runs 1071 to 1667 cycles on and
     * repeats), where a lamp's level holds; for the next two milliseconds (a
     * remote's mark and space) a lone pulse may be its last, so a packet's
     * first byte then needs two lit slots. */
    LONGEST_PULSE = 900,
    FOREIGN_SPAN = 2 * 2083,
    FOREIGN_HOLD = 480000,
    /* A crossing this far past the release is inside a polling loop. */
    IN_LOOP_MIN = 16,
    LAST_POLL_MAX = 5,
    /* Startup readings to learn the noise from before framing, without a
     * measure_noise() call. */
    UNCALIBRATED_SAMPLES = 512
};

#define NO_PREVIOUS INT32_MIN

#ifdef IR_DECODER_TRACE
/* Host replay only (e2e/ir_replay.py): sees each reading as it is scanned and
 * each lattice the decoder settles on. */
void IR_DECODER_TRACE(const InfraredDecoder *decoder, const IrReading *r, int32_t background,
                      int32_t excess);
void IR_LATTICE_TRACE(const InfraredDecoder *decoder, uint32_t t0, int32_t period,
                      const int32_t *excess, int32_t amplitude, int verdict);
#endif

#ifdef IR_DECODER_COST
/* Host replay only: work counted by kind (see e2e/ir_replay.py's cost line). */
extern unsigned long long IR_DECODER_COST[6];
#define COST(kind, n) (IR_DECODER_COST[kind] += (n))
#else
#define COST(kind, n) ((void)0)
#endif
/* A measurement build keeps the decision's steps apart, so the census can
 * price each. */
#ifdef IR_DECODER_COST
#define PRICED __attribute__((noinline))
#else
#define PRICED
#endif
enum { COST_READINGS, COST_DECIDES, COST_FITS, COST_VISITS, COST_TRACKED, COST_TRACKED_FITS };

static inline IrReading *slot(InfraredDecoder *d, uint32_t index)
{
    return &d->ring[index & RING_MASK];
}

static void reset_ring(InfraredDecoder *decoder)
{
    decoder->restarted = true;
    decoder->pushed = 0;
    decoder->scanned = 0;
    decoder->pending = false;
    decoder->prev_s = NO_PREVIOUS;
    decoder->x1 = decoder->x2 = 0;
    decoder->run_sign = 0;
    decoder->noise_pending_valid = false;
    decoder->track_valid = false;
    decoder->resync = false;
}

void infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    decoder->q_v_allow = IR_MIN_CHARGE_THRESHOLD;
    decoder->slot_allow = IR_MIN_CHARGE_THRESHOLD;
    decoder->prev_s = NO_PREVIOUS;
}

void infrared_decoder_set_pad_probe(InfraredDecoder *decoder, uint32_t floating_blocks,
                                    uint16_t probe_dur, uint16_t probe_flt)
{
    decoder->direct_pulled = (floating_blocks == 0u);
    decoder->floating_blocks = (uint16_t)floating_blocks;
    decoder->probe_dur = probe_dur;
    decoder->probe_flt = probe_flt;
}

/* Readings carry their own window; the decoder notices a change in-band. */
void infrared_decoder_set_window(InfraredDecoder *decoder, uint32_t floating_blocks)
{
    decoder->direct_pulled = (floating_blocks == 0u);
}

void infrared_decoder_rearm(InfraredDecoder *decoder)
{
    reset_ring(decoder);
}

/* ---- Noise floors ----------------------------------------------------------
 * Quiet excess is noise: supply ripple on the trip charge, comparator noise,
 * poll timing as core 0's activity delays core 1's polls, flicker. A floor
 * clears its 99.9th percentile with a factor of two (a real StickS3 after a
 * transfer shows q99 ~300, q99.9 ~1400 and a maximum ~2300 over 6600 quiet
 * readings: the 99th percentile alone would let the tail through).
 * Two floors follow the quiet line from startup on, because the noise moves:
 * one for a reading's excess (the scan's start), one for three neighbours'
 * (a slot's charge, which a pulse window gathers from two to four readings).
 * Each follower (in 1/64 charge) steps up 4000 on a value above it and down 4
 * on one below, so it settles where 0.1% of values exceed it.
 * Only the quiet line feeds them: an unlit reading more than a bit after the
 * last lit one, fed once the reading after it is unlit too. Readings at a
 * pulse's edges hold sub-threshold signal; fed, they ratchet the floor up
 * until it swallows the signal. */

enum { NOISE_FRAC_BITS = 6, NOISE_STEP_UP = 4000 };

static inline int32_t floor_of(int32_t q999)
{
    int32_t floor = 2 * (q999 >> NOISE_FRAC_BITS) + 512;
    if (floor < IR_MIN_CHARGE_THRESHOLD) floor = IR_MIN_CHARGE_THRESHOLD;
    if (floor > IR_Q_SCALE / 2) floor = IR_Q_SCALE / 2;
    return floor;
}

static inline void set_floor(InfraredDecoder *decoder)
{
    decoder->q_v_allow = floor_of(decoder->noise_q999);
    decoder->slot_allow = floor_of(decoder->noise_s999);
}

static inline int32_t follow_quantile(int32_t q, int32_t value)
{
    if (value > (q >> NOISE_FRAC_BITS)) return q + NOISE_STEP_UP;
    return q > 4 ? q - 4 : 0;
}

static inline void observe_noise(InfraredDecoder *decoder, const IrReading *r, int32_t excess,
                                 int32_t slot_excess, bool lit)
{
    if (lit) {
        decoder->noise_pending_valid = false;
        decoder->lit_seen = true;
        decoder->last_lit_crossing = r->crossing;
        return;
    }
    if (decoder->noise_pending_valid) {
        decoder->noise_q999 = follow_quantile(decoder->noise_q999, decoder->noise_pending);
        decoder->noise_s999 = follow_quantile(decoder->noise_s999, decoder->slot_pending);
        set_floor(decoder);
    }
    decoder->noise_pending = excess;
    decoder->slot_pending = slot_excess;
    decoder->noise_pending_valid =
        !decoder->lit_seen || (uint32_t)(r->release - decoder->last_lit_crossing) > BIT_MAX;
}

/* ---- Photometry ------------------------------------------------------------
 * The pad crossed somewhere in the poll gap before the sampler saw it: place
 * the crossing mid-gap, where the error is at most half the gap either way. A
 * reading that crossed while floating collected exactly one trip charge of
 * light. One pulled for p cycles collected the trip charge less the
 * pull-down's r_pd * p. */
static inline int32_t reading_rate(int32_t q, int32_t d)
{
    if ((uint32_t)d < (uint32_t)IR_R_SCALE_DIV_LEN) {
        return (int32_t)(((int64_t)q * IR_R_SCALE_DIV[d]) >> 16);
    }
    return (int32_t)(((int64_t)q << 8) / d);
}

static inline __attribute__((always_inline)) void
push(InfraredDecoder *restrict decoder, const InfraredObservation *restrict obs)
{
    /* Everything is read before the reading is written: the ring's stores
     * cannot change the observation or the pad. */
    const uint32_t end = obs->end_cycle;
    const int32_t dur = obs->duration;
    const uint32_t flt = obs->floating_cycles;
    const uint32_t blocks = obs->floating_blocks;
    const int32_t r_pd = decoder->r_pd;
    const uint32_t k = decoder->pushed;
    int32_t d_hi = dur - IR_TRAIL_CYCLES;
    int32_t gap = obs->sample_gap_cycles;
#ifndef IR_DECODER_REFERENCE
    if (__builtin_expect(gap <= LAST_POLL_MAX && d_hi >= LAST_POLL_MAX + 3, 1)) {
        /* An unstalled poll: none of the limits below can apply. */
        if (gap < 2) gap = 2;
    } else
#endif
    {
        if (d_hi < 6) d_hi = 6;
        if (gap < 2) gap = 2;
        /* infrared_measure.S reports, for a crossing inside a polling loop, the
         * loop's minimum gap plus every stall in the loop, since it cannot know
         * which poll a stall delayed. The crossing lies only within the last
         * poll's interval: two cycles plus at most three of stall. A crossing at
         * the first read or at the pull-down switch reports the true interval
         * since the cycle before, and keeps it. */
        bool first_read = d_hi - gap < IN_LOOP_MIN;
        bool at_switch = blocks != 0u && flt != 0u && d_hi - (int32_t)flt <= gap + 4;
        if (!first_read && !at_switch && gap > LAST_POLL_MAX) gap = LAST_POLL_MAX;
        if (gap > d_hi - 3) gap = d_hi - 3;
    }
    const int32_t d = d_hi - (gap >> 1);
    const uint32_t release = end - (uint32_t)dur;
    int32_t q = IR_Q_SCALE;
    int32_t u = 0;
    if (blocks == 0u || flt != 0u) {
        int32_t p = d - (int32_t)flt;
        if (p < 0) p = 0;
        q = IR_Q_SCALE - ir_mul_shr8(r_pd, p);
        u = ir_mul_shr8(r_pd, gap) >> 1;
    }
    decoder->pushed = k + 1u;
    IrReading *r = &decoder->ring[k & RING_MASK];
    r->release = release;
    r->crossing = release + (uint32_t)d;
    r->q = q;
    r->u = u;
    r->gap = (uint16_t)gap;
#ifdef IR_DECODER_TRACE
    IR_DECODER_TRACE(decoder, r, decoder->r_bg, q - ir_mul_shr8(decoder->r_bg, d));
#endif
}

/* ---- The scan ----------------------------------------------------------------
 * Between bytes the background is the light rate of unlit readings, followed
 * with a time constant of eight readings. A level that holds longer than any
 * pulse is background too: a lamp switching, a PWM dimmer's edge.
 * A byte may start at a reading whose excess, alone or with the reading before
 * it (a pulse split across two), clears one and a half noise floors, where the
 * reading before did not. The excess is the least the poll gap allows: a
 * stalled poll does not read as light. */
static inline __attribute__((always_inline)) bool scan_one(InfraredDecoder *decoder, uint32_t k)
{
    IrReading *r = slot(decoder, k);
    int32_t d = (int32_t)(r->crossing - r->release);
    int32_t bg = decoder->r_bg;
    int32_t u = r->u + (ir_mul_shr8(bg > 0 ? bg : 0, r->gap) >> 1);
    int32_t x = r->q - ir_mul_shr8(bg, d) - u;
    decoder->settled_cycle = r->crossing;
    int32_t floor = decoder->q_v_allow;
    int32_t thresh = floor + (floor >> 1);
    bool lit = x > thresh;
    int32_t xp = decoder->x1;
    int32_t s = (xp > 0 && x > 0) ? x + xp : x;
    int32_t s3 = x + xp + decoder->x2;
    /* A level held longer than any pulse, brighter or darker, is background:
     * take it as the background from here. */
    int8_t sign = lit ? 1 : (x < -thresh ? -1 : 0);
    if (__builtin_expect(sign != decoder->run_sign, 0)) {
        decoder->run_sign = sign;
        decoder->run_release = r->release;
    }
    if (__builtin_expect(sign && (int32_t)(r->crossing - decoder->run_release) > LONGEST_PULSE, 0)) {
        int32_t rate = reading_rate(r->q, d);
        if (sign > 0) {
            decoder->bright_since = decoder->run_release;
            decoder->bright_valid = true;
        } else if (decoder->bright_valid &&
                   (int32_t)(decoder->run_release - decoder->bright_since) < FOREIGN_SPAN) {
            decoder->foreign_until = r->crossing + FOREIGN_HOLD;
            decoder->foreign_seen = true;
            decoder->bright_valid = false;
        } else {
            decoder->bright_valid = false;
        }
        decoder->r_bg = rate;
        decoder->run_sign = 0;
        x = r->q - ir_mul_shr8(rate, d) - (r->u + (ir_mul_shr8(rate > 0 ? rate : 0, r->gap) >> 1));
        lit = false;
        s = x;
        s3 = x;
    } else if (!lit) {
        decoder->r_bg = bg + ((reading_rate(r->q, d) - bg) >> 3);
    }
    r->x = x;
    decoder->x2 = xp;
    decoder->x1 = x;
    observe_noise(decoder, r, x, s3, lit);
    if (__builtin_expect(decoder->resync, 0)) {
        if (lit) decoder->resync_until = r->crossing + 10u * BIT_MAX;
        if ((int32_t)(r->release - decoder->resync_until) > 0) decoder->resync = false;
    }
    bool start = decoder->background_ready && !decoder->resync && s > thresh &&
                 (decoder->prev_s == NO_PREVIOUS || decoder->prev_s <= thresh);
    decoder->prev_s = s;
    if (__builtin_expect(!decoder->background_ready, 0)) {
        if (!decoder->measuring && ++decoder->noise_count >= UNCALIBRATED_SAMPLES) {
            decoder->background_ready = true;
        }
    }
    return start;
}

/* ---- The lattice -------------------------------------------------------------
 * A lattice is an onset t0, a bit period T and a pulse window W. Slot k
 * (k = -1 for the slot before the start through 9 for the stop) has onset
 * c_k = t0 + k T; its pulse window opens LEAD before the onset and runs W, and
 * its flank runs from there to the next slot's window. The sweep covers the
 * flank before slot -1 through the stop slot's flank: windows F_-2, then
 * P_k, F_k for each slot.
 *
 * The pulse window holds the pulse, its edge jitter and most of the diode's
 * tail. How long it must be belongs to the transmitter (390 cycles for a Stick,
 * longer for some drivers, saturation recovery on strong light), so the
 * packet's first byte chooses it from WINDOWS. */

enum {
    SLOTS = 11,
    SWEEP_WINDOWS = 2 * SLOTS + 1,
    LEAD = 48,
    /* A flank measures the background once its readings span this long. */
    FLANK_MIN = 160,
    /* The onset grid's step: the light's centroid places the lattice within it. */
    ONSET_STEP = 96,
    BIT_STEP = 13
};

static const int16_t WINDOWS[3] = {760, 1100, 1450};

#define LIT_SHARE 0.42f
enum { SEEK_PASSES = 4 };
/* What a step in the background must explain, in squared noise: four
 * standard deviations' worth. */
#define STEP_EVIDENCE 16.0f

typedef struct {
    float q[SWEEP_WINDOWS], d[SWEEP_WINDOWS];
    /* Each pulse window's charge and time, weighted by where in the window
     * they fell: the light's centroid is the first less the background's
     * share of the second. */
    float tq[SLOTS], td[SLOTS];
} Sweep;

typedef struct {
    uint32_t t0;
    int32_t period;
    int32_t window;
    float score;
} Lattice;

typedef struct {
    float e[SLOTS];      /* each slot's pulse window charge over its background */
    float light[SLOTS];  /* the light's centroid past the slot's window opening, cycles */
    float a;             /* one pulse's charge */
    float flank_rate;    /* the stop slot's flank's background rate per cycle; < 0 if unmeasured */
    uint32_t lit;        /* bit k + 1 for slot k */
    int verdict;         /* 1 byte; 2 no start; 3 slot -1 lit; 4 stop lit;
                            5 light in a flank; 6 a slot neither lit nor dark;
                            7 a slot darker than the background;
                            8 a lone start while another emitter is on the line */
} Judgement;

/* The first reading of the sweep: the earliest held that crosses after t. */
static uint32_t first_after(InfraredDecoder *decoder, uint32_t from, uint32_t t)
{
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    uint32_t i = from;
    if (i > decoder->pushed) i = decoder->pushed;
    if (i < oldest) i = oldest;
    while (i > oldest && (int32_t)(slot(decoder, i - 1u)->crossing - t) > 0) i--;
    while (i < decoder->pushed && (int32_t)(slot(decoder, i)->crossing - t) <= 0) i++;
    return i;
}

/* Every reading's charge goes to one window: the pulse window it touches (in
 * proportion, in the rare case it touches two), else the flank that holds it
 * whole. Readings that run past the sweep's ends are left out. */
PRICED static void sweep(InfraredDecoder *decoder, const Lattice *l, Sweep *s, uint32_t hint)
{
    int32_t T = l->period, W = l->window;
    uint32_t origin = l->t0 - (uint32_t)(2 * T - W + LEAD);
    int32_t edge[SWEEP_WINDOWS + 1];
    edge[0] = 0;
    for (int j = 0; j < SLOTS; ++j) {
        edge[1 + 2 * j] = (j + 1) * T - W;
        edge[2 + 2 * j] = (j + 1) * T;
    }
    edge[SWEEP_WINDOWS] = (SLOTS + 1) * T - W;
    memset(s, 0, sizeof(*s));
    uint32_t i = first_after(decoder, hint, origin);
    int w = 0;
    unsigned visits = 0;
    for (; i < decoder->pushed; ++i) {
        const IrReading *r = slot(decoder, i);
        int32_t rs = (int32_t)(r->release - origin), re = (int32_t)(r->crossing - origin);
        if (rs >= edge[SWEEP_WINDOWS]) break;
        visits++;
        while (w < SWEEP_WINDOWS - 1 && edge[w + 1] <= rs) w++;
        int last = w;
        while (last < SWEEP_WINDOWS - 1 && edge[last + 1] < re) last++;
        int p0 = (w & 1) ? w : w + 1;
        int p1 = (last & 1) ? last : last - 1;
        if (p0 <= p1) {
            if (p0 == p1) {
                float at = (float)((rs + re) / 2 - edge[p0]);
                s->q[p0] += (float)r->q;
                s->d[p0] += (float)(re - rs);
                s->tq[p0 >> 1] += (float)r->q * at;
                s->td[p0 >> 1] += (float)(re - rs) * at;
            } else {
                /* Touches two pulse windows: split at the flank between. */
                for (int p = p0; p <= p1; p += 2) {
                    int32_t a = p > p0 ? edge[p - 1] : rs;
                    int32_t b = p < p1 ? edge[p + 2] : re;
                    if (a < rs) a = rs;
                    if (b > re) b = re;
                    if (b <= a) continue;
                    float part = (float)r->q * (float)(b - a) / (float)(re - rs);
                    float at = (float)((a + b) / 2 - edge[p]);
                    s->q[p] += part;
                    s->d[p] += (float)(b - a);
                    s->tq[p >> 1] += part * at;
                    s->td[p >> 1] += (float)(b - a) * at;
                }
            }
        } else if (rs >= 0 && re <= edge[SWEEP_WINDOWS]) {
            s->q[w] += (float)r->q;
            s->d[w] += (float)(re - rs);
        }
    }
    COST(COST_FITS, 1);
    COST(COST_VISITS, visits);
    (void)visits;
}

static float median(float *v, int n)
{
    for (int i = 1; i < n; ++i) {
        float x = v[i];
        int k = i;
        while (k > 0 && v[k - 1] > x) {
            v[k] = v[k - 1];
            --k;
        }
        v[k] = x;
    }
    return (n & 1) ? v[n / 2] : 0.5f * (v[n / 2 - 1] + v[n / 2]);
}

static float lower_quartile(float *v, int n)
{
    median(v, n);
    return v[n / 4];
}

/* The background under each slot and flank, as a rate per cycle. */
typedef struct {
    float slot[SLOTS];
    float flank[SLOTS + 1];
    float spread[SLOTS];  /* half the step a slot holds, if one falls in it */
} Background;

/* Before the lit slots are known: every flank counts, and a pulse's tail only
 * adds light, so the dimmer flanks (the lower quartile) of each half of the
 * byte stand for the background, joined by a line. */
static void background_rough(const Sweep *s, int32_t T, int32_t W, float fallback, Background *g)
{
    float lo[SLOTS + 1], hi[SLOTS + 1];
    int nlo = 0, nhi = 0;
    for (int f = 0; f <= SLOTS; ++f) {
        if (s->d[2 * f] < (float)FLANK_MIN) continue;
        float rate = s->q[2 * f] / s->d[2 * f];
        if (f < SLOTS / 2 + 1) lo[nlo++] = rate;
        else hi[nhi++] = rate;
    }
    float b0 = fallback, slope = 0.0f;
    if (nlo && nhi) {
        float mlo = lower_quartile(lo, nlo), mhi = lower_quartile(hi, nhi);
        /* The halves' middles: flanks 0..5 and 6..11, at slot -1.5 and 4.5. */
        float tlo = 3.0f * (float)T - 0.5f * (float)(T + W);
        float thi = tlo + 6.0f * (float)T;
        slope = (mhi - mlo) / (thi - tlo);
        b0 = mlo - slope * tlo;
    } else if (nlo) {
        b0 = lower_quartile(lo, nlo);
    } else if (nhi) {
        b0 = lower_quartile(hi, nhi);
    }
    for (int k = 0; k < SLOTS; ++k) {
        g->slot[k] = b0 + slope * (float)((k + 1) * T - W / 2);
        g->spread[k] = 0.0f;
    }
    for (int f = 0; f <= SLOTS; ++f) g->flank[f] = b0 + slope * ((float)((f + 1) * T - W) - 0.5f * (float)(T - W));
}

/* Once the lit slots are known. A photodiode carries a pulse's light on for a
 * while after it (17% of the peak decaying over 450 cycles, after strong
 * light): when the flanks after lit slots read brighter than those after dark
 * ones, only the latter measure the background. The background holds between
 * steps (a lamp's PWM edge, one switching on): the flanks are fit as levels,
 * each run of at least two flanks, and a step costs what it must explain, the
 * slot floor squared, so noise makes none. A slot takes its level, or the mean
 * of the two either side when a step falls in it. */
static void background_fit(const Sweep *s, uint32_t after_lit, float fallback, float scale,
                           float reading_noise, Background *g)
{
    float rate[SLOTS + 1], w[SLOTS + 1];
    int8_t at[SLOTS + 1];
    bool tail[SLOTS + 1];
    int n = 0;
    float lit_r[SLOTS + 1], dark_r[SLOTS + 1];
    int nl = 0, nd = 0;
    for (int f = 0; f <= SLOTS; ++f) {
        if (s->d[2 * f] < (float)FLANK_MIN) continue;
        rate[n] = s->q[2 * f] / s->d[2 * f];
        /* A flank's rate errs by a reading's noise over its time. */
        w[n] = s->d[2 * f] * s->d[2 * f];
        tail[n] = (after_lit >> f) & 1u;
        if (tail[n]) lit_r[nl++] = rate[n];
        else dark_r[nd++] = rate[n];
        at[n++] = (int8_t)f;
    }
    /* Drop the flanks after lit slots if they carry a tail: more light than
     * a reading's noise over a flank. */
    float flank_d = scale > 0.0f ? scale : 1.0f;
    if (nl && nd && (median(lit_r, nl) - median(dark_r, nd)) * flank_d > reading_noise) {
        int m = 0;
        for (int i = 0; i < n; ++i) {
            if (tail[i]) continue;
            rate[m] = rate[i];
            w[m] = w[i];
            at[m++] = at[i];
        }
        n = m;
    }
    if (n == 0) {
        for (int k = 0; k < SLOTS; ++k) {
            g->slot[k] = fallback;
            g->spread[k] = 0.0f;
        }
        for (int f = 0; f <= SLOTS; ++f) g->flank[f] = fallback;
        return;
    }
    /* Levels by dynamic programming over weighted prefix sums, in units of
     * the noise (charge over a reading's noise): cost[i] is the least cost of
     * the first i flanks, and a step must buy STEP_EVIDENCE. */
    float inv = 1.0f / (reading_noise * reading_noise);
    float sw[SLOTS + 2], sum[SLOTS + 2], sq[SLOTS + 2];
    sw[0] = sum[0] = sq[0] = 0.0f;
    for (int i = 0; i < n; ++i) {
        float wi = w[i] * inv;
        sw[i + 1] = sw[i] + wi;
        sum[i + 1] = sum[i] + wi * rate[i];
        sq[i + 1] = sq[i] + wi * rate[i] * rate[i];
    }
    float cost[SLOTS + 2];
    int8_t cut[SLOTS + 2];
    float penalty = STEP_EVIDENCE;
    cost[0] = -penalty;
    for (int i = 1; i <= n; ++i) {
        cost[i] = 1e30f;
        cut[i] = 0;
        for (int j = 0; j < i; ++j) {
            int len = i - j;
            /* A level of one flank only at an end (a step at the byte's edge):
             * inside, a lone flank is more likely a late crossing. */
            if (len < 2 && j > 0 && i < n) continue;
            if (cost[j] >= 1e29f) continue;
            float ws = sw[i] - sw[j], ss = sum[i] - sum[j];
            float sse = (sq[i] - sq[j]) - ss * ss / ws;
            float c = cost[j] + penalty + (sse > 0.0f ? sse : 0.0f);
            if (c < cost[i]) {
                cost[i] = c;
                cut[i] = (int8_t)j;
            }
        }
    }
    float level[SLOTS + 1];
    for (int i = n; i > 0;) {
        int j = cut[i];
        float mean = (sum[i] - sum[j]) / (sw[i] - sw[j]);
        for (int k = j; k < i; ++k) level[k] = mean;
        i = j;
    }
    /* Each slot and flank from the nearest measured flanks either side. */
    int i = 0;
    for (int f = 0; f <= SLOTS; ++f) {
        while (i < n && at[i] < f) i++;
        float before = i > 0 ? level[i - 1] : level[0];
        float here = i < n ? level[i] : level[n - 1];
        g->flank[f] = (i < n && at[i] == f) ? here : 0.5f * (before + here);
    }
    i = 0;
    for (int k = 0; k < SLOTS; ++k) {
        while (i < n && at[i] <= k) i++;
        float before = i > 0 ? level[i - 1] : level[0];
        float after = i < n ? level[i] : level[n - 1];
        g->slot[k] = 0.5f * (before + after);
        g->spread[k] = 0.5f * (after > before ? after - before : before - after);
    }
}

static void excess_of(const Sweep *s, const Background *g, Judgement *j, float *flank_excess)
{
    for (int k = 0; k < SLOTS; ++k) j->e[k] = s->q[1 + 2 * k] - g->slot[k] * s->d[1 + 2 * k];
    for (int f = 0; f <= SLOTS; ++f) flank_excess[f] = s->q[2 * f] - g->flank[f] * s->d[2 * f];
}

/* Which slots hold well over a share of a pulse's charge, the lit slots' mean
 * (the start's to begin with). Lit slots hold less than the mean, not more: a
 * pulse split by the sampler's dead time loses its share of it, and a
 * saturating pulse that one reading swallows gives one trip charge where two
 * readings give two. */
static void classify(Judgement *j)
{
    float a = j->e[1];
    j->lit = 0;
    for (int pass = 0; pass < 2 && a > 0.0f; ++pass) {
        float sum = 0.0f;
        int n = 0;
        uint32_t lit = 0;
        for (int k = 1; k < SLOTS - 1; ++k) {
            if (j->e[k] > LIT_SHARE * a) {
                lit |= 1u << k;
                sum += j->e[k];
                n++;
            }
        }
        j->lit = lit;
        if (n) a = sum / (float)n;
    }
    j->a = a;
}

/* Lay the lattice and say what it holds. */
PRICED static void judge(InfraredDecoder *decoder, const Lattice *l, uint32_t hint, Judgement *j)
{
    Sweep s;
    sweep(decoder, l, &s, hint);
    int32_t T = l->period, W = l->window;
    float fallback = (float)decoder->r_bg * (1.0f / 256.0f);
    float flank_excess[SLOTS + 1];
    /* The background roughly first, then fit once the lit slots are known. */
    Background g;
    background_rough(&s, T, W, fallback, &g);
    excess_of(&s, &g, j, flank_excess);
    classify(j);
    if (j->lit) {
        background_fit(&s, j->lit << 1, fallback, (float)(T - W), (float)decoder->q_v_allow, &g);
        excess_of(&s, &g, j, flank_excess);
        classify(j);
    }
    /* Where each lit slot's light sits past its window's opening. */
    for (int k = 0; k < SLOTS; ++k) {
        j->light[k] = j->e[k] > 0.0f ? (s.tq[k] - g.slot[k] * s.td[k]) / j->e[k] : 0.0f;
    }
    float rate[SLOTS + 1];
    for (int f = 0; f <= SLOTS; ++f) rate[f] = s.d[2 * f] > 0.0f ? s.q[2 * f] / s.d[2 * f] : -1.0f;
    j->flank_rate = s.d[2 * SLOTS] >= (float)FLANK_MIN ? rate[SLOTS] : -1.0f;
    float floor = (float)decoder->slot_allow;
    float a = j->a;
    if (a < floor || !(j->lit & 2u)) {
        j->verdict = 2;
        return;
    }
    /* A slot within half a floor of the line could be either: the noise
     * reaches that far. */
    float half = LIT_SHARE * a;
    float margin = 0.5f * floor;
    if (j->e[0] > half) {
        j->verdict = 3;
        return;
    }
    if (j->e[SLOTS - 1] > half) {
        j->verdict = 4;
        return;
    }
    for (int k = 0; k < SLOTS; ++k) {
        float off = j->e[k] - half;
        /* A step in the background inside the slot leaves its charge unsure
         * by half the step. */
        float m = margin + g.spread[k] * s.d[1 + 2 * k];
        if (off < m && off > -m) {
            j->verdict = 6;
            return;
        }
        /* Light is never negative: a slot far darker than the background says
         * the background is wrong, measured from flanks that hold pulses. */
        if (j->e[k] < -(floor + 0.25f * a)) {
            j->verdict = 7;
            return;
        }
    }
    /* Light in a flank beyond the background its neighbours show: a pulse
     * where the byte has none. */
    float bump_max = half > floor ? half : floor;
    for (int f = 0; f <= SLOTS; ++f) {
        if (flank_excess[f] > bump_max) {
            j->verdict = 5;
            return;
        }
    }
    j->verdict = 1;
}

/* How well a lattice holds a byte: the charge it puts into lit pulse windows,
 * less what lands in windows it calls dark. A lattice that holds no byte
 * ranks below every one that does. */
static float score_of(const Judgement *j)
{
    float half = LIT_SHARE * j->a, score = 0.0f;
    for (int k = 0; k < SLOTS; ++k) {
        float e = j->e[k];
        score += e > half ? e : -(e > 0.0f ? e : -e);
    }
    return j->verdict == 1 ? score : score - 1e9f;
}

static void try_lattice(InfraredDecoder *decoder, Lattice *l, uint32_t hint, Lattice *best,
                        Judgement *best_j)
{
    Judgement j;
    judge(decoder, l, hint, &j);
    l->score = score_of(&j);
    if (l->score > best->score) {
        *best = *l;
        *best_j = j;
    }
}

/* ---- Deciding ---------------------------------------------------------------
 * A transmitter may idle between bytes for as long as it likes (the stop slot
 * stretches), so each byte is found from its own start, as a UART finds it.
 * Inside a packet its bit period and pulse window are known, from the light of
 * the bytes before. A byte ends where its stop slot does. */

enum {
    /* A start this long after a packet's last byte begins another packet. */
    PACKET_GAP = 20 * BIT_MAX,
    /* The period follows the packet's bytes over this many. */
    TRACK_BYTES = 8
};

/* The onsets a pending byte may have: from the reading before the trigger
 * (a pulse split across two) to the trigger's crossing. */
static void onset_range(InfraredDecoder *decoder, uint32_t *lo, uint32_t *hi)
{
    const IrReading *tr = slot(decoder, decoder->trigger);
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    const IrReading *before = decoder->trigger > oldest ? slot(decoder, decoder->trigger - 1u) : tr;
    *lo = before->release - LEAD;
    *hi = tr->crossing;
}

static bool lattice_ready(InfraredDecoder *decoder)
{
    if (decoder->trigger + 1u >= decoder->pushed) return false;
    uint32_t lo, hi;
    onset_range(decoder, &lo, &hi);
    uint32_t horizon = hi + 10u * BIT_MAX;
    return (int32_t)(slot(decoder, decoder->pushed - 1u)->crossing - horizon) > 0;
}

/* The onset across [lo, hi] at the period and window given; the best two. */
static void onset_grid(InfraredDecoder *decoder, uint32_t lo, uint32_t hi, uint32_t hint,
                       int32_t period, int32_t window, Lattice top[2])
{
    top[0].score = top[1].score = -1e30f;
    /* A lattice holds its light mid-window: past the onset by up to half a
     * window. */
    int32_t span = (int32_t)(hi - lo) + window / 2;
    for (int32_t off = 0; off <= span; off += ONSET_STEP) {
        Lattice l = {lo + (uint32_t)off, period, window, 0.0f};
        Judgement j;
        judge(decoder, &l, hint, &j);
        /* The whole byte ranks onsets: a reading longer than the window's
         * slack holds the start pulse whole for onsets across its length,
         * and only the later slots tell those apart. */
        l.score = score_of(&j);
        if (l.score > top[0].score) {
            top[1] = top[0];
            top[0] = l;
        } else if (l.score > top[1].score) {
            top[1] = l;
        }
    }
}

/* The period and onset from the light itself. Long readings hold a pulse
 * whole for any lattice that puts it anywhere in the window, so a family of
 * onsets and periods ties on charge; the light's centroids tell them apart: a
 * period off by dT moves slot k's light k dT along its window. Fit the lit
 * slots' centroids as c + s k, take s off the period and put the light in the
 * middle of the window, where it has the most room either side. */
static void refine(InfraredDecoder *decoder, uint32_t hint, Lattice *best, Judgement *bj)
{
    for (int pass = 0; pass < 3 && bj->verdict == 1; ++pass) {
        float sk = 0, st = 0, skk = 0, skt = 0;
        int n = 0;
        for (int k = 1; k < SLOTS - 1; ++k) {
            if (!(bj->lit & (1u << k))) continue;
            float t = bj->light[k], kk = (float)k;
            sk += kk;
            st += t;
            skk += kk * kk;
            skt += kk * t;
            n++;
        }
        if (n == 0) break;
        float den = (float)n * skk - sk * sk;
        float slope = n >= 3 && den > 0.0f ? ((float)n * skt - sk * st) / den : 0.0f;
        float c = (st - slope * sk) / (float)n;
#ifdef IR_REFINE_DEBUG
        fprintf(stdout, "refine pass=%d T=%d n=%d slope=%.1f c=%.0f light=", pass, (int)best->period, n, slope, c);
        for (int k = 0; k < SLOTS; ++k) fprintf(stdout, "%.0f,", bj->light[k]);
        fprintf(stdout, "\n");
#endif
        int32_t dT = (int32_t)(slope + (slope > 0 ? 0.5f : -0.5f));
        float shift = c - 0.5f * (float)best->window;
        int32_t dt0 = (int32_t)(shift + (shift > 0 ? 0.5f : -0.5f));
        if (dT == 0 && dt0 > -12 && dt0 < 12) break;
        Lattice l = *best;
        l.period = best->period + dT;
        if (l.period < BIT_MIN) l.period = BIT_MIN;
        if (l.period > BIT_MAX) l.period = BIT_MAX;
        l.t0 = best->t0 + (uint32_t)dt0;
        Judgement j;
        judge(decoder, &l, hint, &j);
        /* The charge ties across the family, within the background's noise:
         * a move that reads the same byte is kept for where it puts the
         * light; one that reads another byte must hold it better. */
        l.score = score_of(&j);
#ifdef IR_REFINE_DEBUG
        fprintf(stdout, "  move dT=%d dt0=%d -> v=%d score=%.0f vs %.0f e=", (int)dT, (int)dt0, j.verdict, l.score, best->score);
        for (int k = 0; k < SLOTS; ++k) fprintf(stdout, "%.0f,", j.e[k]);
        fprintf(stdout, "\n");
#endif
        if (j.verdict != 1 || (j.lit != bj->lit && l.score <= best->score)) break;
        *best = l;
        *bj = j;
    }
}

/* The lattice from where the light is. Seeded with the start's light (the
 * trigger reading, or the boundary of a pulse split across two) in the middle
 * of the start's window, each pass fits the lit slots' light centroids and
 * moves the lattice to put the light mid-window; the light's drift over the
 * slots corrects the period. A few passes settle where a grid of onsets
 * would take dozens of judgements. False if no pass holds a byte. */
static bool seek_from(InfraredDecoder *decoder, uint32_t hint, Lattice *l, Judgement *j,
                      bool *start_seen)
{
    *start_seen = false;
    Lattice found = *l;
    Judgement fj;
    bool ok = false;
    for (int pass = 0; pass < SEEK_PASSES; ++pass) {
        judge(decoder, l, hint, j);
        l->score = score_of(j);
        if (j->verdict == 1) {
            found = *l;
            fj = *j;
            ok = true;
        }
        if (!(j->lit & 2u) || j->a < (float)decoder->slot_allow) break;
        *start_seen = true;
        float sk = 0, st = 0, skk = 0, skt = 0;
        int n = 0;
        for (int k = 1; k < SLOTS - 1; ++k) {
            if (!(j->lit & (1u << k))) continue;
            float t = j->light[k], kk = (float)k;
            sk += kk;
            st += t;
            skk += kk * kk;
            skt += kk * t;
            n++;
        }
        float den = (float)n * skk - sk * sk;
        float slope = n >= 3 && den > 0.0f ? ((float)n * skt - sk * st) / den : 0.0f;
        float c = (st - slope * sk) / (float)n;
        int32_t dT = (int32_t)(slope + (slope > 0 ? 0.5f : -0.5f));
        float shift = c - 0.5f * (float)l->window;
        int32_t dt0 = (int32_t)(shift + (shift > 0 ? 0.5f : -0.5f));
        if (dT == 0 && dt0 > -12 && dt0 < 12) break;
        int32_t T = l->period + dT;
        if (T < BIT_MIN) T = BIT_MIN;
        if (T > BIT_MAX) T = BIT_MAX;
        l->period = T;
        l->t0 += (uint32_t)dt0;
    }
    if (ok) {
        *l = found;
        *j = fj;
    }
    return ok;
}

static bool seek(InfraredDecoder *decoder, uint32_t hint, Lattice *l, Judgement *j, bool *start_seen)
{
    const IrReading *tr = slot(decoder, decoder->trigger);
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    uint32_t centre = tr->release + (tr->crossing - tr->release) / 2u;
    if (decoder->trigger > oldest && slot(decoder, decoder->trigger - 1u)->x > 0) centre = tr->release;
    l->t0 = centre + (uint32_t)(LEAD - l->window / 2);
    return seek_from(decoder, hint, l, j, start_seen);
}

/* A packet's first byte: the onset across the start readings at the nominal
 * period, then the period at the best two onsets, then the pulse window. */
static void acquire(InfraredDecoder *decoder, uint32_t lo, uint32_t hi, uint32_t hint,
                    Lattice *best, Judgement *bj)
{
    Lattice seeded = {0, BIT_NOMINAL, WINDOWS[1], 0.0f};
    Judgement sj;
    bool start_seen;
    Lattice top[2];
    top[0].score = top[1].score = -1e30f;
    if (seek(decoder, hint, &seeded, &sj, &start_seen)) {
        *best = seeded;
        *bj = sj;
    } else if (start_seen || decoder->prev_s > 3 * decoder->q_v_allow) {
        /* A start the light's centroids could not place, or a trigger well
         * clear of the noise: search for it. */
        COST(COST_TRACKED_FITS, 1);
        onset_grid(decoder, lo, hi, hint, BIT_NOMINAL, WINDOWS[1], top);
    } else {
        /* No start where the trigger is: noise. */
        bj->verdict = 2;
        return;
    }
    for (int c = 0; c < 2; ++c) {
        if (top[c].score <= -1e29f) continue;
        Lattice l = top[c];
        Judgement j;
        bool seen;
        if (seek_from(decoder, hint, &l, &j, &seen) && l.score > best->score) {
            *best = l;
            *bj = j;
        }
    }
    if (best->score <= -1e8f) return;
    /* The shortest pulse window that holds the byte nearly as well as the longest. */
    Lattice base = *best;
    Lattice by_w[3];
    Judgement j_w[3];
    float top_score = -1e30f;
    for (int w = 0; w < 3; ++w) {
        by_w[w] = base;
        by_w[w].window = WINDOWS[w];
        judge(decoder, &by_w[w], hint, &j_w[w]);
        by_w[w].score = score_of(&j_w[w]);
        if (by_w[w].score > top_score) top_score = by_w[w].score;
    }
    for (int w = 0; w < 3; ++w) {
        if (j_w[w].verdict == 1 && by_w[w].score >= 0.9f * top_score) {
            *best = by_w[w];
            *bj = j_w[w];
            break;
        }
    }
    refine(decoder, hint, best, bj);
}

/* A byte inside a packet: its period and window are the packet's. */
static void frame(InfraredDecoder *decoder, uint32_t lo, uint32_t hi, uint32_t hint, Lattice *best,
                  Judgement *bj)
{
    int32_t T = (int32_t)(decoder->track_period + 0.5f);
    Lattice seeded = {0, T, decoder->track_window, 0.0f};
    bool start_seen;
    if (seek(decoder, hint, &seeded, bj, &start_seen) && (int32_t)(seeded.t0 - lo) >= 0) {
        *best = seeded;
        return;
    }
    (void)start_seen;
    COST(COST_TRACKED_FITS, 1);
    memset(bj, 0, sizeof(*bj));
    Lattice top[2];
    onset_grid(decoder, lo, hi, hint, T, decoder->track_window, top);
    for (int c = 0; c < 2; ++c) {
        if (top[c].score <= -1e29f) continue;
        Lattice l = top[c];
        Judgement j;
        bool seen;
        if (seek_from(decoder, hint, &l, &j, &seen) && l.score > best->score) {
            *best = l;
            *bj = j;
        } else {
            try_lattice(decoder, &top[c], hint, best, bj);
        }
    }
    if (best->score <= -1e8f) return;
    refine(decoder, hint, best, bj);
}

static bool __attribute__((noinline))
decide_byte(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    COST(COST_DECIDES, 1);
    uint32_t lo, hi;
    onset_range(decoder, &lo, &hi);
    uint32_t hint = decoder->trigger;
    Lattice best = {0, 0, 0, -1e30f};
    Judgement bj;
    memset(&bj, 0, sizeof(bj));
    const IrReading *tr = slot(decoder, decoder->trigger);
    bool in_packet = decoder->track_valid && (int32_t)(tr->crossing - decoder->track_end) < PACKET_GAP;
    if (in_packet) {
        COST(COST_TRACKED, 1);
        /* No byte starts inside the last one, whose lattice sits to within
         * its light's spread: half a window. */
        uint32_t earliest = decoder->track_end - (uint32_t)decoder->track_window / 2u;
        if ((int32_t)(lo - earliest) < 0) lo = earliest;
        if ((int32_t)(hi - lo) < 0) hi = lo;
        frame(decoder, lo, hi, hint, &best, &bj);
    } else {
        decoder->track_valid = false;
        acquire(decoder, lo, hi, hint, &best, &bj);
    }
    int verdict = best.score > -1e8f ? bj.verdict : (bj.verdict ? bj.verdict : 2);
#ifdef IR_DECODER_TRACE
    {
        int32_t e[SLOTS];
        for (int k = 0; k < SLOTS; ++k) e[k] = (int32_t)bj.e[k];
        IR_LATTICE_TRACE(decoder, best.t0, best.period, e, (int32_t)bj.a, verdict);
    }
#endif
    if (verdict == 1 && !in_packet && decoder->foreign_seen &&
        (int32_t)(tr->crossing - decoder->foreign_until) < 0 && bj.lit == 2u) {
        verdict = 8;
    }
    decoder->pending = false;
    if (verdict != 1) {
        /* Not a byte: look for a start from the reading after this one. Inside
         * a packet, a pulse no frame holds (a reading well clear of the noise,
         * three floors) leaves the framing unknown: a later
         * start could be a pulse inside a byte, so starts wait until the line
         * has been dark for a whole frame. */
        if (in_packet && decoder->prev_s > 3 * decoder->q_v_allow) {
            decoder->resync = true;
            decoder->resync_until = tr->crossing + 10u * BIT_MAX;
            decoder->track_valid = false;
        }
        decoder->scanned = decoder->trigger + 1u;
        return false;
    }
    uint8_t dark = 0;
    for (int i = 0; i < 8; ++i) {
        if (!(bj.lit & (1u << (2 + i)))) dark |= (uint8_t)(1u << i);
    }
    byte->value = dark ^ 0xaau;
    byte->errors = 0;
    byte->completed_cycle = best.t0 + 9u * (uint32_t)best.period + (uint32_t)best.period / 2u;
    decoder->byte_amplitude = (int32_t)bj.a;
    /* The packet's period, from its bytes' light. */
    if (!in_packet) {
        decoder->track_valid = true;
        decoder->track_bytes = 0;
        decoder->track_period = (float)best.period;
        decoder->track_window = best.window;
    }
    uint32_t n = ++decoder->track_bytes;
    if (n > TRACK_BYTES) n = TRACK_BYTES;
    decoder->track_period += ((float)best.period - decoder->track_period) / (float)n;
    decoder->track_end = best.t0 + 10u * (uint32_t)best.period - LEAD;
    /* Readings through the stop slot's pulse window belong to this byte. */
    uint32_t stop_end = best.t0 + 9u * (uint32_t)best.period - LEAD + (uint32_t)best.window;
    uint32_t i = decoder->trigger + 1u;
    while (i < decoder->pushed && (int32_t)(slot(decoder, i)->crossing - stop_end) <= 0) i++;
    decoder->scanned = i;
    if (bj.flank_rate >= 0.0f) decoder->r_bg = (int32_t)(bj.flank_rate * 256.0f);
    decoder->prev_s = NO_PREVIOUS;
    decoder->x1 = decoder->x2 = 0;
    decoder->settled_cycle = slot(decoder, i - 1u)->crossing;
    decoder->last_lit_crossing = decoder->settled_cycle;
    decoder->lit_seen = true;
    return true;
}

/* Scan and decide what the readings pushed so far allow. */
static bool advance(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    for (;;) {
        if (decoder->pending) {
            if (!lattice_ready(decoder)) {
                /* Readings outrunning the ring: drop the start. */
                if (decoder->pushed - decoder->trigger >= INFRARED_READING_RING - 16u) {
                    decoder->pending = false;
                    decoder->scanned = decoder->trigger + 1u;
                    continue;
                }
                return false;
            }
            if (decide_byte(decoder, byte)) return true;
            continue;
        }
        if (decoder->scanned == decoder->pushed) return false;
        uint32_t k = decoder->scanned++;
        if (scan_one(decoder, k)) {
            decoder->pending = true;
            decoder->trigger = k;
        }
    }
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
reject(InfraredDecoder *decoder, uint32_t cycle, uint8_t error, InfraredDecodedByte *byte)
{
    reset_ring(decoder);
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    return true;
}

/* ---- Entry points ---------------------------------------------------------- */

void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count)
{
    if (!observations || count < 16u) return;
    ir_calibrate_r_pd(decoder, observations, count);
    decoder->background_ready = false;
    decoder->measuring = true;
    decoder->noise_q999 = 0;
    decoder->noise_s999 = 0;
    set_floor(decoder);
    decoder->lit_seen = false;
    reset_ring(decoder);
    /* Start the background at the startup readings' median rate, so the
     * follower's settling does not read as light and lift the noise floor. */
    int32_t rates[64];
    unsigned n = 0, step = count > 64u ? count / 64u : 1u;
    for (unsigned i = 0; i < count && n < 64u; i += step) {
        const InfraredObservation *o = &observations[i];
        if (o->flags || o->duration == 0u || o->duration > INFRARED_MAX_OBSERVATION_CYCLES) continue;
        push(decoder, o);
        const IrReading *last = slot(decoder, decoder->pushed - 1u);
        rates[n++] = reading_rate(last->q, (int32_t)(last->crossing - last->release));
    }
    reset_ring(decoder);
    if (n) {
        ir_sort_i32(rates, n);
        decoder->r_bg = rates[n / 2u];
    }
    for (unsigned i = 0; i < count; ++i) {
        const InfraredObservation *o = &observations[i];
        if (o->flags || o->duration == 0u || o->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
            reset_ring(decoder);
            continue;
        }
        push(decoder, o);
        scan_one(decoder, decoder->scanned++);
    }
    decoder->background_ready = true;
    decoder->measuring = false;
    reset_ring(decoder);
}

bool INFRARED_FAST_CODE infrared_decoder_consume(InfraredDecoder *decoder,
                                                 const InfraredObservation *observations,
                                                 unsigned count, unsigned *consumed,
                                                 InfraredDecodedByte *byte)
{
    unsigned index = 0;
    while (index < count) {
        const InfraredObservation *obs = &observations[index++];
        uint8_t flags = obs->flags;
        if (__builtin_expect(flags != 0u || obs->floating_blocks != decoder->floating_blocks, 0)) {
            if (flags & INFRARED_ERROR_ACQUISITION_GAP) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
            }
            if (flags & INFRARED_ERROR_OVERRUN) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_OVERRUN, byte);
            }
            /* A rearm or a window change starts another capture: the readings
             * before it do not continue into this one. The background carries. */
            decoder->floating_blocks = obs->floating_blocks;
            reset_ring(decoder);
        }
        uint16_t dur = obs->duration;
        if (__builtin_expect((uint32_t)(dur - 1u) >= INFRARED_MAX_OBSERVATION_CYCLES, 0)) {
            *consumed = index;
            return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
        }
        push(decoder, obs);
        COST(COST_READINGS, 1);
#ifdef IR_INGEST_ONLY
        /* Measurement build: the least any decoder does per reading, converting
         * it to charge and adding it to running totals. Decodes nothing. */
        {
            const IrReading *r = slot(decoder, decoder->pushed - 1u);
            decoder->x1 += r->q;
            decoder->x2 += (int32_t)(r->crossing - r->release);
            continue;
        }
#endif
        /* Between bytes each reading is scanned as it arrives. */
        if (__builtin_expect(!decoder->pending && decoder->scanned + 1u == decoder->pushed, 1)) {
            uint32_t k = decoder->scanned++;
            if (!scan_one(decoder, k)) continue;
            decoder->pending = true;
            decoder->trigger = k;
        }
        if (advance(decoder, byte)) {
            *consumed = index;
            return true;
        }
    }
    *consumed = index;
    return false;
}

/* ---- Transmit --------------------------------------------------------------- */

enum { MIN_PULSE_TICKS = 64u, MAX_PULSE_TICKS = 160u };

size_t infrared_encode_frame_width(const uint8_t *bytes, size_t length, uint32_t *symbols,
                                   size_t capacity, uint32_t pulse_ticks,
                                   uint32_t *last_pulse_tick, uint32_t *total_ticks)
{
    if (!bytes || !length || length > INFRARED_MAX_FRAME || capacity < length * 10u) {
        return 0;
    }
    if (pulse_ticks < MIN_PULSE_TICKS) pulse_ticks = MIN_PULSE_TICKS;
    if (pulse_ticks > MAX_PULSE_TICKS) pulse_ticks = MAX_PULSE_TICKS;

    size_t symbol_count = 0;
    uint32_t elapsed_ticks = 0;
    uint32_t fractional_ticks = 0;
    uint32_t last_light = 0;

    for (size_t byte_index = 0; byte_index < length; byte_index++) {
        uint32_t serial_bits = ((uint32_t)(bytes[byte_index] ^ 0xAAu) << 1) | (1u << 9);
        for (unsigned bit_index = 0; bit_index < 10u; bit_index++) {
            /* 80 MHz / 115,200 = 694 + 4/9 ticks. */
            uint32_t bit_ticks = 694u;
            fractional_ticks += 4u;
            if (fractional_ticks >= 9u) {
                fractional_ticks -= 9u;
                bit_ticks++;
            }
            if ((serial_bits & (1u << bit_index)) == 0u) {
                symbols[symbol_count++] = pulse_ticks | (1u << 15) | ((bit_ticks - pulse_ticks) << 16);
                last_light = elapsed_ticks + pulse_ticks;
            } else {
                uint32_t first_half = bit_ticks / 2u;
                symbols[symbol_count++] = first_half | ((bit_ticks - first_half) << 16);
            }
            elapsed_ticks += bit_ticks;
        }
    }

    if (last_pulse_tick) *last_pulse_tick = last_light;
    if (total_ticks) *total_ticks = elapsed_ticks;
    return symbol_count;
}

size_t infrared_encode_frame(const uint8_t *bytes, size_t length, uint32_t *symbols,
                             size_t capacity, uint32_t *last_pulse_tick, uint32_t *total_ticks)
{
    return infrared_encode_frame_width(bytes, length, symbols, capacity, 130u,
                                       last_pulse_tick, total_ticks);
}
