#include "infrared_decoder.h"
#include "ir_framer.h"
#include "ir_physics.h"
#include "infrared.h"

#include <string.h>

/* Turns sampler readings into light pulses and hands them to the 8N1 framer.
 *
 * A reading says the pad collected a known charge between its release and its
 * crossing. ir_physics turns that into the photocharge the reading collected
 * and its average light rate.
 *
 * Signal and background differ in one physical property: how long light stays
 * up. An IrDA pulse lasts at most ~770 cycles as received. Everything else the
 * receiver sees that is brighter than the dark (ambient, lamps, a triac firing,
 * a remote's carrier mark, the tail after a saturating flash, the rail's droop
 * after our own transmission) either holds its level longer or only fades. So
 * the background behind a reading is the brightest level that some span of at
 * least OPENING_SPAN cycles around it holds throughout: a morphological opening
 * of the rate. Light above it that lasts less than the span is signal.
 *
 * A reading bounds its rate between its latest and earliest possible crossing.
 * The opening runs on the upper bound, so poll timing can only raise the
 * background, except that a stalled poll, whose interval is too wide to tell,
 * holds the background it does not exclude. The excess is taken at the
 * mid-poll crossing, less the most the poll timing can produce, and must clear
 * a noise floor measured at startup.
 *
 * The span is measured between readings, from the end of the first to the start
 * of the last: the stretch that the readings prove was lit. A pulse split across
 * two readings never proves more than its own width. */

enum {
    /* Longer than the widest received pulse (~770 cycles), shorter than a 56 kHz
     * remote's mark (~1070). */
    OPENING_SPAN = 900,
    RING_MASK = INFRARED_OPENING_RING - 1u,
    /* A window never holds more than ~6 readings (224-cycle minimum period);
     * past this many undecided readings, decide anyway. */
    RING_LIMIT = INFRARED_OPENING_RING - 8u,
    /* Startup decisions to learn the noise from before framing, without a
     * measure_noise() call (pre-recorded fixtures). */
    UNCALIBRATED_SAMPLES = 512
};

static inline void set_floor(InfraredDecoder *decoder);
#ifdef IR_DECODER_TRACE
/* Host replay only (e2e/ir_replay.py): sees each reading as it is decided. */
void IR_DECODER_TRACE(const InfraredDecoder *decoder, const IrReading *r, int32_t background,
                      int32_t excess);
#endif

static inline IrReading *slot(IrWindow *w, uint32_t index)
{
    return &w->ring[index & RING_MASK];
}

static void INFRARED_FAST_CODE reset_window(InfraredDecoder *decoder)
{
    IrWindow *w = &decoder->win;
    w->pushed = 0;
    w->eroded = 0;
    w->min_head = w->min_tail = 0;
    w->max_head = w->max_tail = 0;
    w->ready_count = 0;
    /* Light that was background before a transmission, a window change or a
     * lost stretch is still background after it: carry it over the readings
     * that do not yet have a full window behind them. */
    w->carry = w->bg_valid;
    decoder->noise_pending_valid = false;
}

static void INFRARED_FAST_CODE reset_pulse_state(InfraredDecoder *decoder)
{
    decoder->pulse = (InfraredPulse){0};
}

static void INFRARED_FAST_CODE reset_for_reacquire(InfraredDecoder *decoder)
{
    ir_framer_reset(decoder);
    reset_pulse_state(decoder);
    decoder->framer.framing_errors = 0;
    decoder->framer.pkt_rate_bias = 0;
    decoder->lead_lit = false;
    decoder->byte_lead = false;
}

void infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    set_floor(decoder);
}

void infrared_decoder_set_pad_probe(InfraredDecoder *decoder, uint32_t floating_blocks,
                                    uint16_t probe_dur, uint16_t probe_flt)
{
    decoder->direct_pulled = (floating_blocks == 0u);
    decoder->probe_dur = probe_dur;
    decoder->probe_flt = probe_flt;
}

