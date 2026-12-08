#include "infrared_decoder.h"
#include "ir_framer.h"
#include "ir_physics.h"
#include "infrared.h"

/* IR_DECODER_REFERENCE builds the decoder with every optimization below off.
 * e2e/ir_equivalence.py checks that both builds decide identically. */
#ifndef IR_DECODER_REFERENCE
#define IR_DECODER_REFERENCE 0
#endif

#include <string.h>

enum {
    ACQUIRE_MIN_SAMPLES = 4,
    ACQUIRE_MIN_CYCLES = 1200,
    FAST_NOISE_WINDOWS = 2,
    LIVE_NOISE_WINDOWS = 16,
    LIVE_NOISE_MIN_CYCLES = 1440000, /* >= 6.0 ms spans >= 1 full 100/120 Hz half-cycle & 200+ Hz PWM */
    LOOKAHEAD_MASK = INFRARED_LOOKAHEAD_OBSERVATIONS - 1u,
    PAIR_PROMOTE_NUM = 5,
    PAIR_PROMOTE_DEN = 4
};

static void INFRARED_FAST_CODE reset_for_reacquire(InfraredDecoder *decoder);

static inline void INFRARED_FAST_CODE
recompute_ready_excess(InfraredDecoder *decoder)
{
    IrWindow *w = &decoder->win;
    int32_t bg = decoder->r_bg;
    for (unsigned k = 0; k < w->ready_count; ++k) {
        InfraredDelayedObservation *sl = &w->delayed[(w->delayed_head + k) & LOOKAHEAD_MASK];
        sl->preceding_r_bg = bg;
        sl->q_excess = sl->q_lo - ir_mul_shr8(bg, ir_delayed_d_hi(sl));
    }
}

static inline void INFRARED_FAST_CODE
record_quiet_bound(InfraredDecoder *decoder, uint32_t release, uint32_t crossing, uint16_t dur)
{
    if (dur < INFRARED_MIN_PULSE_CYCLES) return;
    uint32_t qb = crossing - INFRARED_MIN_PULSE_CYCLES - INFRARED_INPUT_JITTER_CYCLES;
    uint32_t from_rel = release - INFRARED_RELEASE_LEAD_CYCLES;
    if (ir_later(from_rel, qb)) qb = from_rel;
    decoder->framer.quiet_bound = qb;
    decoder->framer.quiet_ready = true;
}

static inline int32_t
noise_ri_floor(const InfraredDecoder *decoder, bool is_flt, int32_t *q_poll_out)
{
    int32_t q_poll = ir_poll_box_charge(decoder, is_flt);
    int32_t r_cross = ir_crossing_rate(decoder, is_flt);
    uint32_t min_g = decoder->min_gap >= 2u ? decoder->min_gap : 3u;
    int32_t q_box = (int32_t)(((int64_t)r_cross * (int64_t)(min_g >> 1)) >> 8);
    *q_poll_out = q_poll;
    /* Independent polling-quantization box and physical comparator/rail ripple
     * (~18 mV) add on every crossing; optical PWM modulation must exceed their sum. */
    return (q_box > q_poll ? q_box : q_poll) * 2 + (IR_MIN_CHARGE_THRESHOLD / 2);
}

static inline bool INFRARED_FAST_CODE
try_emit_on_stop(InfraredDecoder *decoder, uint32_t release, uint32_t crossing,
                 bool crossed_floating, bool set_hold_start, InfraredDecodedByte *byte)
{
    IrFramer *f = &decoder->framer;
    if (!decoder->receiving_byte || (set_hold_start && f->zero_bits == 1u)) return false;
    uint32_t stop_end = f->start_latest + 9u * IR_MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES;
    if (!ir_later(release, stop_end)) return false;
    if (set_hold_start) decoder->pulse.hold_start = crossing;
    return ir_framer_emit(decoder, ir_framer_select_best(decoder), crossing, crossed_floating, byte);
}

static void INFRARED_FAST_CODE reset_pulse_state(InfraredDecoder *decoder)
{
    decoder->pulse = (InfraredPulse){0};
}

static void INFRARED_FAST_CODE reset_quiet_window(InfraredDecoder *decoder)
{
    decoder->win.qw_samples = 0;
    decoder->win.qw_valid = true;
    decoder->win.qw_qd_has = false;
    decoder->win.qw_max_q = 0;
    decoder->win.qw_max_qd = INT32_MIN;
    decoder->win.qw_min_qd = INT32_MAX;
    decoder->win.qw_min2_qd = INT32_MAX;
    decoder->win.qw_max_ri = INT32_MIN;
    decoder->win.qw_min_ri = INT32_MAX;
    decoder->win.qw_prev_r = 0;
    decoder->win.qw_prev_r_dark = 0;
    decoder->win.qw_d_sum = 0;
}

static void INFRARED_FAST_CODE reset_current_block_stats(InfraredDecoder *decoder)
{
    IrWindow *w = &decoder->win;
    w->cur_min_lo = INT32_MAX;
    w->cur_min_dark = INT32_MAX;
    w->cur_min2_dark = INT32_MAX;
    w->cur_min_clean = INT32_MAX;
    w->cur_max_lo = INT32_MIN;
    w->cur_max_d = 0;
    w->cur_max_p = 0;
    w->cur_min_d_hi = UINT16_MAX;
    w->cur_max_d_floating = false;
    w->cur_has_sat = false;
    w->cur_lazy_lut = false;
}

static void INFRARED_FAST_CODE reset_queues(InfraredDecoder *decoder)
{
    ir_framer_reset(decoder);
    reset_pulse_state(decoder);
    IrWindow *w = &decoder->win;
    w->delayed_head = 0;
    w->ready_count = 0;
    w->prior_count = 0;
    w->current_count = 0;
    w->prior_min_d_hi = UINT16_MAX;
    w->prior_lazy_lut = false;
    w->qw_cooldown = false;
    reset_current_block_stats(decoder);
    reset_quiet_window(decoder);
}

static void INFRARED_FAST_CODE reset_for_reacquire(InfraredDecoder *decoder)
{
    reset_queues(decoder);
    decoder->background_ready = false;
    decoder->framer.framing_errors = 0;
    decoder->win.sample_count = 0;
    decoder->win.acquire_dips = 0;
    decoder->win.live_windows = 0;
    decoder->win.live_cycles = 0;
    decoder->win.live_d_sum = 0;
    decoder->win.rearm_quiet_windows = 0;
    decoder->framer.pkt_rate_bias = 0;
    decoder->q_v_rearm = 0;
}

void infrared_decoder_init(InfraredDecoder *decoder)
{
    memset(decoder, 0, sizeof(*decoder));
    reset_quiet_window(decoder);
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
        reset_for_reacquire(decoder);
    }
}

void infrared_decoder_rearm(InfraredDecoder *decoder)
{
    reset_queues(decoder);
    decoder->framer.framing_errors = 0;
    decoder->framer.pkt_rate_bias = 0;
    decoder->q_v_rearm = 0;
    decoder->win.rearm_quiet_windows = 0;
    decoder->win.fast_noise_pending = true;
    decoder->pulse.state = IR_RX_HOLD;
    decoder->pulse.hold_rearm = true;
    decoder->pulse.prev_r = INT32_MAX;
}

static bool INFRARED_FAST_CODE __attribute__((noinline))
reject(InfraredDecoder *decoder, uint32_t cycle, uint8_t error, InfraredDecodedByte *byte)
{
    bool unsat_framing = error == INFRARED_ERROR_FRAMING && decoder->receiving_byte &&
                         !decoder->framer.byte_saturated;
    if (unsat_framing && decoder->framer.zero_bits == 1u) {
        int32_t bump = IR_Q_SCALE / 128;
        if (decoder->q_v_allow < IR_Q_SCALE - bump) decoder->q_v_allow += bump;
    }
    if (error == INFRARED_ERROR_FRAMING && decoder->framer.consecutive_lit < 4u &&
        ++decoder->framer.framing_errors < 2u) {
        decoder->framer.pkt_rate_bias = 0;
        ir_framer_reset(decoder);
        reset_pulse_state(decoder);
    } else {
        decoder->framer.pkt_rate_bias = 0;
        /* Consecutive unsaturated framing rejects with modest peak indicate the
         * channel noise floor jumped above q_v_allow (e.g. quiet cal -> bursty bus):
         * lift q_v_allow to clear the noise floor so live tracking can resume. */
        if (unsat_framing && decoder->framer.byte_peak_q < IR_Q_SCALE / 4) {
            int32_t target = decoder->framer.byte_peak_q;
            if (target > decoder->q_v_allow) decoder->q_v_allow = target;
            decoder->win.fast_noise_pending = true;
        }
        reset_for_reacquire(decoder);
    }
    byte->completed_cycle = cycle;
    byte->value = 0;
    byte->errors = error;
    return true;
}

