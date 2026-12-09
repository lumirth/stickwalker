#include "infrared_decoder.h"
#include "ir_physics.h"
#include "infrared.h"
#include "ir_tables.h"

#include <string.h>
#ifdef IR_SCORE_DEBUG
#include <stdio.h>
#include <stdlib.h>
#endif

/* Turns sampler readings into 8N1 bytes.
 *
 * A reading says the pad collected one trip charge between its release and its
 * crossing: photocharge plus, while the pad was pulled down, the pull-down's
 * charge. Taking the pull-down's share out leaves the photocharge q the reading
 * collected over its duration d. That is all the receiver knows about the light.
 *
 * A byte is ten bit slots of T = 2083 cycles (115200 baud, within a few percent).
 * A slot holding a 0 starts with a pulse of light at most ~770 cycles long as
 * received; a slot holding a 1 is dark. The start slot is a 0, the stop slot a
 * 1, and the slot before the start is dark too: the previous byte's stop bit or
 * an idle line. Every pulse of a byte comes from the same emitter at the same
 * distance, so the lit slots carry the same charge.
 *
 * So the receiver scans readings for the start of a byte: a reading, or two
 * neighbours, with more charge than the background explains. Once readings
 * through the stop slot have arrived, it lays the slot lattice over them, for
 * the start times the start reading allows and bit periods across the baud
 * tolerance, and sums for each slot the charge of the readings that end in it:
 * those that started inside the slot's pulse window (the pulse's charge) and
 * those wholly in its dark part (the background's rate). The lattice that puts
 * the most charge into pulse windows is the byte's; a slot is lit when its
 * excess over the background is more than half a pulse's charge. */

enum {
    RING_MASK = INFRARED_READING_RING - 1u,
    /* Readings through this far past the stop slot's onset settle a byte:
     * the longest received pulse. */
    PULSE_WINDOW = 800,
    ONSET_GUARD = 16,
    DARK_GUARD = 64,
    /* Bit periods searched: 115200 baud within +-2.5%. */
    BIT_MIN = 2031,
    BIT_NOMINAL = 2083,
    BIT_MAX = 2135,
    BIT_STEP = 26,
    ONSET_STEP = 64,
    /* A lit run lasting longer than any pulse is background. */
    LONGEST_PULSE = 900,
    /* A crossing this far past the release is inside a polling loop. */
    IN_LOOP_MIN = 16,
    LAST_POLL_MAX = 5,
    /* A pulse's edges move this far either way from the transmitter's bit clock. */
    EDGE_JITTER = 24,
    /* Three reads of a pulse spaced 2J/3 leave at most J/3 of its jitter. */
    JITTER_STEP = 2 * EDGE_JITTER / 3,
    /* Startup readings to learn the noise from before framing, without a
     * measure_noise() call (pre-recorded fixtures). */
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
    decoder->pushed = 0;
    decoder->scanned = 0;
    decoder->pending = false;
    decoder->prev_s = NO_PREVIOUS;
    decoder->run_sign = 0;
    decoder->noise_pending_valid = false;
    decoder->track_valid = false;
    decoder->predicted = false;
}

void infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    decoder->q_v_allow = IR_MIN_CHARGE_THRESHOLD;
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

/* ---- Noise floor ---------------------------------------------------------
 * Quiet excess is noise: supply ripple on the trip charge, comparator noise,
 * poll timing, flicker. The floor clears its 99.9th percentile with a factor of
 * two (a real StickS3 after a transfer shows q99 ~300, q99.9 ~1400 and a
 * maximum ~2300 over 6600 quiet readings: the 99th percentile alone would let
 * the tail through).
 * A follower estimates it from startup on, because the noise moves: after a
 * transfer a real StickS3 stalls the sampler on ~40% of readings. The follower
 * (in 1/64 charge) steps up 4000 on a reading above it and down 4 on one below,
 * so it settles where 0.1% of readings exceed it.
 * Only the quiet line feeds it: an unlit reading more than a bit after the last
 * lit one, fed once the reading after it is unlit too. Readings at a pulse's
 * edges hold sub-threshold signal; fed, they ratchet the floor up until it
 * swallows the signal. */

enum { NOISE_FRAC_BITS = 6, NOISE_STEP_UP = 4000 };

static inline void set_floor(InfraredDecoder *decoder)
{
    int32_t floor = 2 * (decoder->noise_q999 >> NOISE_FRAC_BITS) + 512;
    if (floor < IR_MIN_CHARGE_THRESHOLD) floor = IR_MIN_CHARGE_THRESHOLD;
    if (floor > IR_Q_SCALE / 2) floor = IR_Q_SCALE / 2;
    decoder->q_v_allow = floor;
}

static inline void follow_noise(InfraredDecoder *decoder, int32_t excess)
{
    int32_t q = decoder->noise_q999;
    if (excess > (q >> NOISE_FRAC_BITS)) {
        q += NOISE_STEP_UP;
    } else if (q > 0) {
        q -= 4;
    } else {
        return;
    }
    decoder->noise_q999 = q;
    set_floor(decoder);
}