void infrared_decoder_set_window(InfraredDecoder *decoder, uint32_t floating_blocks)
{
    bool next_direct = (floating_blocks == 0u);
    if (next_direct != decoder->direct_pulled) {
        decoder->direct_pulled = next_direct;
        decoder->floating_minimum = 0;
        reset_window(decoder);
        reset_for_reacquire(decoder);
    }
}

void infrared_decoder_rearm(InfraredDecoder *decoder)
{
    reset_window(decoder);
    reset_for_reacquire(decoder);
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
reject(InfraredDecoder *decoder, uint32_t cycle, uint8_t error, InfraredDecodedByte *byte)
{
    reset_for_reacquire(decoder);
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    return true;
}

/* ---- Noise floor ---------------------------------------------------------
 * Quiet excess is noise the operator lets through: supply ripple on the trip
 * charge, comparator noise, flicker faster than the span. The floor clears its
 * 99.9th percentile with a factor of two (a real StickS3 after a transfer
 * shows q99 ~300, q99.9 ~1400 and a maximum ~2300 over 6600 quiet readings:
 * the 99th percentile alone would let the tail through).
 * A follower estimates it from startup on, because the noise moves: after a
 * transfer a real StickS3 stalls the sampler on ~40% of readings. The follower
 * (in 1/64 charge) steps up 4000 on a reading above it and down 4 on one below,
 * so it settles where 0.1% of readings exceed it; it forgets ~600 charge per
 * 25 ms (9500 readings) and climbs as fast as the noise exceeds it.
 * Only the quiet line feeds it: an idle unlit reading more than a bit after
 * the last lit one, fed once the reading after it is unlit too. Readings at a
 * pulse's edges hold sub-threshold signal (a peer may already be talking at
 * startup); fed, they ratchet the floor up until it swallows the signal. */

enum { NOISE_FRAC_BITS = 6, NOISE_STEP_UP = 4000 };

static inline void set_floor(InfraredDecoder *decoder)
{
    int32_t floor = 2 * (decoder->noise_q999 >> NOISE_FRAC_BITS) + 512;
    if (floor < IR_MIN_CHARGE_THRESHOLD) floor = IR_MIN_CHARGE_THRESHOLD;
    if (floor > IR_Q_SCALE / 2) floor = IR_Q_SCALE / 2;
    decoder->q_v_allow = floor;
}

static inline void INFRARED_FAST_CODE follow_noise(InfraredDecoder *decoder, int32_t excess)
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

static inline void INFRARED_FAST_CODE
observe_noise(InfraredDecoder *decoder, const IrReading *r, int32_t excess, bool lit)
{
    if (lit) {
        decoder->noise_pending_valid = false;
        decoder->lit_seen = true;
        decoder->last_lit_crossing = r->crossing;
        return;
    }
    if (decoder->noise_pending_valid) follow_noise(decoder, decoder->noise_pending);
    decoder->noise_pending = excess;
    decoder->noise_pending_valid = !decoder->receiving_byte &&
        (!decoder->lit_seen ||
         (uint32_t)(r->release - decoder->last_lit_crossing) > IR_MAXIMUM_BIT_CYCLES);
}

/* ---- Framing glue --------------------------------------------------------- */

static inline void INFRARED_FAST_CODE
record_quiet_bound(InfraredDecoder *decoder, uint32_t release, uint32_t crossing)
{
    if ((uint32_t)(crossing - release) < INFRARED_MIN_PULSE_CYCLES) return;
    uint32_t qb = crossing - INFRARED_MIN_PULSE_CYCLES - INFRARED_INPUT_JITTER_CYCLES;
    uint32_t from_rel = release - INFRARED_RELEASE_LEAD_CYCLES;
    if (ir_later(from_rel, qb)) qb = from_rel;
    decoder->framer.quiet_bound = qb;
    decoder->framer.quiet_ready = true;
}

static inline bool INFRARED_FAST_CODE
try_emit_on_stop(InfraredDecoder *decoder, uint32_t release, uint32_t crossing,
                 bool crossed_floating, InfraredDecodedByte *byte)
{
    IrFramer *f = &decoder->framer;
    if (!decoder->receiving_byte) return false;
    uint32_t stop_end = f->start_latest + 9u * IR_MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES;
    if (!ir_later(release, stop_end)) return false;
    return ir_framer_emit(decoder, ir_framer_select_best(decoder), crossing, crossed_floating, byte);
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
classify(InfraredDecoder *decoder, const IrReading *r, int32_t excess, InfraredDecodedByte *byte)
{
    IrFramer *f = &decoder->framer;
    InfraredPulse *p = &decoder->pulse;
    uint32_t release = r->release;
    uint32_t crossing = r->crossing;
    int32_t floor = decoder->q_v_allow;
    /* A false start costs a byte; inside a byte the grid already constrains it. */
    int32_t thresh = decoder->receiving_byte ? floor : floor + (floor >> 1);

    if (excess <= thresh) {
        f->consecutive_lit = 0;
        observe_noise(decoder, r, excess, false);
        decoder->win.quiet_d_est = (uint16_t)(r->d > 65535 ? 65535 : r->d);
        record_quiet_bound(decoder, release, crossing);
        /* Light below the start threshold but well above the floor: if a byte
         * starts next, its start pulse may have straddled into this reading. */
        decoder->lead_lit = !decoder->receiving_byte && excess > (thresh >> 1);
        decoder->lead_crossing = crossing;
        if (p->active) {
            bool was_sat = p->saturated;
            uint32_t last_sat = p->last_sat_release;
            reset_pulse_state(decoder);
            if (decoder->receiving_byte && was_sat &&
                !ir_framer_constrain_pulse_end(decoder, last_sat, true)) {
                return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
            }
        }
        ir_framer_close_bits(decoder);
        return try_emit_on_stop(decoder, release, crossing, r->crossed_floating, byte);
    }

    if (f->consecutive_lit < 255u) f->consecutive_lit++;
    observe_noise(decoder, r, excess, true);
    bool is_sat = ir_is_saturated_charge(excess, r->d, r->crossed_floating);

    /* Physical onset bounds for the 8N1 interval framer. */
    uint32_t earliest_new = release - INFRARED_RELEASE_LEAD_CYCLES - INFRARED_MAX_PULSE_CYCLES;
    if (f->quiet_ready) {
        if (ir_later(f->quiet_bound, earliest_new)) earliest_new = f->quiet_bound;
        f->quiet_ready = false;
    }
    uint16_t qd = decoder->win.quiet_d_est;
    uint32_t same_span = (!is_sat && !f->byte_saturated && qd >= (IR_MINIMUM_BIT_CYCLES / 2u))
        ? 560u
        : ((qd >= 800u && !is_sat && !f->byte_saturated) ? 700u : IR_MAX_STRETCHED_PULSE_CYCLES);
    uint32_t earliest_same = release - INFRARED_RELEASE_LEAD_CYCLES - same_span;
    uint32_t latest = crossing + INFRARED_INPUT_JITTER_CYCLES;
    if (!decoder->receiving_byte) {
        decoder->byte_lead = decoder->lead_lit &&
                             (uint32_t)(release - decoder->lead_crossing) <= INFRARED_MIN_PULSE_CYCLES;
        decoder->byte_lead_crossing = decoder->lead_crossing;
    }
    decoder->lead_lit = false;

    bool completed = false;
    if (!ir_framer_feed_lit(decoder, release, crossing, same_span,
                            earliest_new, earliest_same, latest, excess, is_sat)) {
        if (ir_framer_try_retire_early(decoder, crossing, latest, r->crossed_floating, byte)) {
            completed = true;
            decoder->byte_lead = false;
            ir_framer_feed_lit(decoder, release, crossing, same_span,
                               earliest_new, earliest_same, latest, excess, is_sat);
        } else if (!f->byte_saturated && f->consecutive_lit >= 12u) {
            reset_for_reacquire(decoder);
            return false;
        } else {
            return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
        }
    }
    p->active = true;
    if (is_sat) {
        p->saturated = true;
        p->last_sat_release = release;
    }
    return completed;
}

/* ---- The opening --------------------------------------------------------- */

/* The reading's excess over the background, less what its own poll timing can
 * produce: the crossing sits anywhere in the poll gap, and every cycle of
 * misplacement trades background charge (and pull-down charge, if the pad was
 * pulled when it crossed) against duration. Half the gap either way. */
static bool INFRARED_FAST_CODE
decide(InfraredDecoder *decoder, const IrReading *r, int32_t background, InfraredDecodedByte *byte)
{
    decoder->r_bg = background;
    decoder->win.bg_valid = true;
    decoder->win.processed_cycle = r->crossing;
    int32_t slope = background > 0 ? background : 0;
    if (!r->crossed_floating) slope += decoder->r_pd;
    int32_t half = ir_mul_shr8(slope, r->gap) >> 1;
    int32_t excess = r->q - ir_mul_shr8(background, r->d) - half;
    if (__builtin_expect(!decoder->background_ready, 0)) {
        /* Startup: learn the noise, frame nothing. */
        int32_t floor = decoder->q_v_allow;
        observe_noise(decoder, r, excess, excess > floor + (floor >> 1));
        if (!decoder->measuring && ++decoder->noise_count >= UNCALIBRATED_SAMPLES) {
            decoder->background_ready = true;
        }
        return false;
    }
#ifdef IR_DECODER_TRACE
    IR_DECODER_TRACE(decoder, r, background, excess);
#endif
    return classify(decoder, r, excess, byte);
}

static inline bool can_erode(const IrWindow *w)
{
    if (w->eroded + 1u >= w->pushed) return false;
    const IrReading *first = &w->ring[w->eroded & RING_MASK];
    const IrReading *last = &w->ring[(w->pushed - 1u) & RING_MASK];
    return (int32_t)(last->release - first->crossing) >= OPENING_SPAN ||
           w->pushed - w->eroded >= RING_LIMIT;
}

/* Erode the oldest undecided reading over the window that just closed, dilate,
 * and decide it. */
static bool INFRARED_FAST_CODE erode_one(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    IrWindow *w = &decoder->win;
    uint32_t i = w->eroded;
    IrReading *ri = slot(w, i);
    int32_t erosion = slot(w, w->min_q[w->min_head & RING_MASK])->r;
    ri->erosion = erosion;
    ri->window_end = w->pushed - 1u;
    while (w->max_tail != w->max_head &&
           slot(w, w->max_q[(w->max_tail - 1u) & RING_MASK])->erosion <= erosion) {
        w->max_tail--;
    }
    w->max_q[w->max_tail++ & RING_MASK] = i;
    while (slot(w, w->max_q[w->max_head & RING_MASK])->window_end < i) w->max_head++;
    int32_t background = slot(w, w->max_q[w->max_head & RING_MASK])->erosion;
    if (w->carry) {
        if ((int32_t)(ri->release - w->first_release) < OPENING_SPAN) {
            if (decoder->r_bg > background) background = decoder->r_bg;
        } else {
            w->carry = false;
        }
    }
    w->eroded = i + 1u;
    if (w->min_q[w->min_head & RING_MASK] == i) w->min_head++;
    return decide(decoder, ri, background, byte);
}

static void INFRARED_FAST_CODE push(InfraredDecoder *decoder, const InfraredObservation *obs)
{
    IrWindow *w = &decoder->win;
    IrObsMetrics m = ir_obs_to_charge_rate(decoder, obs);
    uint32_t n = w->pushed;
    IrReading *r = slot(w, n);
    r->release = obs->end_cycle - obs->duration;
    r->crossing = obs->end_cycle;
    if (n == 0u) w->first_release = r->release;
    r->d = m.d;
    r->q = m.q;
    /* A clean poll bounds the rate tightly: take its upper bound, so poll timing
     * can only raise the background. A stalled poll (the sampler was held off
     * for most of a gap) bounds it too loosely to say whether the level moved:
     * it holds the background unless its interval excludes it. */
    uint32_t min_g = decoder->min_gap >= 2u ? decoder->min_gap : 3u;
    int32_t bg = decoder->r_bg;
    if ((uint32_t)m.gap > min_g + 2u && w->bg_valid &&
        ir_mul_shr8(bg, m.d_lo) <= m.q_hi && ir_mul_shr8(bg, m.d_hi) >= m.q_lo) {
        r->r = bg;
    } else {
        r->r = ir_div_shl8(m.q_hi, m.d_lo);
    }
    r->gap = (uint8_t)m.gap;
    r->crossed_floating = m.crossed_floating;
    while (w->min_tail != w->min_head &&
           slot(w, w->min_q[(w->min_tail - 1u) & RING_MASK])->r >= r->r) {
        w->min_tail--;
    }
    w->min_q[w->min_tail++ & RING_MASK] = n;
    w->pushed = n + 1u;
}

/* ---- Entry points ---------------------------------------------------------- */

void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count)
{
    if (!observations || count < 16u) return;
    ir_calibrate_r_pd(decoder, observations, count);
    uint8_t min_g = 255u;
    for (unsigned i = 0; i < count; ++i) {
        if (!observations[i].flags && observations[i].sample_gap_cycles >= 2u &&
            observations[i].sample_gap_cycles < min_g) {
            min_g = observations[i].sample_gap_cycles;
        }
    }
    if (min_g < 255u) decoder->min_gap = min_g;

    decoder->background_ready = false;
    decoder->measuring = true;
    decoder->noise_q999 = 0;
    set_floor(decoder);
    decoder->lit_seen = false;
    reset_window(decoder);
    InfraredDecodedByte ignored;
    for (unsigned i = 0; i < count; ++i) {
        const InfraredObservation *o = &observations[i];
        if (o->flags || o->duration == 0u || o->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
            reset_window(decoder);
            continue;
        }
        push(decoder, o);
        while (can_erode(&decoder->win)) erode_one(decoder, &ignored);
    }
    decoder->background_ready = true;
    decoder->measuring = false;
    reset_window(decoder);
}

bool INFRARED_FAST_CODE infrared_decoder_consume(InfraredDecoder *decoder,
                                                 const InfraredObservation *observations,
                                                 unsigned count, unsigned *consumed,
                                                 InfraredDecodedByte *byte)
{
    IrWindow *w = &decoder->win;
    unsigned index = 0;
    w->last_batch_fast_floating = false;
    for (;;) {
        while (can_erode(w)) {
            if (erode_one(decoder, byte)) {
                w->ready_count = can_erode(w) ? 1u : 0u;
                *consumed = index;
                return true;
            }
        }
        if (index >= count) break;
        const InfraredObservation *obs = &observations[index++];
        uint8_t flags = obs->flags;
        if (__builtin_expect(flags != 0u, 0)) {
            if (flags & INFRARED_ERROR_ACQUISITION_GAP) {
                *consumed = index;
                reset_window(decoder);
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
            }
            if (flags & INFRARED_ERROR_OVERRUN) {
                *consumed = index;
                reset_window(decoder);
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_OVERRUN, byte);
            }
            if (flags & INFRARED_OBSERVATION_RECONFIGURE) {
                /* Stop at the boundary so the caller can call set_window() before
                 * any reading from the new window is converted. */
                if (index > 1u) {
                    *consumed = index - 1u;
                    w->ready_count = 0;
                    return false;
                }
                decoder->floating_minimum = 0;
            }
            /* The readings before a rearm or a window change describe another
             * capture: start the opening afresh. */
            reset_window(decoder);
            if (flags & INFRARED_OBSERVATION_REARM) reset_for_reacquire(decoder);
        }
        uint16_t dur = obs->duration;
        if (__builtin_expect((uint32_t)(dur - 1u) >= INFRARED_MAX_OBSERVATION_CYCLES, 0)) {
            *consumed = index;
            reset_window(decoder);
            return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
        }
        uint16_t flt = obs->floating_cycles;
        if (__builtin_expect(flt > 0u && (!decoder->floating_minimum || flt < decoder->floating_minimum), 0)) {
            decoder->floating_minimum = flt;
        }
        uint8_t gap = obs->sample_gap_cycles;
        if (__builtin_expect(gap >= 2u && (!decoder->min_gap || gap < decoder->min_gap), 0)) {
            decoder->min_gap = gap;
        }
        push(decoder, obs);
    }
    w->ready_count = 0;
    *consumed = index;
    return false;
}