/* =========================================================================
 * Empirical Local-Contrast Calibration (same trough operator as runtime!)
 * ========================================================================= */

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
    uint8_t clean_gap_max = decoder->min_gap ? (uint8_t)(decoder->min_gap + 2u) : 5u;

    /* Run the 1-bit (2083-cycle) trough-anchored local contrast operator for
     * voltage noise (q_v_allow) while scanning each full contiguous 1/128 slice
     * with consecutive-pair extrema (same operator as track_quiet_noise) so
     * kHz-range stepped PWM edges are detected at OPEN without skipping slices. */
    int32_t chunk_q[128], chunk_ri[128], chunk_base[128], chunk_peak[128];
    uint8_t chunk_narrow_burst[128];
    unsigned nc = 0u;
    uint32_t d_sum = 0u, d_cnt = 0u;
    unsigned next_sample_pos = 0u;

    unsigned pos = 0u;
    while (pos < count && nc < 128u) {
        if (pos < next_sample_pos) {
            pos = next_sample_pos;
        }
        unsigned slice_end = ((nc + 1u) * count) / 128u;
        if (slice_end <= pos) slice_end = pos + 1u;
        if (slice_end > count) slice_end = count;
        if (slice_end - pos > 48u) slice_end = pos + 48u;

        uint32_t c_start = observations[pos].end_cycle - observations[pos].duration;
        unsigned end = pos;
        bool ok = true;
        int32_t min1 = INT32_MAX, min2 = INT32_MAX;
        int32_t min_lo = INT32_MAX;
        int32_t c_d_sum = 0;
        while (end < count && end - pos < 48u) {
            const InfraredObservation *o = &observations[end];
            if (o->flags || o->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                ok = false;
                end++;
                break;
            }
            uint32_t rel = o->end_cycle - o->duration;
            if (end > pos && (uint32_t)(rel - c_start) >= IR_LOOKAHEAD_BLOCK_CYCLES) {
                break;
            }
            IrObsMetrics m = ir_obs_to_charge_rate(decoder, o);
            if (m.r_lo < min_lo) min_lo = m.r_lo;
            if (o->sample_gap_cycles <= clean_gap_max || m.deadzone) {
                if (m.r_dark < min1) { min2 = min1; min1 = m.r_dark; }
                else if (m.r_dark < min2) { min2 = m.r_dark; }
            }
            c_d_sum += m.d_hi;
            end++;
        }
        unsigned n = end - pos;
        if (!ok || n < 2u) {
            pos = end;
            continue;
        }
        int32_t base = (n >= 6u && min2 < INT32_MAX) ? min2
            : (min1 < INT32_MAX ? min1 : min_lo);
        d_sum += (uint32_t)c_d_sum;
        d_cnt += n;

        int32_t max_q = 0, max_ri = 0;
        bool has_prev = false;
        int32_t prev_r = 0;
        if (pos > 0u && !observations[pos - 1u].flags &&
            observations[pos - 1u].duration <= INFRARED_MAX_OBSERVATION_CYCLES) {
            IrObsMetrics pm = ir_obs_to_charge_rate(decoder, &observations[pos - 1u]);
            prev_r = pm.r_lo - base;
            has_prev = true;
        }
        for (unsigned k = pos; k < end; ++k) {
            IrObsMetrics m = ir_obs_to_charge_rate(decoder, &observations[k]);
            int32_t qx = m.q_lo - ir_mul_shr8(base, m.d_hi);
            int32_t rx = m.r_lo - base;
            if (qx > max_q) max_q = qx;
            if (has_prev) {
                int32_t pair_r = rx < prev_r ? rx : prev_r;
                if (pair_r > max_ri) max_ri = pair_r;
            }
            prev_r = rx;
            has_prev = true;
        }
        if (has_prev && end < count && !observations[end].flags &&
            observations[end].duration <= INFRARED_MAX_OBSERVATION_CYCLES) {
            IrObsMetrics nm = ir_obs_to_charge_rate(decoder, &observations[end]);
            int32_t next_r = nm.r_lo - base;
            int32_t pair_r = next_r < prev_r ? next_r : prev_r;
            if (pair_r > max_ri) max_ri = pair_r;
        }
        /* Scan all 1-bit (<= 2083-cycle) sub-blocks across the full 1/128 slice
         * with 2-sample boundary overlap using consecutive-pair extrema: catches
         * stepped kHz-range PWM edges anywhere in the slice while staying ~0 on
         * smooth 100/120 Hz flicker (<= 0.1 uA per bit) and single-sample spikes. */
        int32_t slice_max_hi = INT32_MIN;
        if (slice_end > pos + 1u) {
            unsigned sub = pos;
            while (sub < slice_end) {
                unsigned k0 = (sub > pos + 1u) ? (sub - 2u) : pos;
                uint32_t sub_start = observations[sub].end_cycle - observations[sub].duration;
                unsigned sub_end = sub;
                while (sub_end < slice_end && sub_end - sub < 32u) {
                    const InfraredObservation *so = &observations[sub_end];
                    if (so->flags || so->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                        sub_end++;
                        break;
                    }
                    uint32_t rel = so->end_cycle - so->duration;
                    if (sub_end > sub && (uint32_t)(rel - sub_start) >= IR_LOOKAHEAD_BLOCK_CYCLES) {
                        break;
                    }
                    sub_end++;
                }
                int32_t sub_hi = INT32_MIN, sub_lo = INT32_MAX;
                bool sp_has = false;
                int32_t sp_prev_lo = 0, sp_prev_dark = 0;
                for (unsigned k = k0; k < sub_end; ++k) {
                    const InfraredObservation *so = &observations[k];
                    if (so->flags || so->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                        sp_has = false;
                        continue;
                    }
                    IrObsMetrics sm = ir_obs_to_charge_rate(decoder, so);
                    if (sp_has) {
                        int32_t pr_hi = sm.r_lo < sp_prev_lo ? sm.r_lo : sp_prev_lo;
                        int32_t pr_lo = sm.r_dark > sp_prev_dark ? sm.r_dark : sp_prev_dark;
                        if (pr_hi > sub_hi) sub_hi = pr_hi;
                        if (pr_lo < sub_lo) sub_lo = pr_lo;
                    }
                    sp_prev_lo = sm.r_lo;
                    sp_prev_dark = sm.r_dark;
                    sp_has = true;
                }
                if (sub_hi > slice_max_hi) slice_max_hi = sub_hi;
                if (sub_hi > INT32_MIN && sub_lo < INT32_MAX && sub_hi > sub_lo) {
                    int32_t sub_ri = sub_hi - sub_lo;
                    if (sub_ri > max_ri) max_ri = sub_ri;
                }
                if (sub_end <= sub) break;
                sub = sub_end;
            }
        }
        int32_t peak = (slice_max_hi > INT32_MIN) ? slice_max_hi : (base + max_ri);
        int32_t d_slice = c_d_sum / (int32_t)n;
        if (d_slice < 8) d_slice = 8;
        int32_t peak_r = peak > base ? (peak - base) : 0;
        int32_t slice_q = ir_mul_shr8(peak_r, d_slice);
        int32_t burst_q = max_q > slice_q ? max_q : slice_q;
        /* Measure contiguous half-peak pulse body across the FULL slice [pos..slice_end]
         * (including boundary extensions) so saturated or split IrDA startup pings
         * (body <= 2 samples or <= 1250 cyc) strip cleanly while sustained PWM plateaus,
         * Face ID floods, and 38 kHz remote pulses (> 1250 cyc) are never stripped. */
        bool narrow = false;
        if (burst_q >= IR_MIN_CHARGE_THRESHOLD / 2) {
            int32_t body_r = peak_r >> 1;
            int32_t min_body_r = ir_div_shl8(IR_MIN_CHARGE_THRESHOLD / 2, d_slice);
            if (body_r < min_body_r) body_r = min_body_r;
            unsigned body_run = 0u, max_body_run = 0u, start_body_run = 0u;
            uint32_t body_cyc = 0u, max_body_cyc = 0u, start_body_cyc = 0u;
            bool starts_body = false, ends_body = false, wide_body = false;
            unsigned scan_end = slice_end > end ? slice_end : end;
            for (unsigned k = pos; k < scan_end; ++k) {
                const InfraredObservation *so = &observations[k];
                if (so->flags || so->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
                    body_run = 0u;
                    body_cyc = 0u;
                    continue;
                }
                IrObsMetrics sm = ir_obs_to_charge_rate(decoder, so);
                if (sm.r_lo - base >= body_r) {
                    if (k == pos) starts_body = true;
                    body_run++;
                    body_cyc += (uint32_t)sm.d_hi;
                    if (starts_body && body_run == (k - pos + 1u)) {
                        start_body_run = body_run;
                        start_body_cyc = body_cyc;
                    }
                    if (k + 1u == scan_end) ends_body = true;
                    if (body_run > max_body_run) max_body_run = body_run;
                    if (body_cyc > max_body_cyc) max_body_cyc = body_cyc;
                } else {
                    body_run = 0u;
                    body_cyc = 0u;
                }
            }
            if (starts_body) {
                unsigned r = start_body_run;
                uint32_t c = start_body_cyc;
                for (unsigned j = pos; j > 0u && c <= IR_MAX_FLAT_PULSE_CYCLES; --j) {
                    const InfraredObservation *bo = &observations[j - 1u];
                    if (bo->flags || bo->duration > INFRARED_MAX_OBSERVATION_CYCLES) { wide_body = true; break; }
                    IrObsMetrics bm = ir_obs_to_charge_rate(decoder, bo);
                    if (bm.r_lo - base < body_r) break;
                    r++;
                    c += (uint32_t)bm.d_hi;
                }
                if (r > max_body_run) max_body_run = r;
                if (c > max_body_cyc) max_body_cyc = c;
            }
            if (ends_body) {
                unsigned r = body_run;
                uint32_t c = body_cyc;
                for (unsigned j = scan_end; j < count && c <= IR_MAX_FLAT_PULSE_CYCLES; ++j) {
                    const InfraredObservation *ao = &observations[j];
                    if (ao->flags || ao->duration > INFRARED_MAX_OBSERVATION_CYCLES) { wide_body = true; break; }
                    IrObsMetrics am = ir_obs_to_charge_rate(decoder, ao);
                    if (am.r_lo - base < body_r) break;
                    r++;
                    c += (uint32_t)am.d_hi;
                }
                if (r > max_body_run) max_body_run = r;
                if (c > max_body_cyc) max_body_cyc = c;
            }
            narrow = !wide_body && (max_body_run <= 2u || max_body_cyc <= IR_MAX_FLAT_PULSE_CYCLES);
        }
        chunk_q[nc] = max_q;
        chunk_ri[nc] = max_ri;
        chunk_base[nc] = base;
        chunk_peak[nc] = peak;
        chunk_narrow_burst[nc] = narrow ? 1u : 0u;
        nc++;
        next_sample_pos = (nc * count) / 128u;
        pos = end;
    }
    if (!nc || !d_cnt) return;

    int32_t d_avg = (int32_t)(d_sum / d_cnt);
    if (d_avg < 8) d_avg = 8;

    decoder->cal_d_ref = (uint16_t)d_avg;
    ir_set_noise_d_ref(decoder, (uint16_t)d_avg);
    decoder->win.quiet_d_est = (uint16_t)d_avg;
    decoder->cal_floating = !decoder->direct_pulled && decoder->floating_minimum == 0u;

    int32_t tmp[128];
    for (unsigned i = 0; i < nc; ++i) tmp[i] = chunk_base[i];
    ir_sort_i32(tmp, nc);
    decoder->r_bg = tmp[nc / 2u];
    int32_t q_poll = 0;
    int32_t q_ri_floor = noise_ri_floor(decoder, decoder->cal_floating, &q_poll);

    /* Strip only sparse localized IrDA startup probes (< 25% of chunks):
     * - single-sample q_v spikes stay unstripped below Q_SCALE/12 so PFM noise is measured;
     * - consecutive-pair optical pulses (chunk_ri) strip above q_ri_floor (exact match
     *   to the PWM trigger threshold, leaving zero blind gap) so split startup pings
     *   never masquerade as continuous room PWM. */
    for (unsigned i = 0; i < nc; ++i) tmp[i] = chunk_q[i];
    ir_sort_i32(tmp, nc);
    int32_t q_med = tmp[nc / 2u];
    int32_t burst_floor = q_med * 4 + IR_Q_SCALE / 12;
    int32_t ri_burst_floor = q_ri_floor;
    unsigned n_burst = 0u;
    for (unsigned i = 0; i < nc; ++i) {
        if (chunk_narrow_burst[i] &&
            (chunk_q[i] > burst_floor || ir_mul_shr8(chunk_ri[i], d_avg) > ri_burst_floor)) {
            n_burst++;
        }
    }
    if (n_burst > 0u && n_burst * 4u < nc) {
        unsigned kept = 0u;
        for (unsigned i = 0; i < nc; ++i) {
            if (!(chunk_narrow_burst[i] &&
                  (chunk_q[i] > burst_floor || ir_mul_shr8(chunk_ri[i], d_avg) > ri_burst_floor))) {
                chunk_q[kept] = chunk_q[i];
                chunk_ri[kept] = chunk_ri[i];
                chunk_base[kept] = chunk_base[i];
                chunk_peak[kept] = chunk_peak[i];
                kept++;
            }
        }
        if (kept >= 4u) nc = kept;
    }

    ir_sort_i32(chunk_ri, nc);
    ir_sort_i32(chunk_base, nc);
    ir_sort_i32(chunk_peak, nc);

    decoder->r_bg = chunk_base[nc / 2u];
    q_ri_floor = noise_ri_floor(decoder, decoder->cal_floating, &q_poll);

    unsigned idx95 = nc > 3u ? (nc * 95u) / 100u : nc - 1u;
    if (idx95 >= nc) idx95 = nc - 1u;
    unsigned lo_i = nc > 4u ? (nc / 20u) : 0u;

    for (unsigned i = 0; i < nc; ++i) tmp[i] = chunk_q[i];
    ir_sort_i32(tmp, nc);

    int32_t ri_95 = chunk_ri[idx95];
    int32_t r_i = 0;
    int32_t q_v;
    if (ir_mul_shr8(ri_95, d_avg) > q_ri_floor) {
        int32_t full_ri = ir_div_shl8(tmp[idx95] > q_poll ? (tmp[idx95] - q_poll) : 0, d_avg);
        int32_t span_ri = chunk_peak[idx95] - chunk_base[lo_i];
        r_i = ri_95;
        if (full_ri > r_i) r_i = full_ri;
        if (span_ri > r_i) r_i = span_ri;
        int32_t q_ri = ir_mul_shr8(r_i, d_avg);
        if (tmp[nc / 2u] > q_poll * 2) {
            int32_t q_spread = tmp[idx95] - tmp[nc / 2u];
            q_v = q_spread > q_poll ? (q_spread - q_poll) : 0;
        } else {
            q_v = tmp[idx95] > q_ri + q_poll ? (tmp[idx95] - q_ri - q_poll) : 0;
        }
        decoder->r_bg = (chunk_base[lo_i] + chunk_peak[idx95]) / 2;
    } else {
        q_v = tmp[idx95] > q_poll ? (tmp[idx95] - q_poll) : 0;
    }

    decoder->q_v_allow = q_v;
    decoder->q_v_rearm = 0;
    decoder->r_i_allow = r_i;
    decoder->r_i_guard = 0;
    if (nc < 4u) {
        /* Short startup tail (< 4 quiet blocks): trigger immediate fast live-noise
         * update once traffic-free observations arrive. */
        decoder->win.fast_noise_pending = true;
    }
}

/* =========================================================================
 * Lightweight Live Quiet-Noise Tracking (pure intra-window, trough/HF-midpoint)
 * ========================================================================= */

static void INFRARED_FAST_CODE commit_live_noise(InfraredDecoder *decoder)
{
    IrWindow *w = &decoder->win;
    unsigned nw = w->live_windows;
    if (!nw) return;

    int32_t qv[INFRARED_NOISE_HIST_CAP], ri[INFRARED_NOISE_HIST_CAP];
    for (unsigned i = 0; i < nw; ++i) {
        qv[i] = w->live_q[i];
        ri[i] = w->live_ri[i];
    }
    ir_sort_i32(qv, nw);
    ir_sort_i32(ri, nw);
    /* Drop the single largest window (nw - 2) so any lone outlier window never
     * inflates noise estimates, even at FAST_NOISE_WINDOWS == 2. */
    unsigned idx = nw >= 2u ? (nw - 2u) : 0u;

    int32_t d_avg = (int32_t)(w->live_d_sum / nw);
    if (d_avg < 8) d_avg = 8;
    bool is_flt = !decoder->direct_pulled && decoder->floating_minimum == 0u;
    int32_t q_poll = 0;
    int32_t q_ri_floor = noise_ri_floor(decoder, is_flt, &q_poll);

    int32_t r_i = (ir_mul_shr8(ri[idx], d_avg) > q_ri_floor) ? ri[idx] : 0;
    int32_t q_i_half = ir_mul_shr8(r_i >> 1, d_avg);
    int32_t q_v = qv[idx] > q_i_half + q_poll ? (qv[idx] - q_i_half - q_poll) : 0;
    unsigned hi_idx = nw - 1u;
    int32_t q_v_hi = qv[hi_idx] > q_i_half + q_poll ? (qv[hi_idx] - q_i_half - q_poll) : 0;

    if (w->fast_noise_pending) {
        /* Post-rearm fast adaptation tracks transient post-TX rail noise in
         * q_v_rearm rather than polluting persistent q_v_allow; steady-state
         * 6 ms commits promote sustained noise into q_v_allow and clear q_v_rearm. */
        if (q_v > decoder->q_v_rearm) decoder->q_v_rearm = q_v;
        if (r_i > decoder->r_i_allow) decoder->r_i_allow = r_i;
        decoder->r_i_guard = 0;
        ir_set_noise_d_ref(decoder, (uint16_t)d_avg);
        w->fast_noise_pending = false;
        return;
    }

    /* Require >= 2 windows (q_v at nw-2) to raise persistent q_v_allow so a lone
     * blip never inflates it, and decay gently (7/8) toward the 6 ms max (q_v_hi)
     * so real persistent bursts (e.g. timed-bus-load) retain cover.
     * Within 8 ms of rearm(), upward jumps belong to transient post-TX PFM
     * (q_v_rearm) rather than polluting persistent q_v_allow. */
    bool post_tx_transient = w->rearm_quiet_windows > 0u &&
                             (uint32_t)(w->qw_last_cycle - w->rearm_cycle) < 1920000u;
    if (q_v >= decoder->q_v_allow) {
        if (post_tx_transient) {
            if (q_v > decoder->q_v_rearm) decoder->q_v_rearm = q_v;
        } else {
            decoder->q_v_allow = q_v;
        }
    } else if (q_v_hi < decoder->q_v_allow) {
        decoder->q_v_allow = (decoder->q_v_allow * 7 + q_v_hi) / 8;
    }
    if (!post_tx_transient) {
        decoder->q_v_rearm = 0;
    }
    int32_t next_ri = r_i >= decoder->r_i_allow ? r_i : (decoder->r_i_allow * 3 + r_i) / 4;
    if (r_i == 0 && ir_mul_shr8(next_ri, d_avg) <= (q_ri_floor >> 2)) next_ri = 0;
    decoder->r_i_allow = next_ri;
    decoder->r_i_guard = 0;
    ir_set_noise_d_ref(decoder, (uint16_t)d_avg);
    w->live_windows = 0;
    w->live_cycles = 0;
    w->live_d_sum = 0;
    if (d_avg < 520 && decoder->r_i_allow == 0 && w->qw_last_cycle) {
        w->qw_next_cycle = w->qw_last_cycle + 192000u;
        w->qw_cooldown = true;
    }
}