static inline void observe_noise(InfraredDecoder *decoder, const IrReading *r, int32_t excess, bool lit)
{
    if (lit) {
        decoder->noise_pending_valid = false;
        decoder->lit_seen = true;
        decoder->last_lit_crossing = r->crossing;
        return;
    }
    if (decoder->noise_pending_valid) follow_noise(decoder, decoder->noise_pending);
    decoder->noise_pending = excess;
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

static inline void push(InfraredDecoder *decoder, const InfraredObservation *obs)
{
    int32_t d_hi = (int32_t)obs->duration - IR_TRAIL_CYCLES;
    if (d_hi < 6) d_hi = 6;
    int32_t gap = obs->sample_gap_cycles;
    if (gap < 2) gap = 2;
    /* infrared_measure.S reports, for a crossing inside a polling loop, the
     * loop's minimum gap plus every stall in the loop, since it cannot know
     * which poll a stall delayed. The crossing lies only within the last
     * poll's interval: two cycles plus at most three of stall. A crossing at
     * the first read or at the pull-down switch reports the true interval
     * since the cycle before, and keeps it. */
    uint32_t flt = obs->floating_cycles;
    bool first_read = d_hi - gap < IN_LOOP_MIN;
    bool at_switch = obs->floating_blocks != 0u && flt != 0u && d_hi - (int32_t)flt <= gap + 4;
    if (!first_read && !at_switch && gap > LAST_POLL_MAX) gap = LAST_POLL_MAX;
    if (gap > d_hi - 3) gap = d_hi - 3;
    int32_t d = d_hi - (gap >> 1);
    uint32_t release = obs->end_cycle - obs->duration;
    int32_t q = IR_Q_SCALE;
    int32_t slope = 0;
    if (obs->floating_blocks == 0u || flt != 0u) {
        int32_t p = d - (int32_t)flt;
        if (p < 0) p = 0;
        q = IR_Q_SCALE - ir_mul_shr8(decoder->r_pd, p);
        slope = decoder->r_pd;
    }
    IrReading *r = slot(decoder, decoder->pushed++);
    r->release = release;
    r->crossing = release + (uint32_t)d;
    r->q = q;
    r->u = ir_mul_shr8(slope, gap) >> 1;
    r->gap = (uint16_t)gap;
#ifdef IR_DECODER_TRACE
    IR_DECODER_TRACE(decoder, r, decoder->r_bg, q - ir_mul_shr8(decoder->r_bg, d));
#endif
}

/* ---- Background and the start --------------------------------------------
 * The background is the light rate of unlit readings, followed with a time
 * constant of eight readings. A level that holds longer than any pulse is
 * background too: a lamp switching, a PWM dimmer's edge.
 * A byte may start at a reading whose excess, alone or with the reading before
 * it (a pulse split across two), clears one and a half noise floors, where the
 * reading before did not. */

/* Returns whether reading k may start a byte. The excess is the least the
 * poll gap allows: a stalled poll does not read as light. */
static bool scan_one(InfraredDecoder *decoder, uint32_t k)
{
    IrReading *r = slot(decoder, k);
    int32_t d = (int32_t)(r->crossing - r->release);
    int32_t bg = decoder->r_bg;
    int32_t u = r->u + (ir_mul_shr8(bg > 0 ? bg : 0, r->gap) >> 1);
    int32_t x = r->q - ir_mul_shr8(bg, d) - u;
    r->x = x;
    decoder->settled_cycle = r->crossing;
    int32_t floor = decoder->q_v_allow;
    int32_t thresh = floor + (floor >> 1);
    bool lit = x > thresh;
    int32_t s = x;
    if (decoder->prev_s != NO_PREVIOUS) {
        int32_t xp = slot(decoder, k - 1u)->x;
        if (xp > 0 && x > 0) s = x + xp;
    }
    /* A level held longer than any pulse, brighter or darker, is background:
     * take it as the background from here. */
    int8_t sign = lit ? 1 : (x < -thresh ? -1 : 0);
    if (sign != decoder->run_sign) {
        decoder->run_sign = sign;
        decoder->run_release = r->release;
    }
    int32_t rate = reading_rate(r->q, d);
    if (sign && (int32_t)(r->crossing - decoder->run_release) > LONGEST_PULSE) {
        decoder->r_bg = rate;
        decoder->run_sign = 0;
        x = r->q - ir_mul_shr8(rate, d) - (r->u + (ir_mul_shr8(rate > 0 ? rate : 0, r->gap) >> 1));
        r->x = x;
        lit = false;
        s = x;
    } else if (!lit) {
        decoder->r_bg = bg + ((rate - bg) >> 3);
    }
    if (!lit) decoder->quiet_d = (uint16_t)(d > 65535 ? 65535 : d);
    observe_noise(decoder, r, x, lit);
    bool start = decoder->background_ready && s > thresh &&
                 (decoder->prev_s == NO_PREVIOUS || decoder->prev_s <= thresh);
    decoder->prev_s = s;
    if (__builtin_expect(!decoder->background_ready, 0)) {
        if (!decoder->measuring && ++decoder->noise_count >= UNCALIBRATED_SAMPLES) {
            decoder->background_ready = true;
        }
    }
    return start;
}

/* ---- The byte --------------------------------------------------------------
 * A forward model of the readings: reading i collected
 *     q_i = R d_i + a sum_b lit_b |[release_i, crossing_i] & [c_b, c_b + W]| + noise,
 * background rate R, pulse rate a, slot onsets c_b = t0 + b T and pulses W
 * cycles long. Light that falls between readings (the sampler's blind gap) or
 * after a reading crossed reaches no reading in the model either, so split
 * pulses, gaps and saturated readings (which cross early) need no rules.
 * For given t0 and T, each slot's pulse rate is the least-squares fit
 * a_b = sum x_i o_ib / sum o_ib^2 of the excesses x_i = q_i - R d_i to the
 * overlaps o_ib. The byte's pulses share one rate a: slot b is lit when
 * a_b > a / 2, and the lattice explains sum_lit (sum x o)^2 / sum o^2 of the
 * readings' variance. The byte is the lattice that explains most. */

enum {
    SLOT_FIRST = -1,
    SLOTS = 11,          /* slot -1 (before the start) through 9 (stop) */
    ALL_SLOTS = (1u << SLOTS) - 1u,
    /* W, a pulse's width as received: the transmitter's LED drive (3/16 of a
     * bit is 390 cycles; DS cards and LED drivers stretch it) widened by the
     * photodiode's response. It belongs to the transmitter, so the lattice fits
     * it with the onset and period. */
    WIDTH_MIN = 300,
    WIDTH_MAX = 1200,
    /* Readings this close to a lit pulse window may hold its edges or tail. */
    LIT_GUARD_BEFORE = 64,
    LIT_GUARD_AFTER = 256
};

typedef struct {
    /* Sums over the readings near each slot's pulse of x o, x g, o o, o g and
     * g g: o a reading's overlap with the pulse, g with its tail, x its excess
     * over the background. */
    float xo[SLOTS], xg[SLOTS], oo[SLOTS], og[SLOTS], gg[SLOTS];
} SlotFit;

/* A pulse's light after it ends: a fraction of its rate decaying with the
 * photodiode's recovery time TAIL_TAU (strong light saturates the diode; its
 * stored carriers drain over a few hundred cycles). The exponential holds
 * for the tail's first TAIL_SPAN, under 2% left; past that real tails run
 * heavier, and the lattice leaves them out. */
enum { TAIL_TAU = 300, TAIL_SPAN = 4 * TAIL_TAU };

/* The noise on one reading's charge: the floor clears its 99.9th percentile
 * twice over, about six standard deviations. */
static inline int32_t reading_noise(const InfraredDecoder *decoder)
{
    int32_t n = decoder->q_v_allow / 6;
    return n > 64 ? n : 64;
}

/* The background under each reading. The transmitter only adds light, and a
 * bit holds at most one pulse and its tail, so the bit before a reading and
 * the bit after it each hold dark readings: the least light among them is the
 * background there. Each reading's light is the most its poll gap allows, so a
 * blurred crossing cannot pose as darker than the light was. A lamp switching
 * on leaves the bit before low and the bit after high; the background is the
 * higher of the two, which follows the step at once.
 * x_i is each reading's excess over it.
 * Each reading counts by the inverse of its charge's variance: the noise on
 * every reading, sigma^2, plus its poll gap's, u^2 / 3 (uniform over +-u) with
 * the light at the background's rate. The weights w_i are relative to a clean
 * reading's.
 * The least over a bit slides with the reading: a queue of the readings that
 * may yet be a later window's least (each darker than those after it) gives
 * every reading's in one pass each way. */
static inline int32_t poll_scatter(const IrReading *r, int32_t rate)
{
    return r->u + (ir_mul_shr8(rate > 0 ? rate : 0, r->gap) >> 1);
}

static int32_t least(const int32_t *rates, uint32_t lo, uint32_t hi)
{
    int32_t m = rates[lo];
    for (uint32_t j = lo + 1u; j <= hi; ++j) if (rates[j] < m) m = rates[j];
    return m;
}

PRICED static void reading_excess(InfraredDecoder *decoder, uint32_t first, uint32_t end, int32_t noise,
                           float *x, float *w)
{
    float s2 = (float)noise * (float)noise;
    int32_t rates[INFRARED_READING_RING], before[INFRARED_READING_RING];
    uint8_t queue[INFRARED_READING_RING];
    uint32_t n = end - first;
    for (uint32_t i = 0; i < n; ++i) {
        const IrReading *r = slot(decoder, first + i);
        rates[i] = reading_rate(r->q + poll_scatter(r, decoder->r_bg), (int32_t)(r->crossing - r->release));
    }
    /* The bit before each reading: readings crossing within a bit before its
     * crossing; it counts only if it spans half a bit (the ring may cut it). */
    uint32_t head = 0, tail = 0, lo = 0;
    for (uint32_t i = 0; i < n; ++i) {
        const IrReading *r = slot(decoder, first + i);
        while (tail > head && rates[queue[tail - 1u]] >= rates[i]) tail--;
        queue[tail++] = (uint8_t)i;
        while ((int32_t)(r->crossing - slot(decoder, first + lo)->crossing) > BIT_NOMINAL) lo++;
        while (queue[head] < lo) head++;
        bool spans = (int32_t)(r->crossing - slot(decoder, first + lo)->release) >= BIT_NOMINAL / 2;
        before[i] = spans ? rates[queue[head]] : INT32_MIN;
    }
    /* The bit after, backwards; then each reading's background. */
    head = tail = 0;
    uint32_t hi = n - 1u;
    for (uint32_t i = n; i-- > 0;) {
        const IrReading *r = slot(decoder, first + i);
        while (tail > head && rates[queue[tail - 1u]] >= rates[i]) tail--;
        queue[tail++] = (uint8_t)i;
        while ((int32_t)(slot(decoder, first + hi)->crossing - r->crossing) > BIT_NOMINAL) hi--;
        while (queue[head] > hi) head++;
        bool spans = (int32_t)(slot(decoder, first + hi)->crossing - r->release) >= BIT_NOMINAL / 2;
        int32_t after = spans ? rates[queue[head]] : INT32_MIN;
        if (before[i] == INT32_MIN && spans && hi > i + 2u) {
            /* At the ring's start (a rearm, often just after our own
             * transmission) only the bit after speaks. A pulse there is
             * followed by a flat dark level; our LED's echo by one still
             * falling. Each half's least light lies near its end for a
             * falling level; an echo decays exponentially, so carry the
             * ratio of the two back one more half. */
            uint32_t mid = i + (hi - i) / 2u;
            int32_t near = least(rates, i + 1u, mid);
            int32_t far = least(rates, mid, hi);
            if (near > far && far > 0) after = (int32_t)((int64_t)near * near / far);
        }
        int32_t bg = before[i] > after ? before[i] : after;
        if (bg == INT32_MIN) bg = decoder->r_bg;
        x[i] = (float)(r->q - ir_mul_shr8(bg, (int32_t)(r->crossing - r->release)));
        float u = (float)poll_scatter(r, bg);
        w[i] = s2 / (s2 + u * u * (1.0f / 3.0f));
    }
}

/* Slot i's sums against the pulse shape h = o + rho g. */
static inline void shape_sums(const SlotFit *f, int i, float rho, float *xh, float *hh)
{
    *xh = f->xo[i] + rho * f->xg[i];
    *hh = f->oo[i] + rho * (2.0f * f->og[i] + rho * f->gg[i]);
}

/* The tail's share of the lit slots' light: least squares for x = a o + c g
 * over them, rho = c / a, held to [0, 1]. */
static float fit_tail(const SlotFit *f, uint32_t lit)
{
    float xo = 0, xg = 0, oo = 0, og = 0, gg = 0;
    for (int i = 0; i < SLOTS; ++i) {
        if (!(lit & (1u << i))) continue;
        xo += f->xo[i]; xg += f->xg[i]; oo += f->oo[i]; og += f->og[i]; gg += f->gg[i];
    }
    float det = oo * gg - og * og;
    if (det <= 0.0f) return 0.0f;
    float a = (xo * gg - xg * og) / det;
    float c = (oo * xg - og * xo) / det;
    if (a <= 0.0f || c <= 0.0f) return 0.0f;
    float rho = c / a;
    return rho > 1.0f ? 1.0f : rho;
}

/* The light slot i's pulse and its tail explain, x = a o + c g with a > 0 and
 * c >= 0 by least squares: (x h)^2 / h h at the best shape. */
static float pulse_fit(const SlotFit *f, int i)
{
    float xo = f->xo[i], xg = f->xg[i], oo = f->oo[i], og = f->og[i], gg = f->gg[i];
    if (oo <= 0 || xo <= 0) return 0.0f;
    float det = oo * gg - og * og;
    if (det > 0) {
        float a = (xo * gg - xg * og) / det;
        float c = (oo * xg - og * xo) / det;
        if (a > 0 && c > 0) return (xo * xo * gg - 2.0f * xo * xg * og + xg * xg * oo) / det;
    }
    return xo * xo / oo;
}

/* Lit slots among 0..8 (bits 1..9 of the mask, slot -1 at bit 0) for a common
 * rate a; returns a's numerator and denominator.
 * A slot's fitted rate a_b is uncertain by the readings' noise, v_b =
 * sigma^2 / sum o^2, and by how far the light departs from the model. A lit
 * slot departs by LIT_MISMATCH of a: a saturated reading a few dozen cycles
 * long samples one part of a pulse whose true shape is no rectangle, and the
 * pulse's tail fills the readings after it. A dark slot departs by
 * DARK_MISMATCH of a: the tail of the pulse before, and the background's
 * error. The slot is lit when that hypothesis explains a_b better: at half of
 * a when noise dominates, at about a quarter when the model's mismatch does. */
#define LIT_MISMATCH 0.4f
#define DARK_MISMATCH 0.1f
/* Evidence (log-likelihood ratio) for a pulse that makes or vetoes a byte, and
 * for every slot of a byte the packet's track lays. */
#define PULSE_EVIDENCE 2.0f
#define LOCK_EVIDENCE 2.0f

/* The log-likelihood ratio of lit over dark. */
static float lit_evidence(float ab, float a, float v)
{
    float ml = v + LIT_MISMATCH * LIT_MISMATCH * a * a;
    float md = v + DARK_MISMATCH * DARK_MISMATCH * a * a;
    return 0.5f * (ab * ab / md - (ab - a) * (ab - a) / ml - __builtin_logf(ml / md));
}

/* The same test without a division or a logarithm per slot. With z = a_b / a
 * the slot's fraction of the byte's rate and u = a^2 hh / sigma^2 its signal
 * to noise, twice the evidence is A z^2 - B (z - 1)^2 - L with
 * A = u / (1 + DARK_MISMATCH^2 u), B = u / (1 + LIT_MISMATCH^2 u) and
 * L = ln(A / B): above 2E exactly when z exceeds the positive root z*(u, E),
 * which runs from ~0.58 (noise) down to ~0.25 (mismatch). A table over log2 u
 * holds z* for E = 0 (lit) and E = PULSE_EVIDENCE (a pulse that vetoes). */
enum { ZT_LOG_MIN = -12, ZT_LOG_MAX = 40, ZT_N = ZT_LOG_MAX - ZT_LOG_MIN + 2 };
_Static_assert(sizeof zt_lit / sizeof zt_lit[0] == ZT_N, "tools/ir_tables.py out of step");

static inline float z_threshold(const float *table, float u)
{
    union { float f; uint32_t i; } v = { .f = u };
    int32_t e = (int32_t)((v.i >> 23) & 255u) - 127 - ZT_LOG_MIN;
    /* Below the table a slot the readings barely see: as u -> 0, z* -> 1/2
     * for a bit's own call, and without bound for a pulse that would veto. */
    if (e < 0) return table == zt_pulse ? 1e30f : table[0];
    if (e >= ZT_N - 1) return table[ZT_N - 1];
    float m = (float)(v.i & 0x7fffffu) * (1.0f / 8388608.0f);
    return table[e] + (table[e + 1] - table[e]) * m;
}

/* Whether a slot with sums xh, hh holds a pulse at rate a: xh > z* a hh. */
static inline bool lit_at(const float *table, float xh, float hh, float a, float a2_s2)
{
    return xh > 0 && xh > z_threshold(table, a2_s2 * hh) * a * hh;
}

PRICED static uint32_t classify(const SlotFit *f, int32_t noise, float rho, float *num, float *den)
{
    *num = 0;
    *den = 1;
    float xh, hh;
    shape_sums(f, 1, rho, &xh, &hh);
    if (xh <= 0 || hh <= 0) return 0;
    float sigma2 = (float)noise * (float)noise;
    float n = xh, d = hh;
    uint32_t lit = 0;
    float inv_s2 = 1.0f / sigma2;
    for (int pass = 0; pass < 3; ++pass) {
        float a = n / d;
        float a2_s2 = a * a * inv_s2;
        lit = 0;
        float nn = 0, dd = 0;
        for (int i = 1; i <= 9; ++i) {
            shape_sums(f, i, rho, &xh, &hh);
            if (hh <= 0) continue;
            if (lit_at(zt_lit, xh, hh, a, a2_s2)) {
                lit |= 1u << i;
                nn += xh;
                dd += hh;
            }
        }
        if (dd <= 0 || !(lit & 2u)) return 0;
        n = nn;
        d = dd;
    }
    *num = n;
    *den = d;
    return lit;
}

/* Whether slot i holds a pulse at the common rate, on evidence: the start
 * pulse that makes a byte, and the idle slot before it or the stop slot that
 * veto one. A slot the readings barely see (the ring's start, a blind gap,
 * saturated readings whose charge the poll gap blurs) holds no pulse. */

static bool slot_lit(const SlotFit *f, int i, int32_t noise, float rho, float num, float den)
{
    float xh, hh;
    shape_sums(f, i, rho, &xh, &hh);
    if (hh <= 0 || xh <= 0) return false;
    float a = num / den;
    return lit_at(zt_pulse, xh, hh, a, a * a / ((float)noise * (float)noise));
}

typedef struct {
    uint32_t t0;
    int32_t period;
    int32_t width;
    float score;
} Lattice;

/* Bits under the pulse shape alone, then with the tail the lit slots show. */
static uint32_t fit_byte(const SlotFit *f, int32_t noise, float *rho, float *num, float *den)
{
    *rho = 0.0f;
    uint32_t lit = classify(f, noise, 0.0f, num, den);
    if (!lit) return 0;
    *rho = fit_tail(f, lit);
    if (*rho > 0.0f) lit = classify(f, noise, *rho, num, den);
    return lit;
}

/* The readings of one decision as intervals on a line, with running sums.
 * A pulse window's sums: the readings wholly inside contribute sum w x d and
 * sum w d^2, differences of running sums; the two at its edges are summed
 * piecewise. Its tail's: the light after the pulse decays as exp(-t / tau), so
 * over the readings from the first after the pulse's end the tail sums are
 * that reading's decay times a sum each reading carries back to the one
 * before, decayed over the time between them; less the same from the
 * reading across the next slot's onset. A slot's sums cost a few
 * lookups, however many readings it covers or its tail reaches. */
typedef struct {
    const IrReading *ring;
    uint32_t first, origin;
    int32_t n;
    const float *w, *x;   /* each reading's weight and excess rate */
    float pxd[INFRARED_READING_RING + 1], pdd[INFRARED_READING_RING + 1];
    float txg[INFRARED_READING_RING + 1], tgg[INFRARED_READING_RING + 1];
    uint8_t at_onset[SLOTS], at_end[SLOTS], at_span[SLOTS], at_next[SLOTS];   /* where each slot's last lookups landed */
} Span;

_Static_assert(INFRARED_READING_RING <= 255, "span cursors are bytes");
/* A decision's scratch. The firmware runs one decoder on one task; the host
 * verifier runs one per thread, so there each thread keeps its own. */
#ifdef ESP_PLATFORM
#define DECISION_SCRATCH static
#else
#define DECISION_SCRATCH static _Thread_local
#endif
DECISION_SCRATCH Span span;

static inline int32_t span_rs(int32_t i)
{
    return (int32_t)(span.ring[(span.first + (uint32_t)i) & RING_MASK].release - span.origin);
}

static inline int32_t span_re(int32_t i)
{
    return (int32_t)(span.ring[(span.first + (uint32_t)i) & RING_MASK].crossing - span.origin);
}

/* exp(-t / TAIL_TAU) for t >= 0 cycles, from two tables. */
enum { EXP_FINE = 16, EXP_COARSE = 8 * TAIL_TAU / EXP_FINE };
_Static_assert(sizeof decay_coarse / sizeof decay_coarse[0] == EXP_COARSE &&
               sizeof decay_fine / sizeof decay_fine[0] == EXP_FINE, "tools/ir_tables.py out of step");
static inline float decay(int32_t t)
{
    if (t >= EXP_COARSE * EXP_FINE) return 0.0f;
    return decay_coarse[t / EXP_FINE] * decay_fine[t % EXP_FINE];
}

PRICED static void span_build(InfraredDecoder *decoder, uint32_t first, uint32_t end, const float *w, const float *xs)
{
    span.ring = decoder->ring;
    span.first = first;
    span.origin = slot(decoder, first)->release;
    span.n = (int32_t)(end - first);
    span.w = w;
    span.x = xs;
    span.pxd[0] = span.pdd[0] = 0.0f;
    for (int32_t i = 0; i < span.n; ++i) {
        float d = (float)(span_re(i) - span_rs(i));
        span.pxd[i + 1] = span.pxd[i] + w[i] * xs[i] * d;
        span.pdd[i + 1] = span.pdd[i] + w[i] * d * d;
    }
    /* A reading wholly after a pulse's end e sees g = tau E(rs - e)(1 - E(d)),
     * E(t) = exp(-t / tau): txg[k] = sum over j >= k of w x (1 - E(d)) E(rs_j - rs_k),
     * tgg[k] the same for w (1 - E(d))^2 with E squared. */
    span.txg[span.n] = span.tgg[span.n] = 0.0f;
    for (int32_t i = span.n - 1; i >= 0; --i) {
        float q = i + 1 < span.n ? decay(span_rs(i + 1) - span_rs(i)) : 0.0f;
        float c = 1.0f - decay(span_re(i) - span_rs(i));
        span.txg[i] = w[i] * xs[i] * c + q * span.txg[i + 1];
        span.tgg[i] = w[i] * c * c + q * q * span.tgg[i + 1];
    }
    for (int i = 0; i < SLOTS; ++i) span.at_onset[i] = span.at_end[i] = span.at_span[i] = span.at_next[i] = 0;
}

/* The first reading ending after t, and the first starting at or after t,
 * walked from where the last lookup landed: a search's lattices move little. */
static inline int32_t span_ending_after(int32_t t, uint8_t *at)
{
    int32_t i = *at;
    while (i > 0 && span_re(i - 1) > t) --i;
    while (i < span.n && span_re(i) <= t) ++i;
    *at = (uint8_t)i;
    return i;
}

static inline int32_t span_starting_from(int32_t t, uint8_t *at)
{
    int32_t i = *at;
    while (i > 0 && span_rs(i - 1) >= t) --i;
    while (i < span.n && span_rs(i) < t) ++i;
    *at = (uint8_t)i;
    return i;
}

/* Each slot's sums for a lattice. */
static void pulse_sums(uint32_t t0, int32_t period, int32_t width, uint32_t slots, SlotFit *f)
{
    COST(COST_FITS, slots == ALL_SLOTS);
    int32_t a = (int32_t)(t0 - span.origin) - period;
    for (int s = 0; s < SLOTS; ++s, a += period) {
        if (!(slots & (1u << s))) {
            f->xo[s] = f->oo[s] = f->xg[s] = f->og[s] = f->gg[s] = 0.0f;
            continue;
        }
        COST(COST_VISITS, 1);
        int32_t b = a + width;
        /* Slots run in order: a slot's readings start no earlier than the
         * last slot's. */
        if (s > 0) {
            if (span.at_onset[s] < span.at_end[s - 1] - 1) span.at_onset[s] = (uint8_t)(span.at_end[s - 1] - 1);
            if (span.at_end[s] < span.at_onset[s]) span.at_end[s] = span.at_onset[s];
            if (span.at_span[s] < span.at_end[s]) span.at_span[s] = span.at_end[s];
            if (span.at_next[s] < span.at_end[s]) span.at_next[s] = span.at_end[s];
        }
        /* The pulse [a, b): readings i..j overlap it. */
        int32_t i = span_ending_after(a, &span.at_onset[s]);
        int32_t m = span_starting_from(b, &span.at_end[s]), j = m - 1;
        float xo = 0.0f, oo = 0.0f, xg = 0.0f, og = 0.0f, gg = 0.0f;
        if (i <= j) {
            int32_t rsi = span_rs(i), rej = span_re(j);
            if (i == j) {
                float o = (float)((rej < b ? rej : b) - (rsi > a ? rsi : a));
                xo = span.w[i] * span.x[i] * o;
                oo = span.w[i] * o * o;
            } else {
                float oi = (float)(span_re(i) - (rsi > a ? rsi : a));
                float oj = (float)((rej < b ? rej : b) - span_rs(j));
                xo = span.w[i] * span.x[i] * oi + span.w[j] * span.x[j] * oj + (span.pxd[j] - span.pxd[i + 1]);
                oo = span.w[i] * oi * oi + span.w[j] * oj * oj + (span.pdd[j] - span.pdd[i + 1]);
            }
            /* Reading j runs past the pulse's end: it holds the tail's start. */
            if (rej > b) {
                int32_t rsj = span_rs(j), lo = rsj > a ? rsj : a;
                float g = (float)TAIL_TAU * (1.0f - decay(rej - b));
                xg = span.w[j] * span.x[j] * g;
                gg = span.w[j] * g * g;
                og = span.w[j] * (float)(b - lo) * g;
            }
        }
        /* The readings after it that start within TAIL_SPAN of its end and
         * end before the next slot's onset (the one across it holds the
         * next pulse). */
        int32_t k = span_starting_from(b + TAIL_SPAN, &span.at_span[s]);
        int32_t kn = span_ending_after(a + period, &span.at_next[s]);
        if (kn < k) k = kn;
        if (m < k) {
            float tm = (float)TAIL_TAU * decay(span_rs(m) - b);
            float tk = k < span.n ? (float)TAIL_TAU * decay(span_rs(k) - b) : 0.0f;
            xg += tm * span.txg[m] - tk * span.txg[k];
            gg += tm * tm * span.tgg[m] - tk * tk * span.tgg[k];
            if (gg < 0.0f) gg = 0.0f;   /* rounding, where the tail is next to nothing */
        }
        f->xo[s] = xo;
        f->oo[s] = oo;
        f->xg[s] = xg;
        f->og[s] = og;
        f->gg[s] = gg;
    }
}

static void try_lattice(InfraredDecoder *decoder, uint32_t first, uint32_t end, const float *w,
                        const float *xs, uint32_t t0, int32_t period, int32_t width, Lattice *best)
{
    (void)first; (void)end; (void)w; (void)xs;
    SlotFit f;
    float num, den, rho;
    pulse_sums(t0, period, width, ALL_SLOTS, &f);
    if (!fit_byte(&f, reading_noise(decoder), &rho, &num, &den)) return;
    /* The variance the lattice explains: each slot's background, then the
     * pulses, (sum x h)^2 / sum h^2 over lit slots. */
    float score = num * (num / den);
#ifdef IR_SCORE_DEBUG
    if (getenv("IR_SCORES")) {
        uint32_t lit = fit_byte(&f, reading_noise(decoder), &rho, &num, &den);
        printf("S %u %d %d %.0f lit=%03x a=%.0f rho=%.2f", t0, period, width, score, lit, num / den, rho);
        if (getenv("IR_SLOTS")) for (int i = 0; i < SLOTS; ++i) { float xh, hh; shape_sums(&f, i, rho, &xh, &hh); printf(" %.0f/%.0f", hh > 0 ? xh / hh : 0, hh); }
        printf("\n");
    }
#endif
    if (score > best->score) {
        best->score = score;
        best->t0 = t0;
        best->period = period;
        best->width = width;
    }
}

/* The onsets the start reading allows: its pulse reached it, so it began at
 * most a pulse before the reading's release (before the reading before's, if
 * that one holds part of it), and no later than the next reading's crossing. */
PRICED static void onset_range(InfraredDecoder *decoder, uint32_t *lo, uint32_t *hi)
{
    if (decoder->predicted) {
        *lo = decoder->predicted_onset - (uint32_t)decoder->predicted_reach;
        *hi = decoder->predicted_onset + (uint32_t)decoder->predicted_reach;
        return;
    }
    uint32_t k = decoder->trigger;
    const IrReading *r = slot(decoder, k);
    uint32_t earliest = r->release - INFRARED_MAX_PULSE_CYCLES;
    if (k > 0u) {
        const IrReading *p = slot(decoder, k - 1u);
        if (p->x > 0) earliest = p->release - INFRARED_MAX_PULSE_CYCLES;
    }
    *lo = earliest;
    *hi = slot(decoder, k + 1u)->crossing;
}

/* Index of the first reading crossing after cycle, searching back from the trigger. */
PRICED static uint32_t first_after(InfraredDecoder *decoder, uint32_t cycle)
{
    uint32_t i = decoder->trigger;
    uint32_t oldest = decoder->pushed > INFRARED_READING_RING ? decoder->pushed - INFRARED_READING_RING : 0u;
    while (i > oldest && (int32_t)(slot(decoder, i - 1u)->crossing - cycle) > 0) i--;
    return i;
}

static bool lattice_ready(InfraredDecoder *decoder)
{
    if (decoder->trigger + 1u >= decoder->pushed) return false;
    uint32_t lo, hi;
    onset_range(decoder, &lo, &hi);
    uint32_t horizon = hi + 9u * BIT_MAX + PULSE_WINDOW + DARK_GUARD;
    return (int32_t)(slot(decoder, decoder->pushed - 1u)->crossing - horizon) > 0;
}

/* The packet's clock and pulse, from its bytes so far. Bytes sent back to back
 * start at t_k = t_0 + 10 k T: the period is the least-squares slope of the
 * onsets over the byte count, and predicts the next onset to within the
 * onsets' error over the fit. A byte's onset is good to its readings: one
 * that holds a whole pulse places it anywhere along its length, about 0.3 of
 * the length either way. The width is the mean of the bytes' fits. */
static uint32_t track_next(const InfraredDecoder *decoder, int32_t *reach);

PRICED static void follow_track(InfraredDecoder *decoder, const Lattice *best, bool tracked, float sigma)
{
    if (!tracked) {
        decoder->track_anchor = best->t0;
        decoder->track_bytes = 0;
        decoder->track_period = best->period;
        decoder->track_wsum = 0;
        decoder->track_st = decoder->track_skt = 0;
        decoder->track_sigma = sigma;
        decoder->track_r2 = 0.0f;
        decoder->track_rn = 0;
    } else {
        if (decoder->track_bytes > 0u) {
            int32_t reach;
            float miss = (float)(int32_t)(best->t0 - track_next(decoder, &reach));
            decoder->track_r2 += miss * miss;
            decoder->track_rn++;
        }
        int64_t k = ++decoder->track_bytes;
        int64_t t = (int32_t)(best->t0 - decoder->track_anchor);
        decoder->track_st += t;
        decoder->track_skt += k * t;
        /* Over k = 0..n (t_0 = 0): Sk = n(n+1)/2, Skk = n(n+1)(2n+1)/6. */
        int64_t n = k + 1, sk = k * (k + 1) / 2, skk = k * (k + 1) * (2 * k + 1) / 6;
        float slope = (float)(n * decoder->track_skt - sk * decoder->track_st) / (float)(n * skk - sk * sk);
        decoder->track_period = (int32_t)(slope * 0.1f + 0.5f);
        decoder->track_sigma += (sigma - decoder->track_sigma) / (float)n;
    }
    decoder->track_wsum += (uint32_t)best->width;
    decoder->track_width = (int32_t)(decoder->track_wsum / (decoder->track_bytes + 1u));
    decoder->track_valid = true;
}

/* A byte's onset error: 0.3 of its readings' mean length. */
PRICED static float onset_error(InfraredDecoder *decoder, uint32_t first, uint32_t end)
{
    if (end - first < 2u) return 64.0f;
    int32_t span = (int32_t)(slot(decoder, end - 1u)->crossing - slot(decoder, first)->release);
    float e = 0.3f * (float)span / (float)(end - first);
    return e > 8.0f ? e : 8.0f;
}

/* Where the packet's next byte starts, and how far off that may be. */
PRICED static uint32_t track_next(const InfraredDecoder *decoder, int32_t *reach)
{
    int64_t k = decoder->track_bytes, n = k + 1;
    float mk = (float)k * 0.5f;
    float mt = (float)decoder->track_st / (float)n;
    float slope = (float)decoder->track_period * 10.0f;
    float next = mt + slope * ((float)(k + 1) - mk);
    /* Prediction error of a line fitted to n points at k = 0..n-1. */
    float skk = (float)(n * (n * n - 1)) / 12.0f;
    float d = (float)(k + 1) - mk;
    float var = decoder->track_sigma * decoder->track_sigma * (1.0f / (float)n + (skk > 0 ? d * d / skk : 1.0f));
    *reach = (int32_t)(2.0f * __builtin_sqrtf(var));
    return decoder->track_anchor + (uint32_t)(int32_t)(next + 0.5f);
}

/* The scan reads no readings while a byte is pending, so its background
 * stands still while the light moves (a dimmer's lamp, a cloud). The lattice
 * measured the background under every reading from both sides of it; the scan
 * goes on from that at reading k. */
PRICED static void rebase_background(InfraredDecoder *decoder, uint32_t first, const float *xs, uint32_t k)
{
    const IrReading *r = slot(decoder, k);
    int32_t d = (int32_t)(r->crossing - r->release);
    if (d > 0) decoder->r_bg = (int32_t)(((int64_t)(r->q - (int32_t)xs[k - first]) << 8) / d);
}

/* The light a set of lit slots explains for a lattice: (sum x h)^2 / sum h h. */
PRICED static float lit_score(uint32_t t0, int32_t period, int32_t width, uint32_t lit, float rho)
{
    SlotFit f;
    pulse_sums(t0, period, width, lit, &f);
    float n = 0.0f, d = 0.0f;
    for (int i = 1; i <= 9; ++i) {
        if (!(lit & (1u << i))) continue;
        float xh, hh;
        shape_sums(&f, i, rho, &xh, &hh);
        n += xh;
        d += hh;
    }
    return n > 0.0f && d > 0.0f ? n * n / d : 0.0f;
}

/* Onset, period and width each finer in turn, the steps halving each round. */
PRICED static void refine(InfraredDecoder *decoder, uint32_t first, uint32_t end, const float *w, const float *xs,
                   Lattice *best, int32_t dt, int32_t dp, int32_t dw, int rounds)
{
    for (int round = 0; round < rounds; ++round, dt >>= 1, dp >>= 1, dw >>= 1) {
        for (int param = 0; param < 3; ++param) {
            int32_t step = param == 0 ? dt : param == 1 ? dp : dw;
            if (step <= 0) continue;
            for (int sign = -1; sign <= 1; sign += 2) {
                Lattice c = *best;
                if (param == 0) c.t0 += (uint32_t)(sign * step);
                else if (param == 1) c.period += sign * step;
                else c.width += sign * step;
                if (c.period < BIT_MIN || c.period > BIT_MAX) continue;
                float before = best->score;
                try_lattice(decoder, first, end, w, xs, c.t0, c.period, c.width, best);
                if (best->score > before) break;
            }
        }
    }
}

/* The byte a lattice lays: which slots are lit, each slot as the charge of a
 * full pulse at its fitted rate, and the verdict: 1 a byte, 2 no start pulse,
 * 3 a pulse before the start (not a start), 4 a pulse in the stop slot, 5 a
 * pulse beside a dark slot. */
DECISION_SCRATCH float judge_doubt, judge_shift;
static int judge(InfraredDecoder *decoder, uint32_t first, uint32_t end, const float *w, const float *xs,
                 const Lattice *best, uint32_t *lit, int32_t *e, int32_t *amp)
{
    SlotFit f;
    float num, den, rho;
    int32_t noise = reading_noise(decoder);
    pulse_sums(best->t0, best->period, best->width, ALL_SLOTS, &f);
    /* Each pulse leaves the transmitter within its own edge jitter of the
     * lattice: each slot is read where its pulse fits the readings best. */
    float fit[SLOTS], at[3][SLOTS];
    for (int i = 0; i < SLOTS; ++i) fit[i] = at[1][i] = f.oo[i] > 0 && f.xo[i] > 0 ? f.xo[i] * f.xo[i] / f.oo[i] : 0.0f;
    for (int32_t dj = -JITTER_STEP; dj <= JITTER_STEP; dj += JITTER_STEP) {
        if (!dj) continue;
        SlotFit g;
        pulse_sums(best->t0 + (uint32_t)dj, best->period, best->width, ALL_SLOTS, &g);
        for (int i = 0; i < SLOTS; ++i) {
            float gi = g.oo[i] > 0 && g.xo[i] > 0 ? g.xo[i] * g.xo[i] / g.oo[i] : 0.0f;
            at[dj > 0 ? 2 : 0][i] = gi;
            if (gi > fit[i]) {
                fit[i] = gi;
                f.xo[i] = g.xo[i]; f.xg[i] = g.xg[i]; f.oo[i] = g.oo[i]; f.og[i] = g.og[i]; f.gg[i] = g.gg[i];
            }
        }
    }
    *lit = fit_byte(&f, noise, &rho, &num, &den);
    /* The lit pulses read early, on time and late of the lattice: each one's
     * parabola peaks at its offset, and their mean, weighted by light, is
     * the lattice's. */
    float sv = 0.0f, sw = 0.0f;
    for (int i = 1; i <= 9; ++i) {
        if (!(*lit & (1u << i)) || at[1][i] <= 0.0f) continue;
        float curve = at[0][i] - 2.0f * at[1][i] + at[2][i], v;
        if (curve < 0.0f) {
            v = 0.5f * (at[0][i] - at[2][i]) / curve;
            if (v > 1.0f) v = 1.0f;
            if (v < -1.0f) v = -1.0f;
        } else {
            v = at[2][i] > at[0][i] ? 1.0f : -1.0f;
        }
        sv += v * at[1][i];
        sw += at[1][i];
    }
    judge_shift = sw > 0.0f ? sv / sw * (float)JITTER_STEP : 0.0f;
    for (int i = 0; i < SLOTS; ++i) {
        float xh, hh;
        shape_sums(&f, i, rho, &xh, &hh);
        e[i] = hh > 0 ? (int32_t)(xh * best->width / hh) : 0;
    }
    *amp = den > 0 ? (int32_t)(num * best->width / den) : 0;
    judge_doubt = 1e30f;
    if (den > 0) {
        for (int i = 1; i <= 9; ++i) {
            float xh, hh;
            shape_sums(&f, i, rho, &xh, &hh);
            if (hh <= 0) continue;
            float ev = lit_evidence(xh / hh, num / den, (float)noise * (float)noise / hh);
            if (ev < 0) ev = -ev;
            if (ev < judge_doubt) judge_doubt = ev;
        }
    }
    if (!(*lit & 2u) || e[1] <= decoder->q_v_allow || !slot_lit(&f, 1, noise, rho, num, den)) return 2;
    if (slot_lit(&f, 0, noise, rho, num, den)) return 3;
    if (slot_lit(&f, 10, noise, rho, num, den)) return 4;
    /* A dark slot is dark across its bit, but for the tail of the pulse
     * before (under 1% by then): a pulse a third of a width off its point
     * is light the lattice does not explain. */
    uint32_t unlit = ALL_SLOTS & ~(*lit & 0x3feu);
    for (int sign = -1; sign <= 1; sign += 2) {
        SlotFit g;
        pulse_sums(best->t0 + (uint32_t)(sign * best->width / 3), best->period, best->width, unlit, &g);
        for (int i = 0; i < SLOTS; ++i) {
            if (i >= 1 && i <= 9 && (*lit & (1u << i))) continue;
            if (slot_lit(&g, i, noise, rho, num, den)) return 5;
        }
    }
    return 1;
}

/* Decide the pending byte. Returns true with a byte when one was found. */
static bool __attribute__((noinline))
decide_byte(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    uint32_t lo, hi;
    COST(COST_DECIDES, 1);
    onset_range(decoder, &lo, &hi);
    uint32_t first = first_after(decoder, lo - BIT_MAX - ONSET_GUARD);
    /* The byte's readings, the bit before it and the bit after: however far
     * the ring runs ahead (a receiver behind its readings), the decision
     * reads the same ones. */
    uint32_t horizon = hi + 9u * BIT_MAX + PULSE_WINDOW + DARK_GUARD + BIT_NOMINAL;
    uint32_t end = decoder->trigger + 1u;
    while (end < decoder->pushed && (int32_t)(slot(decoder, end - 1u)->crossing - horizon) <= 0) end++;
    float w[INFRARED_READING_RING];
    float xs[INFRARED_READING_RING];
    reading_excess(decoder, first, end, reading_noise(decoder), xs, w);
    span_build(decoder, first, end, w, xs);
#ifdef IR_SCORE_DEBUG
    if (getenv("IR_XS")) { printf("X first=%u", first); for (uint32_t i = first; i != end && i < first + 60u; ++i) printf(" %u:%.0f/%.2f", slot(decoder, i)->crossing, xs[i - first], w[i - first]); printf("\n"); }
#endif

    Lattice best = { .score = 0 };
    int32_t e[SLOTS] = {0};
    int32_t amp = 0;
    uint32_t lit = 0;
    int verdict = 0;
    /* Inside a packet the transmitter's clock and pulse carry from the last
     * byte, and a byte sent back to back starts as the last one's stop slot
     * ends: the lattice is sought near there. A byte that does not show there
     * (a gap, a clock the track has wrong) is sought as the first of a packet
     * is: from its start reading, across the baud and pulse tolerances. */
    int32_t reach = 0;
    uint32_t next = decoder->track_valid ? track_next(decoder, &reach) : 0u;
    if (reach < ONSET_STEP / 2) reach = ONSET_STEP / 2;
    bool tracked = decoder->track_valid && decoder->track_bytes > 0u &&
                   (int32_t)(next - lo) >= -ONSET_STEP && (int32_t)(next - hi) <= ONSET_STEP;
    bool back_to_back = decoder->track_valid &&
                        (int32_t)(next - lo) >= -ONSET_STEP && (int32_t)(next - hi) <= ONSET_STEP;
    bool lost = false;
    COST(COST_TRACKED, tracked);
#ifdef IR_DECODER_COST
    unsigned long long fits_before = IR_DECODER_COST[COST_FITS];
#endif
    if (tracked) {
        /* Decision-directed: the slots lit at the predicted onset say where
         * the light is; the onset that puts most of it in their pulses is
         * the byte's, and its slots are judged again. */
        int32_t T = decoder->track_period, W = decoder->track_width;
        uint32_t t = next;
        /* A track that has measured its own misses and predicts within the
         * jitter reads lays the byte: judged where it predicts, the lit
         * pulses' early and late reads measure the onset for the track. */
        bool locked = false;
        if (decoder->track_rn >= 3u) {
            float n = (float)(decoder->track_bytes + 1u), k = (float)decoder->track_bytes;
            float d = k + 1.0f - 0.5f * k, skk = n * (n * n - 1.0f) / 12.0f;
            float var = decoder->track_r2 / (float)decoder->track_rn * (1.0f / n + d * d / skk);
            if (4.0f * var <= (float)(EDGE_JITTER * EDGE_JITTER)) {
                best.t0 = next;
                best.period = T;
                best.width = W;
                best.score = 1.0f;
                verdict = judge(decoder, first, end, w, xs, &best, &lit, e, &amp);
                locked = verdict == 1 && judge_doubt >= LOCK_EVIDENCE;
                if (locked) best.t0 = next + (uint32_t)(int32_t)(judge_shift + (judge_shift > 0 ? 0.5f : -0.5f));
                else best.score = 0;
            }
        }
        for (int round = 0; !locked && round < 2; ++round) {
            SlotFit f;
            float num, den, rho;
            pulse_sums(t, T, W, ALL_SLOTS, &f);
            uint32_t set = fit_byte(&f, reading_noise(decoder), &rho, &num, &den);
            /* No start pulse at the prediction: look for one across the
             * reach, outward a half pulse at a time. */
            for (int32_t k = W / 2; !set && round == 0 && k <= reach + W / 2; k += W / 2) {
                for (int sign = 1; sign >= -1 && !set; sign -= 2) {
                    t = next + (uint32_t)(sign * k);
                    pulse_sums(t, T, W, ALL_SLOTS, &f);
                    set = fit_byte(&f, reading_noise(decoder), &rho, &num, &den);
                }
            }
            if (!set) break;
            /* The lit slots' light against the onset peaks where their
             * pulses sit, smooth over a fraction of a pulse: climb to the
             * peak in steps of a quarter pulse, then take the vertex of the
             * parabola through it and its neighbours, at that step and at a
             * quarter of it. */
            float top = lit_score(t, T, W, set, rho);
            int32_t step = round == 0 ? W / 4 : ONSET_STEP / 4;
            for (int pass = 0; pass < 2; ++pass, step >>= 2) {
                float lo_s = lit_score(t - (uint32_t)step, T, W, set, rho);
                float hi_s = lit_score(t + (uint32_t)step, T, W, set, rho);
                for (int k = 0; k < 8 && (lo_s > top || hi_s > top) &&
                                (int32_t)(t - next) <= reach + W && (int32_t)(next - t) <= reach + W; ++k) {
                    if (hi_s > lo_s) {
                        lo_s = top; top = hi_s; t += (uint32_t)step;
                        hi_s = lit_score(t + (uint32_t)step, T, W, set, rho);
                    } else {
                        hi_s = top; top = lo_s; t -= (uint32_t)step;
                        lo_s = lit_score(t - (uint32_t)step, T, W, set, rho);
                    }
                }
                float curve = lo_s - 2.0f * top + hi_s;
                if (curve < 0.0f) {
                    float v = 0.5f * (lo_s - hi_s) / curve;
                    if (v > 0.5f) v = 0.5f;
                    if (v < -0.5f) v = -0.5f;
                    int32_t dv = (int32_t)(v * (float)step + (v > 0 ? 0.5f : -0.5f));
                    if (dv) {
                        float sc = lit_score(t + (uint32_t)dv, T, W, set, rho);
                        if (sc > top) { top = sc; t += (uint32_t)dv; }
                    }
                }
                if (step < 4) break;
            }
            best.t0 = t;
            best.period = T;
            best.width = W;
            best.score = top;
        }
        if (!locked && best.score > 0) verdict = judge(decoder, first, end, w, xs, &best, &lit, e, &amp);
#ifdef IR_SCORE_DEBUG
        if (getenv("IR_CHK") && verdict == 1) {
            float doubt = judge_doubt;
            Lattice ref = { .score = 0 };
            for (int32_t W = WIDTH_MIN; W <= WIDTH_MAX; W += W / 3)
                for (int32_t T = BIT_MIN; T <= BIT_MAX; T += BIT_STEP)
                    for (uint32_t t0 = lo; (int32_t)(t0 - hi) <= 0; t0 += ONSET_STEP)
                        try_lattice(decoder, first, end, w, xs, t0, T, W, &ref);
            uint32_t rlit = 0; int32_t re[SLOTS], ramp; int rv = 0;
            if (ref.score > 0) {
                for (int round = 0; round < 2; ++round) {
                    uint32_t t_best = ref.t0; int32_t p_best = ref.period, w_best = ref.width;
                    for (int dw = -1; dw <= 1; ++dw) { int32_t W = w_best + dw * (w_best >> 3);
                        for (int dp = -BIT_STEP / 2; dp <= BIT_STEP / 2; dp += BIT_STEP / 4) {
                            if (p_best + dp < BIT_MIN || p_best + dp > BIT_MAX) continue;
                            for (int dt = -ONSET_STEP / 2; dt <= ONSET_STEP / 2; dt += ONSET_STEP / 4)
                                if (dt || dp || dw) try_lattice(decoder, first, end, w, xs, t_best + (uint32_t)dt, p_best + dp, W, &ref); } }
                }
                rv = judge(decoder, first, end, w, xs, &ref, &rlit, re, &ramp);
            }
            printf("CHK %s doubt=%.2f ratio=%.3f k=%u dt=%d\n", (rv == 1 && (rlit & 0x3feu) == (lit & 0x3feu)) ? "same" : "diff",
                   doubt, decoder->byte_amplitude ? (float)amp / (float)decoder->byte_amplitude : 0.0f, decoder->track_bytes,
                   (int32_t)(best.t0 - next));
            judge_doubt = doubt;
        }
#endif
        /* Locked: every slot plainly lit or plainly dark. A slot between says
         * the lattice is off the pulses. */
        if (verdict != 1 || judge_doubt < LOCK_EVIDENCE) {
            lost = true;
            tracked = false;
            best.score = 0;
        }
    }
#ifdef IR_DECODER_COST
    if (tracked) COST(COST_TRACKED_FITS, IR_DECODER_COST[COST_FITS] - fits_before);
#endif
    if (decoder->predicted && (verdict == 0 || verdict == 2)) {
        /* No start pulse where the track put one: the packet ended. */
        lost = true;
    } else if (!tracked && lost) {
        lost = false;
        /* A byte the packet's track did not find: the full search. */
        for (int32_t W = WIDTH_MIN; W <= WIDTH_MAX; W += W / 3) {
            for (int32_t T = BIT_MIN; T <= BIT_MAX; T += BIT_STEP) {
                for (uint32_t t0 = lo; (int32_t)(t0 - hi) <= 0; t0 += ONSET_STEP) {
                    try_lattice(decoder, first, end, w, xs, t0, T, W, &best);
                }
            }
        }
        verdict = 0;
        if (best.score > 0) {
            for (int round = 0; round < 2; ++round) {
                uint32_t t_best = best.t0;
                int32_t p_best = best.period, w_best = best.width;
                for (int dw = -1; dw <= 1; ++dw) {
                    int32_t W = w_best + dw * (w_best >> 3);
                    for (int dp = -BIT_STEP / 2; dp <= BIT_STEP / 2; dp += BIT_STEP / 4) {
                        if (p_best + dp < BIT_MIN || p_best + dp > BIT_MAX) continue;
                        for (int dt = -ONSET_STEP / 2; dt <= ONSET_STEP / 2; dt += ONSET_STEP / 4) {
                            if (dt || dp || dw) try_lattice(decoder, first, end, w, xs, t_best + (uint32_t)dt, p_best + dp, W, &best);
                        }
                    }
                }
            }
            verdict = judge(decoder, first, end, w, xs, &best, &lit, e, &amp);
        }
    } else if (!tracked) {
        /* The start pulse first, from the readings about it alone: its width.
         * Then the onset and period at that width. */
        int32_t sw = 0;
        float start = 0.0f;
        for (int32_t W = WIDTH_MIN; W <= WIDTH_MAX; W += W / 3) {
            for (uint32_t t0 = lo; (int32_t)(t0 - hi) <= 0; t0 += ONSET_STEP) {
                SlotFit g;
                pulse_sums(t0, BIT_NOMINAL, W, 3u, &g);
                /* The pulse and its tail; light in the slot before the start
                 * counts against it. */
                float fit = pulse_fit(&g, 1);
                if (g.oo[0] > 0 && g.xo[0] > 0) fit -= g.xo[0] * g.xo[0] / g.oo[0];
                if (fit > start) { start = fit; sw = W; }
            }
        }
        verdict = 0;
        if (start > 0.0f) {
            /* A period error moves slot b by b dT: at the nominal period the
             * onset that fits best is a compromise across the slots: the
             * start's when its pulse dominates, the middle's when the slots
             * share the light. The period is sought from the two onsets that
             * fit best, pivoting on the start and on the middle (-4 dT). */
            Lattice top[2] = { { .score = 0 }, { .score = 0 } };
            for (uint32_t t0 = lo; (int32_t)(t0 - hi) <= 0; t0 += ONSET_STEP) {
                Lattice c = { .score = 0 };
                try_lattice(decoder, first, end, w, xs, t0, BIT_NOMINAL, sw, &c);
                if (c.score > top[0].score) { top[1] = top[0]; top[0] = c; }
                else if (c.score > top[1].score) top[1] = c;
            }
            for (int k = 0; k < 2; ++k) {
                if (top[k].score <= 0) continue;
                if (top[k].score > best.score) best = top[k];
                for (int32_t T = BIT_MIN; T <= BIT_MAX; T += BIT_STEP) {
                    if (T == BIT_NOMINAL) continue;
                    try_lattice(decoder, first, end, w, xs, top[k].t0, T, sw, &best);
                    try_lattice(decoder, first, end, w, xs, top[k].t0 - (uint32_t)(4 * (T - BIT_NOMINAL)), T, sw, &best);
                }
            }
        }
        if (best.score > 0) {
            refine(decoder, first, end, w, xs, &best, ONSET_STEP / 2, BIT_STEP / 2, best.width >> 3, 3);
            verdict = judge(decoder, first, end, w, xs, &best, &lit, e, &amp);
        }
    }
#ifdef IR_DECODER_TRACE
#ifdef IR_SCORE_DEBUG
    if (getenv("IR_XS")) printf("W %d tracked=%d doubt=%.2f\n", best.width, tracked, judge_doubt);
#endif
    IR_LATTICE_TRACE(decoder, best.t0, best.period, e, amp, verdict);
#endif
    if (decoder->predicted && (lost || verdict != 1)) {
        /* No byte where the track put one: the packet ended, or the track
         * lost it. The scan takes up the readings after the last byte. */
        decoder->track_valid = false;
        decoder->predicted = false;
        decoder->pending = false;
        return false;
    }
    if (verdict != 1) {
        /* Not a byte: look for a start from the reading after this one, over
         * the background the readings either side of it show. */
        rebase_background(decoder, first, xs, decoder->trigger);
        decoder->track_valid = false;
        decoder->pending = false;
        decoder->scanned = decoder->trigger + 1u;
        return false;
    }
    uint8_t dark = 0;
    for (int i = 0; i < 8; ++i) {
        if (!(lit & (1u << (2 + i)))) dark |= (uint8_t)(1u << i);
    }
    byte->value = dark ^ 0xaau;
    byte->errors = 0;
    byte->completed_cycle = best.t0 + 9u * (uint32_t)best.period + (uint32_t)best.period / 2u;
    decoder->byte_amplitude = amp;
    follow_track(decoder, &best, tracked || back_to_back, onset_error(decoder, first, end));
    decoder->pending = false;
    decoder->predicted = false;
    /* Readings up to the stop slot's dark part belong to this byte. */
    uint32_t stop_dark = best.t0 + 9u * (uint32_t)best.period + PULSE_WINDOW;
    uint32_t i = decoder->trigger + 1u;
    while (i < decoder->pushed && (int32_t)(slot(decoder, i)->crossing - stop_dark) <= 0) i++;
    decoder->scanned = i;
    rebase_background(decoder, first, xs, i - 1u);
    decoder->prev_s = NO_PREVIOUS;
    decoder->settled_cycle = slot(decoder, i - 1u)->crossing;
    decoder->last_lit_crossing = decoder->settled_cycle;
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
                    if (decoder->predicted) {
                        decoder->predicted = false;
                        decoder->track_valid = false;
                    } else {
                        decoder->scanned = decoder->trigger + 1u;
                    }
                    continue;
                }
                return false;
            }
            if (decide_byte(decoder, byte)) return true;
            continue;
        }
        /* Inside a packet the track says where the next byte starts: the
         * readings before it need no scan for one, and the lattice measures
         * the background under them. The byte is decided from the reading
         * that holds the predicted onset. */
        if (decoder->track_valid && decoder->track_bytes > 0u) {
            int32_t reach;
            uint32_t next = track_next(decoder, &reach);
            if (reach < ONSET_STEP / 2) reach = ONSET_STEP / 2;
            uint32_t k = decoder->scanned;
            while (k < decoder->pushed && (int32_t)(slot(decoder, k)->crossing - next) <= 0) k++;
            if (k + 1u >= decoder->pushed) return false;
            decoder->predicted = true;
            decoder->predicted_onset = next;
            decoder->predicted_reach = reach;
            decoder->pending = true;
            decoder->trigger = k;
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
        const IrReading *r = slot(decoder, decoder->pushed - 1u);
        rates[n++] = reading_rate(r->q, (int32_t)(r->crossing - r->release));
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