static void __attribute__((noinline)) INFRARED_FAST_CODE
track_quiet_noise(InfraredDecoder *decoder, const InfraredDelayedObservation *item, uint32_t release)
{
    IrWindow *w = &decoder->win;
    if (__builtin_expect(w->rearm_noise_holdoff, 0)) {
        if (ir_earlier(release, w->rearm_noise_until)) {
            reset_quiet_window(decoder);
            return;
        }
        w->rearm_noise_holdoff = false;
    }
    if (w->qw_cooldown) {
        if (!w->fast_noise_pending && ir_earlier(release, w->qw_next_cycle)) return;
        w->qw_cooldown = false;
    }
    if (w->qw_samples > 0u && (uint32_t)(release - w->qw_last_cycle) > 4000u) {
        reset_quiet_window(decoder);
    }
    w->qw_last_cycle = item->end_cycle;

    if (item->flags || item->duration > INFRARED_MAX_OBSERVATION_CYCLES) {
        w->qw_valid = false;
    } else if (w->qw_valid) {
        int32_t d = ir_delayed_d_hi(item);
        int32_t bg = decoder->r_bg;
        int32_t qx = item->preceding_r_bg == bg
            ? item->q_excess : (item->q_lo - ir_mul_shr8(bg, d));
        int32_t rx = item->r_lo - bg;
        int32_t rx_dark = item->r_dark - bg;
        if (qx > w->qw_max_q) w->qw_max_q = qx;
        /* Stall-free noise span anchored to one fixed reference rate per
         * 32-sample window so mid-window r_bg steps cannot double-count a
         * single poll-step difference into +2*delta phantom voltage noise. */
        if (item->r_hi > item->r_dark) {
            if (!w->qw_qd_has) {
                w->qw_base_r = bg;
                int32_t qd = ir_mul_shr8(item->r_dark - w->qw_base_r, d);
                w->qw_max_qd = qd;
                w->qw_min_qd = qd;
                w->qw_min2_qd = INT32_MAX;
                w->qw_qd_has = true;
            } else {
                int32_t qd = ir_mul_shr8(item->r_dark - w->qw_base_r, d);
                if (qd > w->qw_max_qd) w->qw_max_qd = qd;
                if (qd < w->qw_min_qd) { w->qw_min2_qd = w->qw_min_qd; w->qw_min_qd = qd; }
                else if (qd < w->qw_min2_qd) { w->qw_min2_qd = qd; }
            }
        }
        if (w->qw_samples > 0u) {
            int32_t pr_hi = rx < w->qw_prev_r ? rx : w->qw_prev_r;
            if (pr_hi > w->qw_max_ri) w->qw_max_ri = pr_hi;
            int32_t pr_lo = rx_dark > w->qw_prev_r_dark ? rx_dark : w->qw_prev_r_dark;
            if (pr_lo < w->qw_min_ri) w->qw_min_ri = pr_lo;
        }
        w->qw_prev_r = rx;
        w->qw_prev_r_dark = rx_dark;
        w->qw_d_sum += (uint32_t)d;
    }
    if (++w->qw_samples < 32u) return;

    if (w->qw_valid) {
        int32_t d_avg = (int32_t)(w->qw_d_sum >> 5);
        if (d_avg < 8) d_avg = 8;
        uint32_t win_cyc = (uint32_t)(d_avg + 80) * 32u;
        int32_t win_ri = (w->qw_max_ri > INT32_MIN && w->qw_min_ri < INT32_MAX &&
                          w->qw_max_ri > w->qw_min_ri)
            ? (w->qw_max_ri - w->qw_min_ri) : 0;
        bool is_flt = !decoder->direct_pulled && decoder->floating_minimum == 0u;
        uint32_t min_g = decoder->min_gap >= 2u ? decoder->min_gap : 3u;
        int32_t rc = ir_crossing_rate(decoder, is_flt);
        int32_t q_win = w->qw_max_q;
        if (w->qw_qd_has && w->qw_max_qd > w->qw_min_qd) {
            if (decoder->r_i_allow > 0) {
                /* Under HF AC modulation (r_i_allow > 0), r_bg tracks the midpoint,
                 * so use the baseline-invariant symmetric half-span q_span. */
                int32_t q_span = (w->qw_max_qd - w->qw_min_qd) >> 1;
                if (min_g > 4u) {
                    int32_t extra = (int32_t)(((int64_t)rc * (int64_t)((min_g >> 1) - 2u)) >> 8);
                    q_span = q_span > extra ? (q_span - extra) : 0;
                }
                q_win = q_span;
            } else {
                /* Without HF PWM, measure peak excursion above the 2nd-lowest
                 * quiet sample (trough-referenced, anchored to fixed qw_base_r).
                 * Subtract half a cycle beyond q_poll on min_g <= 4 (covering
                 * clean gap <= min_g + 2) or the extra poll width on min_g > 4. */
                int32_t min_ref = w->qw_min2_qd < INT32_MAX ? w->qw_min2_qd : w->qw_min_qd;
                int32_t q_trough = w->qw_max_qd > min_ref ? (w->qw_max_qd - min_ref) : 0;
                int32_t extra = min_g > 4u
                    ? (int32_t)(((int64_t)rc * (int64_t)((min_g >> 1) - 2u)) >> 8)
                    : (rc >> 9);
                q_trough = q_trough > extra ? (q_trough - extra) : 0;
                if (q_trough > q_win) q_win = q_trough;
            }
        }
        int32_t q_poll = 0;
        int32_t q_ri_floor = noise_ri_floor(decoder, is_flt, &q_poll);
        int32_t q_eff = ir_effective_q_v(decoder);
        int32_t expected_q = q_poll + q_eff + (q_eff >> 1) +
                             ir_mul_shr8(decoder->r_i_allow >> 1, d_avg) + 512;
        if (decoder->noise_d_ref && d_avg * 2 > (int32_t)decoder->noise_d_ref * 3) {
            w->fast_noise_pending = true;
        }
        if (q_win > expected_q &&
            (!decoder->noise_d_ref || d_avg * 4 >= (int32_t)decoder->noise_d_ref * 3)) {
            w->fast_noise_pending = true;
        }
        w->live_cycles += win_cyc;
        if (w->live_windows < INFRARED_NOISE_HIST_CAP) {
            w->live_q[w->live_windows] = q_win;
            w->live_ri[w->live_windows] = win_ri;
            w->live_d_sum += (uint32_t)d_avg;
            w->live_windows++;
        } else {
            unsigned slot = (w->live_cycles / (win_cyc ? win_cyc : 1u)) & (INFRARED_NOISE_HIST_CAP - 1u);
            if (q_win > w->live_q[slot]) w->live_q[slot] = q_win;
            if (win_ri > w->live_ri[slot]) w->live_ri[slot] = win_ri;
        }
        if (w->rearm_quiet_windows == 0u) w->rearm_cycle = release;
        if (w->rearm_quiet_windows < 255u) w->rearm_quiet_windows++;
        if (w->fast_noise_pending && w->rearm_quiet_windows == 1u) {
            /* Guard the 2nd quiet window against immediate post-rearm voltage noise
             * jumps without double-counting HF AC/CFL modulation (r_i_allow / win_ri). */
            if (decoder->r_i_allow == 0 && ir_mul_shr8(win_ri, d_avg) <= q_ri_floor) {
                int32_t q_prov = q_win > q_poll ? (((q_win - q_poll) * 3) >> 2) : 0;
                if (q_prov > decoder->q_v_rearm) {
                    decoder->q_v_rearm = q_prov;
                }
            }
        } else if (w->fast_noise_pending && w->rearm_quiet_windows >= FAST_NOISE_WINDOWS &&
                   w->live_windows >= FAST_NOISE_WINDOWS) {
            commit_live_noise(decoder);
        } else if (w->live_windows >= LIVE_NOISE_WINDOWS && w->live_cycles >= LIVE_NOISE_MIN_CYCLES) {
            commit_live_noise(decoder);
        } else if (d_avg < 160 && decoder->r_i_allow == 0 && !w->fast_noise_pending &&
                   w->live_windows >= INFRARED_NOISE_HIST_CAP && w->qw_last_cycle) {
            /* Once 16 daylight windows are buffered, stride subsequent windows by
             * 400 us until LIVE_NOISE_MIN_CYCLES (6 ms) elapses instead of running
             * track_quiet_noise() on every 1 us daylight observation. A dark-room
             * window is 32 slow readings; striding those misses ripple peaks and
             * underestimates noise, so dark windows stay continuous. */
            w->qw_next_cycle = w->qw_last_cycle + 96000u;
            w->qw_cooldown = true;
            w->live_cycles += 96000u;
        }
    }
    reset_quiet_window(decoder);
}

/* =========================================================================
 * Unified 3-State Pulse / Decay-or-Hold Decoder (RX_IDLE / RX_PULSE / RX_HOLD)
 * ========================================================================= */

static bool __attribute__((noinline)) INFRARED_FAST_CODE
decode_observation(InfraredDecoder *decoder, const InfraredDelayedObservation *item,
                   int32_t q_thresh, bool promoted, InfraredDecodedByte *byte)
{
    InfraredPulse *p = &decoder->pulse;
    IrFramer *f = &decoder->framer;
    IrWindow *w = &decoder->win;

    uint32_t crossing = item->end_cycle;
    uint16_t dur = item->duration;
    uint32_t release = crossing - dur;
    int32_t d_hi = ir_delayed_d_hi(item);
    int32_t q_excess = item->q_excess;
    int32_t r_excess = item->r_lo - item->preceding_r_bg;
    int32_t r_excess_hi = item->r_hi - item->preceding_r_bg;

    w->processed_cycle = crossing;
    bool illuminated = q_excess > q_thresh || promoted;
    bool is_sat = illuminated && ir_is_saturated_charge(q_excess, d_hi, item->crossed_floating);

    /* ---- State 2: RX_HOLD (self-TX tail, post-sat tail, or over-wide mark hold) ---- */
    if (__builtin_expect(p->state == IR_RX_HOLD, 0)) {
        int32_t r_thresh = ir_div_shl8(q_thresh, d_hi > 8 ? d_hi : 8);
        if (r_thresh < 256) r_thresh = 256;
        int32_t r_half_now = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
        int32_t q_ri_half = r_half_now ? ir_mul_shr8(r_half_now, d_hi) : 0;
        int32_t q_dark_cap = (q_thresh + q_ri_half) >> 1;
        if (!illuminated) {
            /* After a saturating flash, judge darkness by the middle of the rate band. In
             * bright light a reading lasts ~50 cycles, so one polling step spans more than
             * the threshold and the band's top never clears it: the hold would never end.
             * After our own transmission keep the top, so the echo's tail stays held. */
            int32_t r_excess_dark = p->hold_rearm ? r_excess_hi
                                                  : item->r_dark - item->preceding_r_bg;
            bool dark_ok = (r_excess_dark <= r_thresh) && (q_excess <= q_dark_cap);
            if (p->hold_rearm && p->prev_r == INT32_MAX && dark_ok) {
                /* Zero-latency exit when no post-TX tail exists on sample 0. */
                reset_pulse_state(decoder);
            } else if (dark_ok && ++p->hold_quiet >= 2u) {
                bool keep_non_irda = p->hold_non_irda && ir_earlier(release, p->hold_until);
                uint32_t until = p->hold_until;
                reset_pulse_state(decoder);
                if (keep_non_irda) {
                    p->hold_non_irda = true;
                    p->hold_until = until;
                }
            } else if (p->hold_rearm && !dark_ok && ++p->hold_elev >= 4u) {
                /* Flat sub-threshold ambient rise during TX: absorb cleanly. */
                if (item->r_dark > decoder->r_bg) decoder->r_bg = item->r_dark;
                recompute_ready_excess(decoder);
                reset_pulse_state(decoder);
            } else {
                if (r_excess_hi < p->prev_r) p->prev_r = r_excess_hi > 0 ? r_excess_hi : 0;
                p->hold_quiet = dark_ok ? p->hold_quiet : 0u;
                ir_framer_close_bits(decoder);
                return try_emit_on_stop(decoder, release, crossing, item->crossed_floating, true, byte);
            }
        } else {
            uint8_t prev_hold_quiet = p->hold_quiet;
            p->hold_quiet = 0;
            p->hold_elev = 0;
            if (p->hold_rearm && p->prev_r == INT32_MAX) {
                /* Hardware post-TX REARM (35-70 us after our LED turned off) precedes
                 * any peer reply (>= 140 us); otherwise peek ahead to distinguish a
                 * localized reply pulse on sample 0 from a sustained diffusion tail. */
                bool sustained_tail = (item->flags & INFRARED_OBSERVATION_REARM) != 0u;
                if (!sustained_tail) {
                    unsigned avail = (unsigned)w->ready_count + w->prior_count + w->current_count;
                    unsigned lit_n = 1u;
                    uint32_t lit_last_rel = release;
                    for (unsigned k = 0u; k < avail && k < 12u; ++k) {
                        const InfraredDelayedObservation *nx = &w->delayed[(w->delayed_head + k) & LOOKAHEAD_MASK];
                        int32_t nd = ir_delayed_d_hi(nx);
                        int32_t nq = k < w->ready_count ? nx->q_excess : (nx->q_lo - ir_mul_shr8(decoder->r_bg, nd));
                        if (nq <= ir_charge_threshold(decoder, nd, nx->crossed_floating, true)) break;
                        lit_n++;
                        lit_last_rel = nx->end_cycle - nx->duration;
                        if (lit_n >= 3u && ir_later(lit_last_rel, crossing) &&
                            (uint32_t)(lit_last_rel - crossing) >= 1200u) {
                            break;
                        }
                    }
                    sustained_tail = lit_n >= 3u && ir_later(lit_last_rel, crossing) &&
                                     (uint32_t)(lit_last_rel - crossing) >= 1200u;
                }
                if (sustained_tail) {
                    p->prev_r = r_excess_hi;
                    p->peak_r = r_excess_hi;
                    p->hold_start = release;
                    return false;
                }
                reset_pulse_state(decoder);
            } else {
            int32_t prev_tail = p->prev_r > r_half_now ? (p->prev_r - r_half_now) : 0;
            if (!p->hold_rearm && !p->hold_non_irda && prev_hold_quiet > 0u) prev_tail = 0;
            int32_t min_jump = p->hold_rearm ? (prev_tail >> 2) : (prev_tail >> 1);
            if (r_thresh > min_jump) min_jump = r_thresh;
            bool rising_flash = (!p->hold_rearm && !p->hold_non_irda && prev_hold_quiet > 0u) ||
                                (r_excess - prev_tail) > min_jump;
            uint32_t min_dead = (is_sat && r_excess > p->prev_r * 2)
                ? 1400u : (IR_MINIMUM_BIT_CYCLES - 400u);
            bool past_deadtime = p->hold_rearm ||
                ((uint32_t)(crossing - p->first_crossing) >= min_dead &&
                 (!p->peak_r || r_excess >= (p->peak_r >> 4) || is_sat));

            if (p->hold_non_irda) {
                uint32_t hold_elapsed = (uint32_t)(crossing - p->hold_start);
                if (hold_elapsed >= 4500u) {
                    reset_for_reacquire(decoder);
                    return false;
                }
                if (hold_elapsed >= 600u) {
                    p->hold_until = crossing + 8400u;
                }
                return false;
            }

            if (!(rising_flash && past_deadtime)) {
                if (r_excess_hi < p->prev_r) {
                    p->prev_r = r_excess_hi;
                }
                if (p->hold_rearm) {
                    /* During post-TX REARM, reset hold_start on >=12.5% decay so a
                     * 30 us tail finishes cleanly while flat rail droop absorbs. */
                    if (r_excess_hi < p->peak_r - (r_thresh >> 1) ||
                        r_excess_hi * 8 < p->peak_r * 7) {
                        p->peak_r = r_excess_hi;
                        p->hold_start = crossing;
                    }
                }
                uint32_t flat_elapsed = (uint32_t)(crossing - p->hold_start);
                bool flat_step = p->hold_rearm
                    ? (flat_elapsed >= 3600u && r_excess_hi * 4 >= p->peak_r * 3 &&
                       !decoder->receiving_byte)
                    : (p->peak_r > 0 && flat_elapsed >= 3600u &&
                       r_excess >= (p->peak_r >> 1) &&
                       (!decoder->receiving_byte || f->zero_bits <= 3u));
                if (flat_step && p->hold_rearm && !decoder->receiving_byte) {
                    /* Absorb flat post-TX rail-droop/ambient floor cleanly without
                     * dropping background_ready right before the peer's reply. */
                    if (item->r_dark > decoder->r_bg) decoder->r_bg = item->r_dark;
                    recompute_ready_excess(decoder);
                    reset_pulse_state(decoder);
                    return false;
                }
                if (flat_step || flat_elapsed >= 12u * IR_MAXIMUM_BIT_CYCLES) {
                    if (!decoder->receiving_byte || flat_step) {
                        reset_for_reacquire(decoder);
                        return false;
                    }
                    return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
                }
                return try_emit_on_stop(decoder, release, crossing, item->crossed_floating, true, byte);
            }

            /* Genuine reply rising above a residual post-REARM tail: absorb tail floor. */
            if (p->hold_rearm && p->prev_r > 0) {
                int32_t handoff = p->prev_r;
                int32_t net_q = q_excess - ir_mul_shr8(handoff, d_hi);
                if (!ir_is_saturated_charge(net_q, d_hi, item->crossed_floating)) {
                    decoder->r_bg += handoff;
                    q_excess = net_q;
                    r_excess -= handoff;
                    r_excess_hi -= handoff;
                    is_sat = false;
                    recompute_ready_excess(decoder);
                }
            }
            reset_pulse_state(decoder);
            }
        }
    }

    if (illuminated) {
        if (f->consecutive_lit < 255u) f->consecutive_lit++;
    } else {
        f->consecutive_lit = 0;
        w->quiet_d_est = (uint16_t)d_hi;
    }

    /* Update live noise ONLY on idle quiet observations with no incoming flash ahead. */
    if (!illuminated && !decoder->receiving_byte && !p->active && !p->hold_non_irda &&
        item->preceding_r_bg == decoder->r_bg) {
        bool flash_ahead = false;
        if (q_excess > 0) {
            unsigned avail = w->ready_count + w->prior_count + w->current_count;
            unsigned look = avail < 2u ? avail : 2u;
            for (unsigned k = 0; k < look; ++k) {
                const InfraredDelayedObservation *nx = &w->delayed[(w->delayed_head + k) & LOOKAHEAD_MASK];
                int32_t nd = ir_delayed_d_hi(nx);
                int32_t nq = k < w->ready_count ? nx->q_excess : (nx->q_lo - ir_mul_shr8(decoder->r_bg, nd));
                if (nq > ir_charge_threshold(decoder, nd, nx->crossed_floating, true)) {
                    flash_ahead = true;
                    break;
                }
            }
        }
        if (flash_ahead) reset_quiet_window(decoder);
        else track_quiet_noise(decoder, item, release);
    } else {
        reset_quiet_window(decoder);
    }

    if (!illuminated) {
        record_quiet_bound(decoder, release, crossing, dur);
        /* Light below the start threshold but clearly above noise: if a byte
         * starts next, its start pulse may have straddled into this observation.
         * 3/8 of the start threshold is about half the data-bit threshold. */
        int32_t q_v = ir_effective_q_v(decoder);
        decoder->lead_lit = !decoder->receiving_byte && q_excess > ((q_thresh * 3) >> 3) &&
                            q_excess > q_v + (q_v >> 1);
        decoder->lead_crossing = crossing;
        if (p->hold_non_irda && ir_later(release, p->hold_until)) {
            p->hold_non_irda = false;
        }
        if (p->state == IR_RX_PULSE) {
            bool was_sat = p->saturated;
            if (decoder->receiving_byte && was_sat &&
                !ir_framer_constrain_pulse_end(decoder, p->last_release, true)) {
                return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
            }
            if (was_sat) {
                int32_t r_thresh = ir_div_shl8(q_thresh, d_hi > 8 ? d_hi : 8);
                if (r_thresh < 256) r_thresh = 256;
                int32_t r_half_now = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
                int32_t q_ri_half = r_half_now ? ir_mul_shr8(r_half_now, d_hi) : 0;
                int32_t q_dark_cap = (q_thresh + q_ri_half) >> 1;
                p->state = IR_RX_HOLD;
                p->active = true;
                p->saturated = false;
                p->hold_rearm = false;
                p->hold_quiet = (r_excess_hi <= r_thresh && q_excess <= q_dark_cap) ? 1u : 0u;
                p->hold_start = crossing;
                p->prev_r = r_excess_hi > 0 ? r_excess_hi : 0;
            } else {
                reset_pulse_state(decoder);
            }
        }
        ir_framer_close_bits(decoder);
        return try_emit_on_stop(decoder, release, crossing, item->crossed_floating, false, byte);
    }

    /* Non-IrDA carrier burst lockout window after a rejected >1350-cyc mark. */
    if (p->hold_non_irda) {
        if (ir_later(release, p->hold_until)) {
            p->hold_non_irda = false;
        } else {
            p->state = IR_RX_HOLD;
            p->active = true;
            p->hold_start = release;
            return false;
        }
    }

    /* ---- State 1: RX_PULSE (pulse body, decay-tail entry, & max-width check) ---- */
    if (p->state == IR_RX_PULSE && (p->saturated || d_hi < 480)) {
        /* Require genuinely undecaying light (>= 75% of peak_r on lower bound
         * r_excess) for non-IrDA carrier lockout and pulse-end tracking so a
         * clipped d=12 flash entering its decay tail (d=12->21) exits promptly
         * to RX_HOLD instead of triggering false carrier lockout. */
        bool undecaying = (item->r_dark - item->preceding_r_bg) >= (p->peak_r - (p->peak_r >> 2));
        bool flat_high = (p->saturated && is_sat)
            ? (r_excess_hi >= (p->peak_r >> 1))
            : undecaying;
        if (undecaying && ir_later(release, p->first_crossing) &&
            (uint32_t)(release - p->first_crossing) >= IR_MAX_FLAT_PULSE_CYCLES) {
            /* Continuous undecaying illumination past max IrDA pulse width:
             * cancel bogus byte and hold until carrier/step finishes. */
            ir_framer_reset(decoder);
            p->state = IR_RX_HOLD;
            p->active = true;
            p->saturated = false;
            p->hold_rearm = false;
            p->hold_non_irda = true;
            p->hold_start = p->first_crossing;
            p->hold_until = crossing + 8400u;
            p->peak_r = r_excess_hi;
            p->prev_r = r_excess_hi;
            return false;
        }
        if (p->saturated) {
            if (flat_high) {
                if (r_excess > p->peak_r) p->peak_r = r_excess;
                if (undecaying) p->last_release = release + (uint32_t)(d_hi - (d_hi >> 2));
                p->prev_r = r_excess_hi;
                w->last_sat_crossing = crossing;
                return false;
            }
            /* Saturated flash ended and entered carrier-tail decay: check pulse-end
             * 8N1 causality before entering RX_HOLD! */
            if (decoder->receiving_byte && !ir_framer_constrain_pulse_end(decoder, p->last_release, true)) {
                return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
            }
            p->state = IR_RX_HOLD;
            p->active = true;
            p->saturated = false;
            p->hold_rearm = false;
            p->hold_quiet = 0;
            p->hold_start = crossing;
            p->prev_r = r_excess_hi;
            ir_framer_close_bits(decoder);
            return false;
        }
    }
    /* Strong unsaturated pulse entering monotonic carrier-tail decay: hold tail. */
    if (p->state == IR_RX_PULSE && !p->saturated && f->byte_peak_q >= IR_Q_SCALE / 2 &&
        (uint32_t)(crossing - p->first_crossing) >= 480u &&
        r_excess_hi < (p->peak_r >> 1) && r_excess_hi < p->prev_r) {
        p->state = IR_RX_HOLD;
        p->active = true;
        p->hold_rearm = false;
        p->hold_quiet = 0;
        p->hold_start = crossing;
        p->prev_r = r_excess_hi;
        ir_framer_close_bits(decoder);
        return false;
    }

    /* Reject tiny trailing carrier-tail ripples inside an already-strong byte. A
     * ripple follows a pulse. A pulse that straddles the sampler's recharge gap
     * instead starts from darkness and lights the very next reading too, closer
     * than one pulse width: judge that pair by its combined charge. */
    if (decoder->receiving_byte && !is_sat &&
        ((f->byte_saturated && q_excess * 4 < f->byte_peak_q && q_excess <= q_thresh * 3) ||
         (f->byte_peak_q >= IR_Q_SCALE / 2 &&
          q_excess * 5 < f->byte_peak_q && q_excess * 2 <= q_thresh * 3))) {
        int32_t q_pair = q_excess;
        unsigned queued = (unsigned)w->ready_count + w->prior_count + w->current_count;
        if (p->state == IR_RX_IDLE && queued > 0u) {
            const InfraredDelayedObservation *nx = &w->delayed[w->delayed_head];
            uint32_t gap = (nx->end_cycle - nx->duration) - crossing;
            int32_t nq = (w->ready_count > 0u && nx->preceding_r_bg == item->preceding_r_bg)
                ? nx->q_excess
                : nx->q_lo - ir_mul_shr8(item->preceding_r_bg, ir_delayed_d_hi(nx));
            if (gap < INFRARED_MAX_PULSE_CYCLES && nq > 0) q_pair += nq;
        }
        bool ripple = (f->byte_saturated && q_pair * 4 < f->byte_peak_q && q_pair <= q_thresh * 3) ||
                      (f->byte_peak_q >= IR_Q_SCALE / 2 &&
                       q_pair * 5 < f->byte_peak_q && q_pair * 2 <= q_thresh * 3);
        if (ripple || q_pair == q_excess) return false;
    }

    /* Compute physical onset bounds for the 8N1 interval framer. */
    uint32_t earliest_new = release - INFRARED_RELEASE_LEAD_CYCLES - INFRARED_MAX_PULSE_CYCLES;
    if (f->quiet_ready) {
        if (ir_later(f->quiet_bound, earliest_new)) earliest_new = f->quiet_bound;
        f->quiet_ready = false;
    }
    uint32_t same_span = (!is_sat && !f->byte_saturated && w->quiet_d_est >= (IR_MINIMUM_BIT_CYCLES / 2u))
        ? 560u
        : ((w->quiet_d_est >= 800u && !is_sat && !f->byte_saturated) ? 700u : IR_MAX_STRETCHED_PULSE_CYCLES);
    uint32_t earliest_same = release - INFRARED_RELEASE_LEAD_CYCLES - same_span;
    uint32_t latest = crossing + INFRARED_INPUT_JITTER_CYCLES;
    if (!decoder->receiving_byte) {
        decoder->byte_lead = decoder->lead_lit &&
                             (uint32_t)(release - decoder->lead_crossing) <= INFRARED_MIN_PULSE_CYCLES;
        decoder->byte_lead_crossing = decoder->lead_crossing;
    }
    decoder->lead_lit = false;

    /* Replace an unconfirmed weak START blip if a >=6x stronger flash arrives.
     * Preserve a START whose immediately preceding sample was bus-stalled
     * (masking the pulse's first half) when the stronger flash lands on-grid;
     * still replace it if off-grid below. */
    bool weak_start_cand = false;
    if (decoder->receiving_byte && f->zero_bits == 1u && !f->byte_saturated) {
        int32_t q_ref = ir_charge_threshold(decoder, w->quiet_d_est > 16u ? (int32_t)w->quiet_d_est : d_hi,
                                            item->crossed_floating, true);
        if (q_thresh > q_ref) q_ref = q_thresh;
        bool strong_next = f->byte_peak_q <= q_ref * 2 && (is_sat || q_excess >= q_ref * 4) &&
                           q_excess >= f->byte_peak_q * 6 &&
                           ((f->hyp_count > 0u && f->hyps[0].last_bit_closed) ||
                            (int32_t)(release - f->start_latest) >= 600);
        if (strong_next) {
            if (!f->start_stalled) {
                ir_framer_reset(decoder);
            } else {
                weak_start_cand = true;
            }
        }
    }

    bool completed = false;
    if (!ir_framer_feed_lit(decoder, release, crossing, same_span,
                            earliest_new, earliest_same, latest, q_excess, is_sat)) {
        if (ir_framer_try_retire_early(decoder, crossing, latest, item->crossed_floating, byte)) {
            completed = true;
            decoder->byte_lead = false;
            ir_framer_feed_lit(decoder, release, crossing, same_span,
                               earliest_new, earliest_same, latest, q_excess, is_sat);
        } else if (weak_start_cand) {
            ir_framer_reset(decoder);
            ir_framer_feed_lit(decoder, release, crossing, same_span,
                               earliest_new, earliest_same, latest, q_excess, is_sat);
        } else if (!f->byte_saturated && f->consecutive_lit >= 12u) {
            reset_for_reacquire(decoder);
            return false;
        } else {
            return reject(decoder, crossing, INFRARED_ERROR_FRAMING, byte);
        }
    }

    if (p->state != IR_RX_PULSE) {
        p->state = IR_RX_PULSE;
        p->active = true;
        p->saturated = is_sat;
        p->first_crossing = crossing;
        p->last_release = release;
        p->peak_r = r_excess;
        p->prev_r = r_excess_hi;
    } else {
        if (r_excess > p->peak_r) p->peak_r = r_excess;
        if (r_excess_hi >= (p->peak_r >> 1)) p->last_release = release;
        p->prev_r = r_excess_hi;
        p->saturated |= is_sat;
    }
    if (is_sat) w->last_sat_crossing = crossing;
    return completed;
}

/* =========================================================================
 * Trough-Anchored Lookahead Block Resolver (Symmetric Step-Up & Step-Down!)
 * ========================================================================= */

static void INFRARED_FAST_CODE
materialize_lazy_lut(IrWindow *w, unsigned head, unsigned count)
{
    const uint32_t *lut = IR_R_SCALE_DIV;
    for (unsigned i = 0; i < count; ++i) {
        InfraredDelayedObservation *sl = &w->delayed[(head + i) & LOOKAHEAD_MASK];
        uint32_t d_hi = (uint32_t)sl->duration - IR_TRAIL_CYCLES;
        uint32_t gap = (uint32_t)sl->r_lo;
        sl->r_lo = (int32_t)lut[d_hi];
        sl->r_dark = (int32_t)lut[d_hi - (gap >> 1)];
        sl->r_hi = (int32_t)lut[d_hi - gap];
    }
}

static int32_t __attribute__((noinline)) INFRARED_FAST_CODE
clamp_stalled_block_lo(const InfraredDecoder *decoder, unsigned start, unsigned n,
                       int32_t base, int32_t min_lo, int32_t r_slack)
{
    if (min_lo == INT32_MAX || base <= min_lo + r_slack) return base;
    int32_t dz_q_floor = IR_Q_SCALE - ir_mul_shr8(decoder->r_pd, 8);
    int32_t ndz_lo = INT32_MAX;
    for (unsigned i = 0; i < n; ++i) {
        const InfraredDelayedObservation *sl = &decoder->win.delayed[(start + i) & LOOKAHEAD_MASK];
        if ((sl->crossed_floating || sl->q_lo < dz_q_floor) && sl->r_lo < ndz_lo) {
            ndz_lo = sl->r_lo;
        }
    }
    return (ndz_lo < INT32_MAX && base > ndz_lo + r_slack) ? (ndz_lo + r_slack) : base;
}

static void __attribute__((noinline)) INFRARED_FAST_CODE
resolve_prior_block(InfraredDecoder *decoder, uint32_t cur_span)
{
    IrWindow *w = &decoder->win;
    unsigned count = w->prior_count;
    if (!count) return;

    int32_t d_rep = w->prior_max_d > 16 ? w->prior_max_d : 16;
    if (w->r_pd_provisional && !w->prior_max_d_floating && w->prior_max_p >= 24 &&
        ir_refine_provisional_r_pd(decoder, w->prior_max_p, d_rep)) {
        /* Flush lookahead slots computed under the old provisional r_pd. */
        reset_for_reacquire(decoder);
        return;
    }

    int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
    int32_t trough;
    if (count >= 3u && w->prior_min2_dark < INT32_MAX) {
        trough = w->prior_min2_dark;
    } else if (w->current_count > 0u) {
        trough = w->prior_min_dark > w->cur_min_dark ? w->prior_min_dark : w->cur_min_dark;
    } else {
        trough = w->prior_min_dark;
    }
    if (r_half > 0 && count >= 3u && w->current_count > 0u) {
        int32_t pair_min2 = w->prior_min_dark > w->cur_min_dark ? w->prior_min_dark : w->cur_min_dark;
        if (pair_min2 < trough) trough = pair_min2;
    }

    int32_t old_r_bg = decoder->r_bg;
    int32_t r_bg = old_r_bg;
    int32_t q_th = (w->prior_max_d_floating && decoder->r_i_allow == 0 &&
                    decoder->r_i_guard == 0 && decoder->min_gap < 7u)
        ? ir_charge_threshold_fast_flt(decoder, old_r_bg, true)
        : ir_charge_threshold_at(decoder, d_rep, old_r_bg, w->prior_max_d_floating, true);
    int32_t r_th = __builtin_expect((uint32_t)d_rep < IR_R_SCALE_DIV_LEN, 1)
        ? (int32_t)(((uint64_t)(uint32_t)q_th * (uint64_t)IR_R_SCALE_DIV[d_rep]) >> 16)
        : ir_div_shl8(q_th, d_rep);

    bool in_hold = decoder->pulse.state == IR_RX_HOLD || decoder->pulse.saturated ||
                   decoder->pulse.hold_non_irda;
    bool pre_tail_rearm = decoder->pulse.state == IR_RX_HOLD &&
                          decoder->pulse.hold_rearm &&
                          decoder->pulse.prev_r == INT32_MAX;
    bool hold_tail_only = decoder->pulse.state == IR_RX_HOLD &&
                          !decoder->pulse.hold_rearm && !decoder->pulse.hold_non_irda;
    bool quiet_block = w->prior_max_lo <= old_r_bg + r_th;
    unsigned head = w->delayed_head;
    /* Never raise r_bg using a bus-stalled sample's r_dark (which equals upper
     * bound r_hi) OR let a lone clean flash override stalled quiet samples in
     * the same block: a clean sample's r_dark exceeds its r_lo by only
     * (min_g >> 1) cycles, so clamp against min_lo + ((min_g >> 1) + 1) cyc. */
    int32_t clean_base = w->prior_min_clean < INT32_MAX ? w->prior_min_clean : w->prior_min_lo;
    if (clean_base > w->prior_min_dark) clean_base = w->prior_min_dark;
    int32_t cur_clean = w->cur_min_clean < INT32_MAX ? w->cur_min_clean : w->cur_min_lo;
    if (cur_clean > w->cur_min_dark) cur_clean = w->cur_min_dark;
    bool cur_all_hi = w->current_count > 0u && w->cur_min_lo > old_r_bg + r_th;
    bool cur_tail_high = false;
    if (w->current_count >= 5u) {
        const InfraredDelayedObservation *cl =
            &w->delayed[(head + count + w->current_count - 1u) & LOOKAHEAD_MASK];
        int32_t cl_r_lo = w->cur_lazy_lut
            ? (int32_t)IR_R_SCALE_DIV[(uint32_t)cl->duration - IR_TRAIL_CYCLES]
            : cl->r_lo;
        cur_tail_high = cl_r_lo > old_r_bg + r_th;
    }
    int32_t r_lo_slack_cur = 0;
    /* Clean-gap fast-floating blocks (lazy_lut) have gap in [min_g..min_g+2], so
     * min_dark <= min_lo + r_lo_slack by construction; skip the stall clamp divisions. */
    bool need_prior_slack = !w->prior_lazy_lut && w->prior_min_lo < INT32_MAX && clean_base > w->prior_min_lo;
    bool need_cur_slack = (!w->cur_lazy_lut && w->cur_min_lo < INT32_MAX && cur_clean > w->cur_min_lo) ||
                          (cur_tail_high && w->cur_min2_dark < INT32_MAX);
    if (__builtin_expect(need_prior_slack || need_cur_slack, 0)) {
        if (need_prior_slack && w->prior_lazy_lut) {
            materialize_lazy_lut(w, head, count);
            w->prior_lazy_lut = false;
        }
        if (need_cur_slack && w->cur_lazy_lut) {
            materialize_lazy_lut(w, (head + count) & LOOKAHEAD_MASK, w->current_count);
            w->cur_lazy_lut = false;
        }
        uint32_t min_g = decoder->min_gap >= 2u ? decoder->min_gap : 3u;
        uint32_t slack_cyc = (min_g >> 1) + 1u;
        int32_t r_cross = ir_crossing_rate_at(decoder, old_r_bg, w->prior_max_d_floating);
        int32_t r_lo_slack = __builtin_expect((uint32_t)r_cross < (1u << 23) && slack_cyc <= 256u, 1)
            ? (int32_t)(((uint32_t)r_cross * slack_cyc) / (uint32_t)d_rep)
            : (int32_t)(((int64_t)r_cross * (int64_t)slack_cyc) / d_rep);
        if (need_prior_slack && clean_base > w->prior_min_lo + r_lo_slack) {
            clean_base = clamp_stalled_block_lo(decoder, head, count, clean_base,
                                                w->prior_min_lo, r_lo_slack);
        }
        if (need_cur_slack) {
            int32_t r_cross_cur = ir_crossing_rate_at(decoder, old_r_bg, w->cur_max_d_floating);
            int32_t d_cur = w->cur_max_d > 16 ? w->cur_max_d : d_rep;
            r_lo_slack_cur = (r_cross_cur == r_cross && d_cur == d_rep)
                ? r_lo_slack
                : (__builtin_expect((uint32_t)r_cross_cur < (1u << 23) && slack_cyc <= 256u, 1)
                       ? (int32_t)(((uint32_t)r_cross_cur * slack_cyc) / (uint32_t)d_cur)
                       : (int32_t)(((int64_t)r_cross_cur * (int64_t)slack_cyc) / d_cur));
            if (!w->cur_lazy_lut && w->cur_min_lo < INT32_MAX && cur_clean > w->cur_min_lo + r_lo_slack_cur) {
                cur_clean = clamp_stalled_block_lo(decoder, head + count, w->current_count,
                                                   cur_clean, w->cur_min_lo, r_lo_slack_cur);
            }
        }
    }
    int32_t cur_trough = cur_clean;
    if (__builtin_expect(cur_tail_high && w->cur_min2_dark < INT32_MAX, 0)) {
        if (w->cur_lazy_lut) {
            materialize_lazy_lut(w, (head + count) & LOOKAHEAD_MASK, w->current_count);
            w->cur_lazy_lut = false;
        }
        int32_t dz_q_floor = IR_Q_SCALE - ir_mul_shr8(decoder->r_pd, 8);
        int32_t lo1 = INT32_MAX, lo2 = INT32_MAX;
        for (unsigned i = 0; i < w->current_count; ++i) {
            const InfraredDelayedObservation *sl = &w->delayed[(head + count + i) & LOOKAHEAD_MASK];
            int32_t rl = (!sl->crossed_floating && sl->q_lo >= dz_q_floor) ? sl->r_dark : sl->r_lo;
            if (rl < lo1) { lo2 = lo1; lo1 = rl; }
            else if (rl < lo2) { lo2 = rl; }
        }
        cur_trough = w->cur_min2_dark;
        if (lo2 < INT32_MAX && cur_trough > lo2 + r_lo_slack_cur) cur_trough = lo2 + r_lo_slack_cur;
    }
    int32_t flat_tol = r_th * 2 + (cur_trough > old_r_bg ? ((cur_trough - old_r_bg) >> 2) : 0);
    bool cur_flat = w->current_count >= 3u && (w->cur_max_lo - w->cur_min_lo) <= flat_tol;
    bool prior_flat = !in_hold && !w->prior_has_sat && count >= 3u && w->prior_span_cyc >= 1200u &&
                      w->quiet_d_est < 800u && d_rep < 800 &&
                      (w->prior_max_lo - w->prior_min_lo) <= r_th * 2 &&
                      (w->prior_min_lo - r_half) > old_r_bg;

    /* Unified baseline tracker:
     * - Low-freq / stepped waves (r_half == 0): direct plateau tracking with
     *   symmetric step-up / step-down edge absorption.
     * - Intra-block HF waves (r_half > 0): minimax AC midpoint tracking. */
    bool prior_returned_dark = w->prior_min_dark <= old_r_bg + r_th;
    bool cur_no_dark = w->current_count >= 5u || w->cur_min_lo > old_r_bg;
    bool sat_cleared_step = decoder->pulse.saturated && !decoder->pulse.hold_rearm &&
                            !decoder->pulse.hold_non_irda && prior_returned_dark && cur_flat;
    bool step_up = r_half == 0 && w->current_count >= 3u && cur_span >= 1200u &&
                   w->quiet_d_est < 800u && d_rep < 800 && cur_no_dark &&
                   cur_trough > old_r_bg + r_th &&
                   (!in_hold || (hold_tail_only && (cur_flat || prior_returned_dark)) ||
                    sat_cleared_step) &&
                   (!w->prior_has_sat || cur_flat || prior_returned_dark);

    int32_t hi_target = clean_base - r_half;
    int32_t two_floor = (w->current_count > 0u
        ? (clean_base < cur_clean ? clean_base : cur_clean) : clean_base) - r_half;
    bool pre_rearm_quiet = pre_tail_rearm &&
                           (quiet_block || (two_floor > old_r_bg && two_floor <= old_r_bg + r_th));
    bool gentle_up = (!in_hold || pre_rearm_quiet) && !w->prior_has_sat &&
                     ((quiet_block && hi_target > old_r_bg) ||
                      (two_floor > old_r_bg &&
                       ((two_floor <= old_r_bg + r_th &&
                         !(d_rep >= 800 &&
                           two_floor > (decoder->receiving_byte ? decoder->framer.byte_start_r_bg : old_r_bg) +
                                           (r_th >> 2))) ||
                        (cur_all_hi && count >= 3u && w->current_count >= 3u && !w->cur_has_sat &&
                         w->quiet_d_est < 800u && d_rep < 800))));
    int32_t lo_target = trough + r_half;

    if (step_up) {
        r_bg = cur_trough;
    } else if (prior_flat) {
        r_bg = w->prior_min_lo - r_half;
    } else if (gentle_up) {
        int32_t tgt = quiet_block ? hi_target : two_floor;
        r_bg = (quiet_block || count >= 3u)
            ? tgt : (old_r_bg + (((tgt - old_r_bg) >> 1) | 1));
    } else if (lo_target < old_r_bg) {
        r_bg = lo_target;
    }

    /* Bright->dark quantization guard after fast floating startup. */
    if (decoder->cal_d_ref && decoder->cal_d_ref < 360u &&
        d_rep * 2 > (int32_t)decoder->cal_d_ref * 3 &&
        decoder->noise_d_ref == decoder->cal_d_ref && !decoder->r_i_guard) {
        decoder->r_i_guard = (IR_Q_SCALE * 3) / (int32_t)decoder->cal_d_ref;
        w->fast_noise_pending = true;
    }

    decoder->r_bg = r_bg;
    bool big_up = step_up && r_bg > old_r_bg + r_th;
    /* Only run the falling-edge prefix freeze on genuine optical step-downs
     * (> r_th, symmetric with big_up); sub-threshold baseline refinements apply
     * uniformly so split weak pulses never keep a stale higher baseline. */
    bool step_down = r_bg < old_r_bg - r_th;
    /* A large step-up followed by a step-down inside an unconfirmed single-blip
     * candidate byte (zb == 0x001) is a multi-ms non-IrDA carrier/PWM pulse
     * (e.g. 38 kHz remote mark or 500 Hz PWM), not an empty 0x55 IrDA frame. */
    if (step_down && decoder->receiving_byte && decoder->framer.zero_bits == 1u &&
        old_r_bg > decoder->framer.byte_start_r_bg + r_th * 4 &&
        old_r_bg > r_bg + r_th * 4) {
        ir_framer_reset(decoder);
    }
    if (r_bg < old_r_bg - r_th * 6 || r_bg > old_r_bg + r_th * 6) {
        reset_quiet_window(decoder);
        if (big_up) {
            /* Skip rising-edge straddlers in this block so step edges never
             * contaminate quiet-window noise statistics. */
            w->qw_next_cycle = w->delayed[(head + count - 1u) & LOOKAHEAD_MASK].end_cycle + 1u;
            w->qw_cooldown = true;
        }
    }

    /* O(1) quiet-block fast retire for clean floating daylight blocks: when
     * every sample in prior is guaranteed below q_th_flt_q4 (checked via
     * prior_min_d_hi) and either mid-byte before stop_end or idle inside
     * qw_cooldown, retire the entire block without LUT materialization or
     * per-sample q_excess / drain_quiet_batch loops. Only an idle receiver may
     * skip readings: in a pulse or a hold, the quiet readings are what end it. */
    if (__builtin_expect(w->prior_lazy_lut && w->ready_count == 0u &&
                         decoder->pulse.state == IR_RX_IDLE && !decoder->pulse.hold_non_irda &&
                         !big_up && !step_down &&
                         r_half == 0 && r_bg > -(1 << 20) && r_bg < (1 << 20) &&
                         w->prior_max_d < (int32_t)(INFRARED_MIN_PULSE_CYCLES - IR_TRAIL_CYCLES) &&
                         w->prior_min_d_hi < 2048u, 1)) {
        bool receiving = decoder->receiving_byte;
        int32_t q_th_flt = decoder->min_gap < 7u
            ? ir_charge_threshold_fast_flt(decoder, r_bg, !receiving)
            : ir_charge_threshold_at(decoder, 240, r_bg, true, !receiving);
        int32_t q_th_flt_q4 = q_th_flt >> 2;
        int32_t q_poll_1cyc = (ir_crossing_rate_at(decoder, r_bg, true) >> 8) + 33;
        if (q_poll_1cyc > q_th_flt_q4) q_th_flt_q4 = q_poll_1cyc;
        int32_t max_qx = IR_Q_SCALE - ((r_bg * (int32_t)w->prior_min_d_hi) >> 8);
        if (max_qx < q_th_flt_q4) {
            const InfraredDelayedObservation *last =
                &w->delayed[(head + count - 1u) & LOOKAHEAD_MASK];
            uint32_t last_rel = last->end_cycle - last->duration;
            if (receiving) {
                uint32_t stop_end = decoder->framer.start_latest +
                                    9u * IR_MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES;
                if (ir_earlier(last_rel, stop_end)) {
                    reset_quiet_window(decoder);
                    ir_framer_close_bits(decoder);
                    w->processed_cycle = last->end_cycle;
                    w->delayed_head = (uint8_t)((head + count) & LOOKAHEAD_MASK);
                    w->prior_count = 0;
                    w->prior_lazy_lut = false;
                    return;
                }
            } else if (w->qw_cooldown && !w->fast_noise_pending &&
                       ir_earlier(last_rel, w->qw_next_cycle)) {
                w->processed_cycle = last->end_cycle;
                w->delayed_head = (uint8_t)((head + count) & LOOKAHEAD_MASK);
                w->prior_count = 0;
                w->prior_lazy_lut = false;
                return;
            }
        }
    }
    if (__builtin_expect(!big_up && !step_down && r_bg > -(1 << 20) && r_bg < (1 << 20), 1)) {
        if (w->prior_lazy_lut) {
            const uint32_t *lut = IR_R_SCALE_DIV;
            for (unsigned i = 0; i < count; ++i) {
                InfraredDelayedObservation *sl = &w->delayed[(head + i) & LOOKAHEAD_MASK];
                uint32_t d_hi = (uint32_t)sl->duration - IR_TRAIL_CYCLES;
                uint32_t gap = (uint32_t)sl->r_lo;
                sl->r_lo = (int32_t)lut[d_hi];
                sl->r_dark = (int32_t)lut[d_hi - (gap >> 1)];
                sl->r_hi = (int32_t)lut[d_hi - gap];
                sl->preceding_r_bg = r_bg;
                sl->q_excess = IR_Q_SCALE - ((r_bg * (int32_t)d_hi) >> 8);
            }
            w->prior_lazy_lut = false;
        } else {
            for (unsigned i = 0; i < count; ++i) {
                InfraredDelayedObservation *sl = &w->delayed[(head + i) & LOOKAHEAD_MASK];
                int32_t sd = ir_delayed_d_hi(sl);
                sl->preceding_r_bg = r_bg;
                sl->q_excess = sl->q_lo - (__builtin_expect(sd < 2048, 1)
                    ? ((r_bg * sd) >> 8) : (int32_t)(((int64_t)r_bg * sd) >> 8));
            }
        }
    } else if (big_up) {
        if (w->prior_lazy_lut) {
            materialize_lazy_lut(w, head, count);
            w->prior_lazy_lut = false;
        }
        /* Backward scan: absorb the rising-edge suffix into new r_bg while
         * preserving old_r_bg for any real pulse before the step edge. */
        bool in_step = true;
        for (unsigned i = count; i-- > 0u; ) {
            InfraredDelayedObservation *sl = &w->delayed[(head + i) & LOOKAHEAD_MASK];
            if (in_step && sl->r_lo <= old_r_bg + r_th) in_step = false;
            int32_t eff_bg = in_step ? r_bg : old_r_bg;
            sl->preceding_r_bg = eff_bg;
            sl->q_excess = sl->q_lo - ir_mul_shr8(eff_bg, ir_delayed_d_hi(sl));
        }
    } else {
        if (w->prior_lazy_lut) {
            materialize_lazy_lut(w, head, count);
            w->prior_lazy_lut = false;
        }
        /* Forward scan: keep old_r_bg across any falling-edge/ramp prefix until
         * the first sample reaches the new lower baseline (sl->r_lo <= r_bg). */
        bool crossed_edge = !step_down;
        for (unsigned i = 0; i < count; ++i) {
            InfraredDelayedObservation *sl = &w->delayed[(head + i) & LOOKAHEAD_MASK];
            if (!crossed_edge && sl->r_lo <= r_bg) crossed_edge = true;
            int32_t eff_bg = crossed_edge ? r_bg : old_r_bg;
            sl->preceding_r_bg = eff_bg;
            sl->q_excess = sl->q_lo - ir_mul_shr8(eff_bg, ir_delayed_d_hi(sl));
        }
    }

    w->ready_count = (uint8_t)(w->ready_count + count);
    w->prior_count = 0;
}

static bool INFRARED_FAST_CODE
try_fast_retire_quiet_prior(InfraredDecoder *decoder)
{
    IrWindow *w = &decoder->win;
    unsigned count = w->prior_count;
    if (!count || !w->prior_lazy_lut || !w->cur_lazy_lut || w->ready_count != 0u) return false;
    if (decoder->r_i_allow != 0 || decoder->r_i_guard != 0 || decoder->min_gap >= 7u) return false;
    /* Only an idle receiver may skip readings: in a pulse or a hold, the quiet
     * readings are what end it (drain_quiet_batch has the same rule). */
    if (decoder->pulse.state != IR_RX_IDLE || decoder->pulse.saturated ||
        decoder->pulse.hold_non_irda || w->prior_has_sat || w->cur_has_sat) return false;
    int32_t old_r_bg = decoder->r_bg;
    if (old_r_bg <= -(1 << 20) || old_r_bg >= (1 << 20)) return false;
    if (w->prior_max_d >= (int32_t)(INFRARED_MIN_PULSE_CYCLES - IR_TRAIL_CYCLES) ||
        w->prior_min_d_hi >= 2048u) return false;

    int32_t d_rep = w->prior_max_d > 16 ? w->prior_max_d : 16;
    if ((uint32_t)d_rep >= IR_R_SCALE_DIV_LEN) return false;
    int32_t q_th_start = ir_charge_threshold_fast_flt(decoder, old_r_bg, true);
    int32_t r_th = (int32_t)(((uint64_t)(uint32_t)q_th_start * (uint64_t)IR_R_SCALE_DIV[d_rep]) >> 16);
    if (w->prior_max_lo > old_r_bg + r_th || w->cur_min_lo > old_r_bg + r_th ||
        w->prior_min_dark < old_r_bg - r_th || w->cur_min_dark < old_r_bg - r_th) {
        return false;
    }

    int32_t clean_base = w->prior_min_dark;
    int32_t cur_clean = w->cur_min_dark;
    int32_t two_floor = clean_base < cur_clean ? clean_base : cur_clean;
    int32_t r_bg = old_r_bg;
    if (clean_base < old_r_bg) {
        r_bg = clean_base;
    } else if (two_floor > old_r_bg) {
        r_bg = two_floor;
    }
    bool receiving = decoder->receiving_byte;
    int32_t q_th_flt = receiving
        ? ir_charge_threshold_fast_flt(decoder, r_bg, false)
        : (r_bg == old_r_bg ? q_th_start : ir_charge_threshold_fast_flt(decoder, r_bg, true));
    int32_t q_th_flt_q4 = q_th_flt >> 2;
    int32_t q_poll_1cyc = (ir_crossing_rate_at(decoder, r_bg, true) >> 8) + 33;
    if (q_poll_1cyc > q_th_flt_q4) q_th_flt_q4 = q_poll_1cyc;
    if (IR_Q_SCALE - ((r_bg * (int32_t)w->prior_min_d_hi) >> 8) >= q_th_flt_q4) {
        return false;
    }

    unsigned head = w->delayed_head;
    InfraredDelayedObservation *last = &w->delayed[(head + count - 1u) & LOOKAHEAD_MASK];
    uint32_t last_rel = last->end_cycle - last->duration;
    if (receiving) {
        uint32_t stop_end = decoder->framer.start_latest +
                            9u * IR_MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES;
        if (!ir_earlier(last_rel, stop_end)) return false;
        reset_quiet_window(decoder);
        ir_framer_close_bits(decoder);
    } else if (!(w->qw_cooldown && !w->fast_noise_pending &&
                 ir_earlier(last_rel, w->qw_next_cycle))) {
        return false;
    }

    decoder->r_bg = r_bg;
    if (w->quiet_d_est == 0u) w->quiet_d_est = (uint16_t)d_rep;
    else w->quiet_d_est = (uint16_t)(((uint32_t)w->quiet_d_est * 7u + (uint32_t)d_rep) >> 3);
    /* Mark retired quiet tail as unstalled (r_hi != r_dark) so drain_one_slow()
     * peeking at prev immediately after an O(1)-retired block never sees stale data. */
    last->r_hi = 0;
    last->r_dark = 1;
    last->preceding_r_bg = r_bg;
    w->processed_cycle = last->end_cycle;
    w->delayed_head = (uint8_t)((head + count) & LOOKAHEAD_MASK);
    w->prior_count = 0;
    w->prior_lazy_lut = false;
    return true;
}

static void INFRARED_FAST_CODE rotate_blocks(InfraredDecoder *decoder, uint32_t new_start)
{
    IrWindow *w = &decoder->win;
    uint32_t cur_span = new_start - w->block_start;
    if (w->prior_count && !try_fast_retire_quiet_prior(decoder)) {
        resolve_prior_block(decoder, cur_span);
    }
    w->prior_count = w->current_count;
    w->prior_min_lo = w->cur_min_lo;
    w->prior_min_dark = w->cur_min_dark;
    w->prior_min2_dark = w->cur_min2_dark;
    w->prior_min_clean = w->cur_min_clean;
    w->prior_max_lo = w->cur_max_lo;
    w->prior_max_d = w->cur_max_d;
    w->prior_max_p = w->cur_max_p;
    w->prior_min_d_hi = w->cur_min_d_hi;
    w->prior_max_d_floating = w->cur_max_d_floating;
    w->prior_has_sat = w->cur_has_sat;
    w->prior_lazy_lut = w->cur_lazy_lut;
    w->prior_span_cyc = cur_span;
    w->current_count = 0;
    w->block_start = new_start;
    reset_current_block_stats(decoder);
}

static void __attribute__((noinline)) INFRARED_FAST_CODE
acquire_background(InfraredDecoder *decoder, const InfraredObservation *obs, const IrObsMetrics *m)
{
    IrWindow *w = &decoder->win;
    uint32_t crossing = obs->end_cycle;
    uint32_t release = crossing - obs->duration;

    if (decoder->r_pd == 0) {
        if (obs->floating_cycles > 0u) {
            int32_t p = m->d_hi > (int32_t)obs->floating_cycles
                ? (m->d_hi - (int32_t)obs->floating_cycles) : 16;
            decoder->r_pd = ir_clamp_i32(IR_R_SCALE / p, IR_MIN_R_PD, IR_MAX_R_PD);
        } else {
            decoder->direct_pulled = true;
            decoder->r_pd = ir_clamp_i32(IR_R_SCALE / (m->d_hi > 16 ? m->d_hi : 16), IR_MIN_R_PD, IR_MAX_R_PD);
        }
        IrObsMetrics rm = ir_obs_to_charge_rate(decoder, obs);
        decoder->r_bg = rm.r_dark;
        w->acquire_min1 = rm.r_dark;
        w->acquire_min2 = INT32_MAX;
        w->acquire_start_cycle = release;
        w->sample_count = 1u;
        w->acquire_dips = 0u;
        return;
    }

    IrObsMetrics local_m;
    if (w->r_pd_provisional && !m->crossed_floating && m->p_hi >= 24 &&
        ir_refine_provisional_r_pd(decoder, m->p_hi, m->d_hi)) {
        local_m = ir_obs_to_charge_rate(decoder, obs);
        m = &local_m;
        w->sample_count = 0u;
    }
    int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
    if (w->sample_count == 0u) {
        if (r_half > 0) {
            if (m->r_dark > decoder->r_bg + (r_half >> 1)) decoder->r_bg = m->r_dark - r_half;
            else if (m->r_dark < decoder->r_bg - (r_half >> 1)) decoder->r_bg = m->r_dark + r_half;
        } else {
            decoder->r_bg = m->r_dark;
        }
        w->acquire_min1 = m->r_dark;
        w->acquire_min2 = INT32_MAX;
        w->acquire_start_cycle = release;
        w->sample_count = 1u;
        w->acquire_dips = 0u;
        return;
    }

    int32_t q_ex = m->q_lo - ir_mul_shr8(decoder->r_bg, m->d_hi);
    int32_t q_th = ir_charge_threshold(decoder, m->d_hi, m->crossed_floating, true);
    if (q_ex > q_th) {
        if (w->acquire_dips == 0u) w->acquire_dip_start = release;
        if (w->acquire_dips < 255u) w->acquire_dips++;
        if (w->acquire_dips >= 4u && (uint32_t)(crossing - w->acquire_dip_start) >= 1800u) {
            decoder->r_bg = (r_half > 0 && m->r_dark - r_half > decoder->r_bg)
                ? (m->r_dark - r_half) : m->r_dark;
            w->acquire_min1 = m->r_dark;
            w->acquire_min2 = INT32_MAX;
            w->acquire_start_cycle = release;
            w->sample_count = 1u;
            w->acquire_dips = 0u;
        }
        return;
    }

    w->acquire_dips = 0u;
    uint8_t clean_gap_max = decoder->min_gap ? (uint8_t)(decoder->min_gap + 2u) : 5u;
    if (obs->sample_gap_cycles <= clean_gap_max || m->deadzone || w->acquire_min1 == INT32_MAX) {
        if (m->r_dark < w->acquire_min1) { w->acquire_min2 = w->acquire_min1; w->acquire_min1 = m->r_dark; }
        else if (m->r_dark < w->acquire_min2) { w->acquire_min2 = m->r_dark; }
    }
    int32_t min_ref = (w->sample_count >= 3u && w->acquire_min2 < INT32_MAX)
        ? w->acquire_min2 : w->acquire_min1;
    int32_t lo_target = min_ref + r_half;
    int32_t hi_target = m->r_lo - r_half;
    if (lo_target < decoder->r_bg) decoder->r_bg = lo_target;
    else if (hi_target > decoder->r_bg) decoder->r_bg = hi_target;

    if (++w->sample_count >= ACQUIRE_MIN_SAMPLES &&
        (uint32_t)(crossing - w->acquire_start_cycle) >= ACQUIRE_MIN_CYCLES) {
        decoder->background_ready = true;
        w->block_start = release;
        reset_current_block_stats(decoder);
    }
}

/* =========================================================================
 * Unified Sliding Excess-Charge Pulse Integrator (1..6 samples) + Fast Drain
 * ========================================================================= */

static bool __attribute__((noinline)) INFRARED_FAST_CODE
drain_one_slow(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    IrWindow *w = &decoder->win;
    unsigned idx = w->delayed_head;
    InfraredDelayedObservation *cur = &w->delayed[idx];
    int32_t cur_d = ir_delayed_d_hi(cur);
    int32_t q_th = ir_charge_threshold_opt(decoder, cur_d, cur->preceding_r_bg,
                                           cur->crossed_floating, !decoder->receiving_byte);
    bool promoted = false;

    bool recent_sat = w->last_sat_crossing != 0u && cur->crossed_floating &&
                      (uint32_t)(cur->end_cycle - w->last_sat_crossing) < 12000u;
    bool strong_byte = decoder->receiving_byte &&
                       (decoder->framer.byte_saturated ||
                        (decoder->framer.byte_peak_q >= IR_Q_SCALE / 3 &&
                         cur->q_excess * 10 < decoder->framer.byte_peak_q) ||
                        (cur->crossed_floating && decoder->framer.byte_peak_q >= IR_Q_SCALE / 4));

    if (cur->q_excess <= q_th && cur->q_excess > 0 && !strong_byte && !recent_sat &&
        decoder->pulse.state == IR_RX_IDLE && !decoder->pulse.hold_non_irda) {
        int32_t r_half = (decoder->r_i_allow + decoder->r_i_guard) >> 1;
        int32_t q_ri0 = r_half ? ir_mul_shr8(r_half, cur_d) : 0;
        int32_t q_net0 = cur->q_excess - q_ri0;
        int32_t q_rem0 = q_th > q_ri0 ? q_th - q_ri0 : 256;
        unsigned total_avail = (unsigned)w->ready_count + w->prior_count + w->current_count;

        int32_t q_poll_1cyc = cur->crossed_floating
            ? ((ir_crossing_rate_at(decoder, cur->preceding_r_bg, true) >> 8) + 32)
            : 0;
        if (q_net0 > 0 && q_net0 > q_poll_1cyc && total_avail >= 2u && q_net0 * 4 >= q_rem0) {
            int32_t base_bg = cur->preceding_r_bg;
            uint32_t run_start = cur->end_cycle - cur->duration;
            int32_t sum_net = q_net0;
            unsigned run_n = 1u;
            for (unsigned k = 1u; k < total_avail && k < 6u; ++k) {
                const InfraredDelayedObservation *s = &w->delayed[(idx + k) & LOOKAHEAD_MASK];
                uint32_t s_rel = s->end_cycle - s->duration;
                if (k >= 2u && (!cur->crossed_floating || cur_d > 160 || r_half > 0 ||
                                (uint32_t)(s_rel - cur->end_cycle) > 768u)) {
                    break;
                }
                int32_t sd = ir_delayed_d_hi(s);
                int32_t sq = (k < w->ready_count && s->preceding_r_bg == base_bg)
                    ? s->q_excess : (s->q_lo - ir_mul_shr8(base_bg, sd));
                int32_t sq_th = ir_charge_threshold_opt(decoder, sd, base_bg, s->crossed_floating,
                                                        !decoder->receiving_byte);
                int32_t sq_ri = r_half ? ir_mul_shr8(r_half, sd) : 0;
                int32_t sq_net = sq - sq_ri;
                int32_t sq_rem = sq_th > sq_ri ? sq_th - sq_ri : 256;
                if (sq_net <= 0 || (k >= 1u && sq_net <= q_poll_1cyc && sq_net * 4 < sq_rem * 2) ||
                    (k == 1u && sq_net * 4 < sq_rem)) break;
                if (k == 1u) {
                    /* Only defer to s if s itself will exceed threshold under its own
                     * baseline; when s is in the unresolved prior block, include the
                     * two-block quiet floor (two_floor) that resolve_prior_block() is
                     * about to apply so a split pulse straddling a 1-tick baseline rise
                     * cannot defer to s and then drop below threshold once prior resolves. */
                    int32_t s_own_bg;
                    if (k < w->ready_count) {
                        s_own_bg = s->preceding_r_bg;
                    } else {
                        s_own_bg = decoder->r_bg > base_bg ? decoder->r_bg : base_bg;
                        if (w->prior_count > 0u && w->current_count > 0u) {
                            int32_t pc = w->prior_min_clean < INT32_MAX ? w->prior_min_clean : w->prior_min_lo;
                            int32_t cc = w->cur_min_clean < INT32_MAX ? w->cur_min_clean : w->cur_min_lo;
                            if (pc < INT32_MAX && cc < INT32_MAX) {
                                int32_t tf = (pc < cc ? pc : cc) - r_half;
                                if (tf > s_own_bg) s_own_bg = tf;
                            }
                        }
                    }
                    int32_t sq_own = (s_own_bg == base_bg)
                        ? sq : (s->q_lo - ir_mul_shr8(s_own_bg, sd));
                    int32_t sq_own_th = (s_own_bg == base_bg)
                        ? sq_th : ir_charge_threshold_opt(decoder, sd, s_own_bg, s->crossed_floating,
                                                          !decoder->receiving_byte);
                    if (sq_own > sq_own_th &&
                        !(q_net0 * 2 >= q_rem0 && sq_own <= sq_own_th + (sq_own_th >> 2))) {
                        break;
                    }
                } else if (sq > sq_th) {
                    break;
                }
                sum_net += sq_net;
                run_n++;
            }
            if (run_n >= 2u) {
                /* Require 1.5x on noisy/PWM START bits, 5/4 on clean idle START
                 * bits or noisy data bits, and 1.0x on clean in-byte split data
                 * bits (which already pay 2x the r_dark - r_lo offset across
                 * both halves of the split pulse). */
                int32_t req_sum = (run_n == 2u)
                    ? ((q_ri0 * 4 >= q_rem0 || (ir_effective_q_v(decoder) * 4 >= q_rem0 && !decoder->receiving_byte))
                           ? ((q_rem0 * 3) / 2)
                           : ((decoder->receiving_byte && ir_effective_q_v(decoder) * 4 < q_rem0)
                                  ? q_rem0
                                  : ((q_rem0 * PAIR_PROMOTE_NUM) / PAIR_PROMOTE_DEN)))
                    : ((q_rem0 * 13) / 8);
                if (sum_net >= req_sum) {
                    bool localized = (run_n == total_avail);
                    for (unsigned k = run_n; k < total_avail && k < run_n + 4u; ++k) {
                        const InfraredDelayedObservation *fl = &w->delayed[(idx + k) & LOOKAHEAD_MASK];
                        int32_t fd = ir_delayed_d_hi(fl);
                        /* Measure flank against the SAME baseline base_bg so a monotonic
                         * ramp stepping up across a block boundary never fakes a dark flank. */
                        int32_t fq = (k < w->ready_count && fl->preceding_r_bg == base_bg)
                            ? fl->q_excess : (fl->q_lo - ir_mul_shr8(base_bg, fd));
                        int32_t fq_net = fq - (r_half ? ir_mul_shr8(r_half, fd) : 0);
                        if (fq_net * 4 < sum_net) {
                            localized = true;
                            break;
                        }
                        if ((uint32_t)(fl->end_cycle - run_start) > INFRARED_MAX_PULSE_CYCLES + 240u) {
                            break;
                        }
                    }
                    promoted = localized;
                }
            }
        }
    }

    bool was_receiving = decoder->receiving_byte;
    const InfraredDelayedObservation *prev = &w->delayed[(idx - 1u) & LOOKAHEAD_MASK];
    bool prev_stalled = !was_receiving && prev->duration > 0u &&
                        prev->end_cycle == w->processed_cycle &&
                        prev->r_hi == prev->r_dark &&
                        ir_mul_shr8(prev->r_hi - prev->preceding_r_bg, ir_delayed_d_hi(prev)) > q_th * 2;
    w->delayed_head = (uint8_t)((idx + 1u) & LOOKAHEAD_MASK);
    w->ready_count--;
    bool res = decode_observation(decoder, cur, q_th, promoted, byte);
    if (!was_receiving && decoder->receiving_byte && prev_stalled) {
        decoder->framer.start_stalled = true;
    }
    return res;
}

static bool __attribute__((noinline)) INFRARED_FAST_CODE
drain_quiet_batch(InfraredDecoder *decoder, InfraredDecodedByte *byte)
{
    IrWindow *w = &decoder->win;
    bool receiving = decoder->receiving_byte;
    uint32_t stop_end = receiving
        ? (decoder->framer.start_latest + 9u * IR_MAXIMUM_BIT_CYCLES + INFRARED_RELEASE_LEAD_CYCLES)
        : 0u;
    bool closed_hyps = false;
    bool no_pwm = (decoder->r_i_allow == 0 && decoder->r_i_guard == 0);
    int32_t r_bg = decoder->r_bg;
    /* The floating-reading thresholds are read only for floating readings. They are
     * fixed at the start and after each closed noise window (the only point where a
     * commit changes their inputs), so computing them on first use is exact. */
    int32_t q_th_flt = 0, q_th_flt_q4 = 0;
    bool flt_stale = no_pwm;
    bool flt_start = !receiving;
#define DRAIN_FLT_THRESHOLDS()                                                              \
    do {                                                                                    \
        if (flt_stale) {                                                                    \
            flt_stale = false;                                                              \
            q_th_flt = decoder->min_gap < 7u                                                \
                ? ir_charge_threshold_fast_flt(decoder, r_bg, flt_start)                    \
                : ir_charge_threshold_at(decoder, 240, r_bg, true, flt_start);              \
            q_th_flt_q4 = q_th_flt >> 2;                                                    \
            int32_t q_poll_1cyc = (ir_crossing_rate_at(decoder, r_bg, true) >> 8) + 33;      \
            if (q_poll_1cyc > q_th_flt_q4) q_th_flt_q4 = q_poll_1cyc;                       \
        }                                                                                   \
    } while (0)
    if (IR_DECODER_REFERENCE) DRAIN_FLT_THRESHOLDS();
    /* Every long quiet reading records a quiet bound and only the last one stands, so
     * it is recorded once: before an emit, which resets the framer, and at the end. */
    uint32_t qb_release = 0u, qb_crossing = 0u;
    uint16_t qb_dur = 0u;
#define DRAIN_RECORD_QUIET_BOUND(rel, cross, d)                                             \
    do {                                                                                    \
        if (IR_DECODER_REFERENCE) record_quiet_bound(decoder, (rel), (cross), (d));        \
        else { qb_release = (rel); qb_crossing = (cross); qb_dur = (d); }                   \
    } while (0)
#define DRAIN_FLUSH_QUIET_BOUND()                                                           \
    do {                                                                                    \
        if (!IR_DECODER_REFERENCE && qb_dur) {                                              \
            record_quiet_bound(decoder, qb_release, qb_crossing, qb_dur);                   \
            qb_dur = 0u;                                                                    \
        }                                                                                   \
    } while (0)
    unsigned head = w->delayed_head;
    unsigned ready = w->ready_count;
    unsigned drained = 0u;
    int32_t q_th_pulled = -1;

    /* Tight zero-call fast path for quiet floating daylight runs (receiving or
     * idle-in-cooldown): avoids per-sample branch/call overhead while keeping
     * identical semantics by falling through on any edge or pulse candidate. */
    if (__builtin_expect(no_pwm && ready > 0u, 1)) {
        if (receiving) {
            while (ready > 0u) {
                const InfraredDelayedObservation *cur = &w->delayed[head];
                if (!cur->crossed_floating) break;
                DRAIN_FLT_THRESHOLDS();
                if (cur->preceding_r_bg != r_bg || cur->q_excess >= q_th_flt_q4) {
                    break;
                }
                uint16_t dur = cur->duration;
                uint32_t release = cur->end_cycle - dur;
                if (__builtin_expect(dur >= INFRARED_MIN_PULSE_CYCLES || ir_later(release, stop_end), 0)) {
                    break;
                }
                if (!closed_hyps) {
                    reset_quiet_window(decoder);
                    ir_framer_close_bits(decoder);
                    closed_hyps = true;
                }
                head = (head + 1u) & LOOKAHEAD_MASK;
                ready--;
                drained++;
            }
        } else if (w->qw_cooldown && !w->fast_noise_pending) {
            uint32_t next_cyc = w->qw_next_cycle;
            while (ready > 0u) {
                const InfraredDelayedObservation *cur = &w->delayed[head];
                if (!cur->crossed_floating) break;
                DRAIN_FLT_THRESHOLDS();
                if (cur->preceding_r_bg != r_bg || cur->q_excess >= q_th_flt_q4) {
                    break;
                }
                uint16_t dur = cur->duration;
                uint32_t release = cur->end_cycle - dur;
                if (__builtin_expect(dur >= INFRARED_MIN_PULSE_CYCLES || !ir_earlier(release, next_cyc), 0)) {
                    break;
                }
                head = (head + 1u) & LOOKAHEAD_MASK;
                ready--;
                drained++;
            }
        }
    }

    while (ready > 0u) {
        InfraredDelayedObservation *cur = &w->delayed[head];
        bool same_bg = (cur->preceding_r_bg == r_bg);
        bool flt_const = no_pwm && cur->crossed_floating;
        if (flt_const) DRAIN_FLT_THRESHOLDS();
        if (!__builtin_expect(flt_const && same_bg && cur->q_excess < q_th_flt_q4, 1)) {
            if (!same_bg) {
                /* Only skip dark/tiny-excess floating samples across baseline step-downs
                 * strictly below 25% of IR_MIN_CHARGE_THRESHOLD. */
                if (!flt_const || cur->q_excess >= IR_MIN_CHARGE_THRESHOLD / 4) break;
            } else if (cur->q_excess > 0) {
                int32_t cur_d = ir_delayed_d_hi(cur);
                int32_t q_th;
                if (flt_const) {
                    q_th = q_th_flt;
                } else if (no_pwm && !cur->crossed_floating) {
                    /* Without PWM light a pulled reading's threshold depends on no
                     * per-reading value, so compute it once per pass. */
                    if (q_th_pulled < 0) {
                        q_th_pulled = ir_charge_threshold_at(decoder, cur_d, r_bg, false, !receiving);
                    }
                    q_th = q_th_pulled;
                } else {
                    q_th = ir_charge_threshold_at(decoder, cur_d, r_bg, cur->crossed_floating, !receiving);
                }
                if (cur->q_excess > q_th) break;
                if (cur->q_excess * 4 >= q_th) {
                    if (!flt_const || ready <= 1u) break;
                    const InfraredDelayedObservation *nx = &w->delayed[(head + 1u) & LOOKAHEAD_MASK];
                    if (nx->preceding_r_bg != r_bg || !nx->crossed_floating) break;
                    int32_t pair_req = (receiving && ir_effective_q_v(decoder) * 4 < q_th)
                        ? q_th : ((q_th * PAIR_PROMOTE_NUM + PAIR_PROMOTE_DEN - 1) / PAIR_PROMOTE_DEN);
                    if (cur_d > 160) {
                        /* Exact algebraic equivalent of drain_one_slow for floating d > 160
                         * with r_i == 0: run_n <= 2 and q_th == q_th_flt is constant. */
                        if (cur->q_excess + nx->q_excess >= pair_req) break;
                    } else if (nx->q_excess * 4 >= q_th) {
                        if (ready <= 2u || cur->q_excess + nx->q_excess >= pair_req) {
                            break;
                        }
                        const InfraredDelayedObservation *nx2 = &w->delayed[(head + 2u) & LOOKAHEAD_MASK];
                        if (nx2->preceding_r_bg != r_bg || !nx2->crossed_floating || nx2->q_excess > 0) {
                            break;
                        }
                    }
                }
            }
        }
        uint32_t crossing = cur->end_cycle;
        uint16_t dur = cur->duration;
        uint32_t release = crossing - dur;
        head = (head + 1u) & LOOKAHEAD_MASK;
        ready--;
        drained++;
        if (receiving) {
            if (!closed_hyps) {
                reset_quiet_window(decoder);
                ir_framer_close_bits(decoder);
                closed_hyps = true;
            }
            if (__builtin_expect(dur >= INFRARED_MIN_PULSE_CYCLES, 0)) {
                DRAIN_RECORD_QUIET_BOUND(release, crossing, dur);
            }
            if (__builtin_expect(ir_later(release, stop_end), 0)) {
                w->delayed_head = (uint8_t)head;
                w->ready_count = (uint8_t)ready;
                w->processed_cycle = crossing;
                w->quiet_d_est = (uint16_t)ir_delayed_d_hi(cur);
                decoder->framer.consecutive_lit = 0;
                DRAIN_FLUSH_QUIET_BOUND();
                return ir_framer_emit(decoder, ir_framer_select_best(decoder),
                                      crossing, cur->crossed_floating, byte);
            }
        } else {
            if (same_bg) {
                if (__builtin_expect(!w->qw_cooldown || w->fast_noise_pending ||
                                     !ir_earlier(release, w->qw_next_cycle), 0)) {
                    track_quiet_noise(decoder, cur, release);
                    if (w->qw_samples == 0u) {
                        no_pwm = (decoder->r_i_allow == 0 && decoder->r_i_guard == 0);
                        if (no_pwm) {
                            flt_stale = true;
                            flt_start = true;
                            if (IR_DECODER_REFERENCE) DRAIN_FLT_THRESHOLDS();
                        }
                    }
                }
            } else {
                reset_quiet_window(decoder);
            }
            if (__builtin_expect(dur >= INFRARED_MIN_PULSE_CYCLES, 0)) {
                DRAIN_RECORD_QUIET_BOUND(release, crossing, dur);
            }
        }
    }
    DRAIN_FLUSH_QUIET_BOUND();
#undef DRAIN_FLT_THRESHOLDS
#undef DRAIN_RECORD_QUIET_BOUND
#undef DRAIN_FLUSH_QUIET_BOUND
    if (drained > 0u) {
        const InfraredDelayedObservation *last = &w->delayed[(head - 1u) & LOOKAHEAD_MASK];
        w->delayed_head = (uint8_t)head;
        w->ready_count = (uint8_t)ready;
        w->processed_cycle = last->end_cycle;
        w->quiet_d_est = (uint16_t)ir_delayed_d_hi(last);
        decoder->framer.consecutive_lit = 0;
    }
    return false;
}

static unsigned __attribute__((noinline)) INFRARED_FAST_CODE
enqueue_floating_batch(InfraredDecoder *decoder, const InfraredObservation *obs, unsigned count,
                       bool *rotate_out, uint32_t *rot_release_out)
{
    IrWindow *w = &decoder->win;
    uint8_t min_g = decoder->min_gap;
    if (__builtin_expect(min_g < 2u || min_g > 4u || count == 0u, 0)) return 0u;
    unsigned cur_cnt = w->current_count;
    unsigned max_cur = (INFRARED_LOOKAHEAD_OBSERVATIONS - 2u) > w->prior_count
        ? (INFRARED_LOOKAHEAD_OBSERVATIONS - 2u) - w->prior_count : 0u;
    if (cur_cnt >= max_cur) return 0u;

    unsigned avail = max_cur - cur_cnt;
    unsigned tail = ((unsigned)w->delayed_head + w->prior_count + cur_cnt) & LOOKAHEAD_MASK;
    unsigned to_wrap = INFRARED_LOOKAHEAD_OBSERVATIONS - tail;
    unsigned limit = count < avail ? count : avail;
    if (limit > to_wrap) limit = to_wrap;

    uint32_t bstart = cur_cnt ? w->block_start : (obs[0].end_cycle - obs[0].duration);
    uint32_t b_end = bstart + IR_LOOKAHEAD_BLOCK_CYCLES;
    const InfraredObservation *o = obs;
    const InfraredObservation *end_o = obs + limit;
    InfraredDelayedObservation *dst = &w->delayed[tail];
    const uint32_t *lut = IR_R_SCALE_DIV;
    uint32_t max_d_hi = 0u, min_d_hi = 1024u, max_d_dark = 0u, max2_d_dark = 0u;
    bool need_rotate = false;
    uint32_t rot_release = 0u;

    /* Single-pass zero-LUT enqueue: defer per-sample r_lo/r_dark/r_hi LUT
     * lookups by saving gap in dst->r_lo so quiet daylight blocks retire in O(1)
     * in resolve_prior_block() without ever materializing per-sample rates. */
    for (; o < end_o; ++o, ++dst) {
        uint16_t dur = o->duration;
        uint8_t gap = o->sample_gap_cycles;
        if (__builtin_expect((o->flags | o->floating_cycles) != 0u ||
                             (uint32_t)(dur - 12u) >= (uint32_t)(IR_R_SCALE_DIV_LEN - 12u) ||
                             (uint32_t)(gap - min_g) > 2u, 0)) {
            break;
        }
        uint32_t end_c = o->end_cycle;
        uint32_t release = end_c - dur;
        if ((int32_t)(release - b_end) >= 0) {
            need_rotate = true;
            rot_release = release;
            break;
        }
        uint32_t d_hi = (uint32_t)dur - IR_TRAIL_CYCLES;
        uint32_t d_dark = d_hi - (gap >> 1);
        dst->end_cycle = end_c;
        dst->duration = dur;
        dst->flags = 0u;
        dst->crossed_floating = true;
        dst->q_lo = IR_Q_SCALE;
        dst->r_lo = (int32_t)gap;
        if (d_hi > max_d_hi) max_d_hi = d_hi;
        if (d_hi < min_d_hi) min_d_hi = d_hi;
        if (d_dark > max_d_dark) { max2_d_dark = max_d_dark; max_d_dark = d_dark; }
        else if (d_dark > max2_d_dark) { max2_d_dark = d_dark; }
    }

    unsigned n = (unsigned)(o - obs);
    if (n > 0u) {
        if (cur_cnt == 0u) {
            w->cur_lazy_lut = true;
        } else if (!w->cur_lazy_lut) {
            materialize_lazy_lut(w, tail, n);
        }
        w->current_count = (uint8_t)(cur_cnt + n);
        w->block_start = bstart;
        w->previous_end = obs[n - 1u].end_cycle;
        int32_t b_min_lo = (int32_t)lut[max_d_hi];
        int32_t b_max_lo = (int32_t)lut[min_d_hi];
        int32_t b_min_dark = (int32_t)lut[max_d_dark];
        if (b_min_lo < w->cur_min_lo) w->cur_min_lo = b_min_lo;
        if (b_max_lo > w->cur_max_lo) w->cur_max_lo = b_max_lo;
        if (b_min_dark < w->cur_min_dark) { w->cur_min2_dark = w->cur_min_dark; w->cur_min_dark = b_min_dark; }
        else if (b_min_dark < w->cur_min2_dark) { w->cur_min2_dark = b_min_dark; }
        if (max2_d_dark > 0u) {
            int32_t b2 = (int32_t)lut[max2_d_dark];
            if (b2 < w->cur_min_dark) { w->cur_min2_dark = w->cur_min_dark; w->cur_min_dark = b2; }
            else if (b2 < w->cur_min2_dark) { w->cur_min2_dark = b2; }
        }
        if (b_min_dark < w->cur_min_clean) w->cur_min_clean = b_min_dark;
        if ((int32_t)max_d_hi > w->cur_max_d) { w->cur_max_d = (int32_t)max_d_hi; w->cur_max_d_floating = true; }
        if (min_d_hi < w->cur_min_d_hi) w->cur_min_d_hi = (uint16_t)min_d_hi;
        if (!w->cur_has_sat) {
            int32_t qx = IR_Q_SCALE - ir_mul_shr8(decoder->r_bg, (int32_t)min_d_hi);
            if (ir_is_saturated_charge(qx, (int32_t)min_d_hi, true)) w->cur_has_sat = true;
        }
    }
    *rotate_out = need_rotate && w->current_count > 0u;
    *rot_release_out = rot_release;
    return n;
}

/* Enqueue a run of plain readings into the current block: exactly what the
 * general path in infrared_decoder_consume() does for each, with its per-reading
 * branching hoisted. It stops at anything that path treats specially: flags, an
 * out-of-range duration, a lazy floating block, or a block boundary. */
static unsigned __attribute__((noinline)) INFRARED_FAST_CODE
enqueue_plain_batch(InfraredDecoder *decoder, const InfraredObservation *obs, unsigned count)
{
    IrWindow *w = &decoder->win;
    if (!w->current_count || w->cur_lazy_lut || w->ready_count) return 0u;
    uint8_t clean_gap_max = decoder->min_gap ? (uint8_t)(decoder->min_gap + 2u) : 5u;
    unsigned n = 0u;
    for (; n < count; ++n) {
        const InfraredObservation *o = &obs[n];
        uint16_t dur = o->duration;
        if (o->flags || (uint32_t)(dur - 1u) >= INFRARED_MAX_OBSERVATION_CYCLES) break;
        uint32_t end_c = o->end_cycle;
        uint32_t release = end_c - dur;
        unsigned queued = (unsigned)w->prior_count + w->current_count;
        if ((uint32_t)(release - w->block_start) >= IR_LOOKAHEAD_BLOCK_CYCLES ||
            queued >= INFRARED_LOOKAHEAD_OBSERVATIONS - 2u) {
            break;
        }

        uint16_t flt = o->floating_cycles;
        if (__builtin_expect(flt > 0u && (!decoder->floating_minimum || flt < decoder->floating_minimum), 0)) {
            decoder->floating_minimum = flt;
        }
        uint8_t gap = o->sample_gap_cycles;
        if (__builtin_expect(gap >= 2u && (!decoder->min_gap || gap < decoder->min_gap), 0)) {
            decoder->min_gap = gap;
            clean_gap_max = (uint8_t)(gap + 2u);
        }
        IrObsMetrics m = ir_obs_to_charge_rate(decoder, o);
        w->previous_end = end_c;

        unsigned tail = ((unsigned)w->delayed_head + w->prior_count + w->current_count) & LOOKAHEAD_MASK;
        InfraredDelayedObservation *dst = &w->delayed[tail];
        dst->end_cycle = end_c;
        dst->duration = dur;
        dst->flags = 0u;
        dst->crossed_floating = m.crossed_floating;
        dst->q_lo = m.q_lo;
        dst->r_lo = m.r_lo;
        dst->r_dark = m.r_dark;
        dst->r_hi = m.r_hi;

        w->current_count++;
        if (m.r_lo < w->cur_min_lo) w->cur_min_lo = m.r_lo;
        if (m.r_dark < w->cur_min_dark) { w->cur_min2_dark = w->cur_min_dark; w->cur_min_dark = m.r_dark; }
        else if (m.r_dark < w->cur_min2_dark) { w->cur_min2_dark = m.r_dark; }
        if ((gap <= clean_gap_max || m.deadzone) && m.r_dark < w->cur_min_clean) {
            w->cur_min_clean = m.r_dark;
        }
        if (m.r_lo > w->cur_max_lo) w->cur_max_lo = m.r_lo;
        if (m.d_hi > w->cur_max_d) { w->cur_max_d = m.d_hi; w->cur_max_d_floating = m.crossed_floating; }
        if (m.p_hi > w->cur_max_p) w->cur_max_p = m.p_hi;
        if (!w->cur_has_sat) {
            int32_t qx = m.q_lo - ir_mul_shr8(decoder->r_bg, m.d_hi);
            if (ir_is_saturated_charge(qx, m.d_hi, m.crossed_floating)) w->cur_has_sat = true;
        }
    }
    return n;
}

bool INFRARED_FAST_CODE infrared_decoder_consume(InfraredDecoder *decoder,
                                                 const InfraredObservation *observations,
                                                 unsigned count, unsigned *consumed,
                                                 InfraredDecodedByte *byte)
{
    IrWindow *w = &decoder->win;
    unsigned index = 0;
    bool all_fast_floating = count > 0u;

    while (index < count || w->ready_count) {
        if (w->ready_count) {
            if (__builtin_expect(decoder->pulse.state == IR_RX_IDLE &&
                                 !decoder->pulse.hold_non_irda, 1)) {
                if (drain_quiet_batch(decoder, byte)) {
                    w->last_batch_fast_floating = all_fast_floating && index > 0u;
                    *consumed = index;
                    return true;
                }
                if (w->ready_count == 0u) continue;
            }
            if (drain_one_slow(decoder, byte)) {
                w->last_batch_fast_floating = all_fast_floating && index > 0u;
                *consumed = index;
                return true;
            }
            continue;
        }

        if (__builtin_expect(decoder->background_ready && !decoder->direct_pulled &&
                             (observations[index].flags | observations[index].floating_cycles) == 0u &&
                             (uint32_t)(observations[index].duration - 12u) <
                                 (uint32_t)(IR_R_SCALE_DIV_LEN - 12u), 0)) {
            bool need_rotate = false;
            uint32_t rot_release = 0u;
            unsigned n_fast = enqueue_floating_batch(decoder, observations + index, count - index,
                                                     &need_rotate, &rot_release);
            if (need_rotate) rotate_blocks(decoder, rot_release);
            if (n_fast > 0u || w->ready_count) {
                index += n_fast;
                continue;
            }
        }

        all_fast_floating = false;
        if (__builtin_expect(decoder->background_ready, 1)) {
            unsigned n_plain = enqueue_plain_batch(decoder, observations + index, count - index);
            if (n_plain > 0u) {
                index += n_plain;
                continue;
            }
        }
        const InfraredObservation *obs = &observations[index++];
        uint8_t flags = obs->flags;

        if (__builtin_expect(flags != 0u, 0)) {
            if (flags & INFRARED_ERROR_ACQUISITION_GAP) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_ACQUISITION_GAP, byte);
            }
            if (flags & INFRARED_ERROR_OVERRUN) {
                *consumed = index;
                return reject(decoder, obs->end_cycle, INFRARED_ERROR_OVERRUN, byte);
            }
            if (flags & INFRARED_OBSERVATION_RECONFIGURE) {
                /* Stop at the reconfigure boundary so the caller calls
                 * infrared_decoder_set_window() before any post-reconfigure
                 * observations are classified. */
                if (index > 1u) {
                    *consumed = index - 1u;
                    return false;
                }
                decoder->floating_minimum = 0;
                decoder->framer.framing_errors = 0;
                reset_for_reacquire(decoder);
                if (flags & INFRARED_OBSERVATION_REARM) {
                    infrared_decoder_rearm(decoder);
                    w->rearm_noise_holdoff = true;
                    w->rearm_noise_until = obs->end_cycle + 36000u;
                }
                w->previous_end = obs->end_cycle;
                *consumed = index;
                return false;
            }
            if (flags & INFRARED_OBSERVATION_REARM) {
                infrared_decoder_rearm(decoder);
                w->rearm_noise_holdoff = true;
                w->rearm_noise_until = obs->end_cycle + 36000u;
            }
        }

        uint16_t dur = obs->duration;
        if (__builtin_expect((uint32_t)(dur - 1u) >= INFRARED_MAX_OBSERVATION_CYCLES, 0)) {
            *consumed = index;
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

        IrObsMetrics m = ir_obs_to_charge_rate(decoder, obs);
        uint32_t end_c = obs->end_cycle;
        w->previous_end = end_c;

        if (__builtin_expect(!decoder->background_ready, 0)) {
            acquire_background(decoder, obs, &m);
            continue;
        }

        uint32_t release = end_c - dur;
        unsigned queued = (unsigned)w->prior_count + w->current_count;
        if (w->current_count &&
            ((uint32_t)(release - w->block_start) >= IR_LOOKAHEAD_BLOCK_CYCLES ||
             queued >= INFRARED_LOOKAHEAD_OBSERVATIONS - 2u)) {
            rotate_blocks(decoder, release);
        }
        if (__builtin_expect((unsigned)w->ready_count + w->prior_count + w->current_count >=
                             INFRARED_LOOKAHEAD_OBSERVATIONS - 1u, 0)) {
            uint32_t cur_span = w->current_count ? (w->previous_end - w->block_start) : 0u;
            resolve_prior_block(decoder, cur_span);
        }

        if (w->cur_lazy_lut && w->current_count > 0u) {
            unsigned cur_head = ((unsigned)w->delayed_head + w->ready_count + w->prior_count) & LOOKAHEAD_MASK;
            materialize_lazy_lut(w, cur_head, w->current_count);
            w->cur_lazy_lut = false;
        }
        unsigned tail = ((unsigned)w->delayed_head + w->ready_count + w->prior_count + w->current_count) &
                        LOOKAHEAD_MASK;
        InfraredDelayedObservation *dst = &w->delayed[tail];
        dst->end_cycle = end_c;
        dst->duration = dur;
        dst->flags = flags;
        dst->crossed_floating = m.crossed_floating;
        dst->q_lo = m.q_lo;
        dst->r_lo = m.r_lo;
        dst->r_dark = m.r_dark;
        dst->r_hi = m.r_hi;

        if (w->current_count == 0u) w->block_start = release;
        w->current_count++;
        if (m.r_lo < w->cur_min_lo) w->cur_min_lo = m.r_lo;
        if (m.r_dark < w->cur_min_dark) { w->cur_min2_dark = w->cur_min_dark; w->cur_min_dark = m.r_dark; }
        else if (m.r_dark < w->cur_min2_dark) { w->cur_min2_dark = m.r_dark; }
        uint8_t clean_gap_max = decoder->min_gap ? (uint8_t)(decoder->min_gap + 2u) : 5u;
        if ((gap <= clean_gap_max || m.deadzone) && m.r_dark < w->cur_min_clean) {
            w->cur_min_clean = m.r_dark;
        }
        if (m.r_lo > w->cur_max_lo) w->cur_max_lo = m.r_lo;
        if (m.d_hi > w->cur_max_d) { w->cur_max_d = m.d_hi; w->cur_max_d_floating = m.crossed_floating; }
        if (m.p_hi > w->cur_max_p) w->cur_max_p = m.p_hi;
        if (!w->cur_has_sat) {
            int32_t qx = m.q_lo - ir_mul_shr8(decoder->r_bg, m.d_hi);
            if (ir_is_saturated_charge(qx, m.d_hi, m.crossed_floating)) w->cur_has_sat = true;
        }
    }

    w->last_batch_fast_floating = all_fast_floating && index > 0u;
    *consumed = index;
    return false;
}
