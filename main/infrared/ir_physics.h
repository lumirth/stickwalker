#ifndef STICKWALKER_IR_PHYSICS_H
#define STICKWALKER_IR_PHYSICS_H

#include "infrared_decoder.h"

enum {
    IR_Q_SCALE = 65536,          /* 1.0 normalized trip charge (VDD -> V_trip) */
    IR_R_SCALE = 16777216,       /* Q_SCALE * 256: normalized rate (1/cycle) */
    IR_TRAIL_CYCLES = 4,
    IR_NOMINAL_BIT_CYCLES = 2083,
    IR_MINIMUM_BIT_CYCLES = 2050, /* -1.6% baud skew */
    IR_MAXIMUM_BIT_CYCLES = 2117, /* +1.6% baud skew */
    IR_LOOKAHEAD_BLOCK_CYCLES = 2083,
    IR_NOMINAL_INPUT_VARIATION = 4,
    IR_MAX_STRETCHED_PULSE_CYCLES = 1450,
    IR_MAX_FLAT_PULSE_CYCLES = 1250,
    IR_MIN_R_PD = IR_R_SCALE / 1800,
    IR_MAX_R_PD = IR_R_SCALE / 20
};

typedef struct {
    int32_t d_hi;
    int32_t p_hi;
    int32_t q_lo;
    int32_t r_lo;
    int32_t r_dark;
    int32_t r_hi;
    bool crossed_floating;
    bool deadzone;
} IrObsMetrics;

enum {
    IR_R_SCALE_DIV_LEN = 640
};

extern const uint32_t IR_R_SCALE_DIV[IR_R_SCALE_DIV_LEN];

static inline int32_t ir_clamp_i32(int32_t v, int32_t lo, int32_t hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline __attribute__((always_inline)) int32_t ir_r_scale_div(int32_t d)
{
    if (__builtin_expect((uint32_t)d < (uint32_t)IR_R_SCALE_DIV_LEN, 1)) {
        return (int32_t)IR_R_SCALE_DIV[(uint32_t)d];
    }
    return IR_R_SCALE / d;
}

static inline __attribute__((always_inline)) int32_t ir_div_shl8(int32_t num, int32_t den)
{
    return (num * 256) / den;
}

static inline __attribute__((always_inline)) int32_t ir_mul_shr8(int32_t a, int32_t b)
{
    if (__builtin_expect(a > -(1 << 20) && a < (1 << 20) && b >= 0 && b < 2048, 1)) {
        return (a * b) >> 8;
    }
    return (int32_t)(((int64_t)a * b) >> 8);
}

static inline int32_t ir_abs_i32(int32_t v)
{
    return v < 0 ? -v : v;
}

static inline __attribute__((always_inline)) int32_t
ir_delayed_d_hi(const InfraredDelayedObservation *s)
{
    int32_t d = (int32_t)s->duration - IR_TRAIL_CYCLES;
    return d > 6 ? d : 6;
}

static inline __attribute__((always_inline)) int32_t
ir_crossing_rate_at(const InfraredDecoder *decoder, int32_t r_bg_eff, bool crossed_floating)
{
    int32_t r_amb = r_bg_eff > 0 ? r_bg_eff : 0;
    int32_t r_cross = crossed_floating ? r_amb : (decoder->r_pd + r_amb);
    if (r_cross < IR_R_SCALE / 2000) r_cross = IR_R_SCALE / 2000;
    return r_cross;
}

static inline __attribute__((always_inline)) int32_t
ir_crossing_rate(const InfraredDecoder *decoder, bool crossed_floating)
{
    return ir_crossing_rate_at(decoder, decoder->r_bg, crossed_floating);
}

static inline __attribute__((always_inline)) bool
ir_is_saturated_charge(int32_t q_excess, int32_t d_hi, bool crossed_floating)
{
    return q_excess >= (IR_Q_SCALE * 5) / 6 ||
           (d_hi <= 240 && q_excess >= (IR_Q_SCALE * 3) / 4) ||
           (crossed_floating && d_hi <= 100 && q_excess >= IR_Q_SCALE / 2);
}

static inline __attribute__((always_inline)) int32_t
ir_poll_box_charge(const InfraredDecoder *decoder, bool crossed_floating)
{
    int32_t r_cross = ir_crossing_rate(decoder, crossed_floating);
    uint32_t min_g = decoder->min_gap >= 2u ? decoder->min_gap : 3u;
    uint32_t half_box = (min_g + 1u) >> 1;
    if (half_box > 2u) half_box = 2u;
    return (int32_t)(((int64_t)r_cross * (int64_t)half_box) >> 8);
}

static inline __attribute__((always_inline)) int32_t
ir_charge_threshold_at(const InfraredDecoder *decoder, int32_t d_hi,
                       int32_t r_bg_eff, bool crossed_floating, bool start_bit)
{
    int32_t r_cross = ir_crossing_rate_at(decoder, r_bg_eff, crossed_floating);
    int32_t r_eff_i = (decoder->r_i_allow >> 1) + (decoder->r_i_allow >> 3) + decoder->r_i_guard;
    if (crossed_floating && !decoder->cal_floating &&
        decoder->noise_d_ref == decoder->cal_d_ref) {
        r_eff_i += (decoder->r_i_allow >> 3);
    }
    int32_t q_v_base = decoder->q_v_allow;
    if (!crossed_floating && !decoder->cal_floating && q_v_base > 0 &&
        decoder->win.quiet_d_est > 0u && decoder->win.quiet_d_est < decoder->noise_d_ref) {
        uint32_t ratio_q12 = ((uint32_t)decoder->win.quiet_d_est * decoder->noise_d_inv_q16) >> 4;
        int32_t scaled = (int32_t)(((uint32_t)q_v_base * ratio_q12) >> 12);
        int32_t floor_qv = (q_v_base * 3) >> 2;
        q_v_base = scaled > floor_qv ? scaled : floor_qv;
    }
    /* Extreme-value headroom: 1.56x on START (covers >5 sigma tails over 10s FAR
     * and cross-capture residual bootstrap) and 1.25x on grid-locked data bits. */
    int32_t q_v_eff = start_bit
        ? (q_v_base + (q_v_base >> 1) + (q_v_base >> 4))
        : (q_v_base + (q_v_base >> 2));
    int32_t q_noise = q_v_eff + (r_eff_i ? ir_mul_shr8(r_eff_i, d_hi) : 0);
    int32_t nom_q8 = start_bit
        ? (IR_NOMINAL_INPUT_VARIATION * 240)
        : (IR_NOMINAL_INPUT_VARIATION * 208);
    int32_t q_nom = __builtin_expect((uint32_t)r_cross < (1u << 21), 1)
        ? (int32_t)(((uint32_t)nom_q8 * (uint32_t)r_cross) >> 16)
        : (int32_t)(((int64_t)nom_q8 * r_cross) >> 16);
    if (!start_bit && !crossed_floating && decoder->min_gap > 4u) {
        int32_t q_off = (int32_t)(((int64_t)r_cross * (int64_t)((decoder->min_gap >> 1) - 2u)) >> 8);
        if (q_off > (q_nom >> 1)) q_off = q_nom >> 1;
        q_nom -= q_off;
    }
    int32_t thresh = q_noise + q_nom;
    /* Minimum physical comparator/rail noise floor (~2.0% of VDD-V_trip, ~35 mV
     * on nominal 1.75 V swing) so slow pads reject bipolar post-TX boost PFM spikes. */
    if (thresh < 1344) thresh = 1344;
    if (thresh > IR_Q_SCALE) thresh = IR_Q_SCALE;
    return thresh;
}

static inline __attribute__((always_inline)) int32_t
ir_charge_threshold(const InfraredDecoder *decoder, int32_t d_hi,
                    bool crossed_floating, bool start_bit)
{
    return ir_charge_threshold_at(decoder, d_hi, decoder->r_bg, crossed_floating, start_bit);
}

static inline void ir_set_noise_d_ref(InfraredDecoder *decoder, uint16_t d_ref)
{
    decoder->noise_d_ref = d_ref;
    decoder->noise_d_inv_q16 = d_ref
        ? ((1u << 16) + (uint32_t)d_ref / 2u) / (uint32_t)d_ref : 0u;
}

static inline __attribute__((always_inline)) IrObsMetrics
ir_obs_to_charge_rate(const InfraredDecoder *decoder, const InfraredObservation *obs)
{
    int32_t d_hi = (int32_t)obs->duration - IR_TRAIL_CYCLES;
    if (d_hi < 6) d_hi = 6;
    int32_t gap = (int32_t)obs->sample_gap_cycles;
    if (gap < 2) gap = 2;
    int32_t min_g = decoder->min_gap >= 2u ? (int32_t)decoder->min_gap : 3;
    int32_t dark_sub = gap <= min_g + 2 ? (gap >> 1) : gap;
    int32_t d_lo = d_hi - gap;
    if (d_lo < 3) d_lo = 3;
    int32_t d_dark = d_hi - dark_sub;
    if (d_dark < 3) d_dark = 3;

    bool crossed_floating = (!decoder->direct_pulled && obs->floating_cycles == 0u);
    if (crossed_floating) {
        int32_t r_lo = ir_r_scale_div(d_hi);
        int32_t r_dark = (d_dark == d_hi) ? r_lo : ir_r_scale_div(d_dark);
        int32_t r_hi = (d_lo == d_dark) ? r_dark : ir_r_scale_div(d_lo);
        return (IrObsMetrics){
            .d_hi = d_hi, .p_hi = 0, .q_lo = IR_Q_SCALE,
            .r_lo = r_lo, .r_dark = r_dark, .r_hi = r_hi,
            .crossed_floating = true, .deadzone = false
        };
    }

    int32_t p_hi, p_lo, p_dark;
    if (decoder->direct_pulled) {
        p_hi = d_hi;
        p_lo = d_lo;
        p_dark = d_dark;
    } else {
        int32_t f = (int32_t)obs->floating_cycles;
        p_hi = d_hi > f ? d_hi - f : 0;
        p_lo = p_hi > gap ? p_hi - gap : 0;
        p_dark = p_hi > dark_sub ? p_hi - dark_sub : 0;
    }
    bool deadzone = (!decoder->direct_pulled && p_lo == 0);

    int32_t r_pd = decoder->r_pd;
    int32_t q_lo, q_dark, q_hi;
    if (__builtin_expect((uint32_t)p_hi < 2048u, 1)) {
        uint32_t rpu = (uint32_t)r_pd;
        q_lo = IR_Q_SCALE - (int32_t)((rpu * (uint32_t)p_hi) >> 8);
        q_dark = IR_Q_SCALE - (int32_t)((rpu * (uint32_t)p_dark) >> 8);
        q_hi = IR_Q_SCALE - (int32_t)((rpu * (uint32_t)p_lo) >> 8);
    } else {
        q_lo = IR_Q_SCALE - (int32_t)(((int64_t)r_pd * p_hi) >> 8);
        q_dark = IR_Q_SCALE - (int32_t)(((int64_t)r_pd * p_dark) >> 8);
        q_hi = IR_Q_SCALE - (int32_t)(((int64_t)r_pd * p_lo) >> 8);
    }
    if (q_lo < -(1 << 22)) q_lo = -(1 << 22);
    if (q_dark < -(1 << 22)) q_dark = -(1 << 22);
    if (q_hi < -(1 << 22)) q_hi = -(1 << 22);
    int32_t r_lo = ir_div_shl8(q_lo, d_hi);
    int32_t r_dark = (d_dark == d_hi && q_dark == q_lo) ? r_lo : ir_div_shl8(q_dark, d_dark);
    int32_t r_hi = (d_lo == d_dark && q_hi == q_dark) ? r_dark : ir_div_shl8(q_hi, d_lo);
    if (r_dark < r_lo) r_dark = r_lo;
    if (r_hi < r_dark) r_hi = r_dark;

    return (IrObsMetrics){
        .d_hi = d_hi, .p_hi = p_hi, .q_lo = q_lo,
        .r_lo = r_lo, .r_dark = r_dark, .r_hi = r_hi,
        .crossed_floating = false, .deadzone = deadzone
    };
}

void ir_sort_i32(int32_t *a, unsigned n);
void ir_calibrate_r_pd(InfraredDecoder *decoder,
                       const InfraredObservation *observations, unsigned count);
bool ir_refine_provisional_r_pd(InfraredDecoder *decoder, int32_t p_quiet, int32_t d_quiet);
void ir_sync_telemetry_fields(InfraredDecoder *decoder, int32_t d_hi, bool crossed_floating);

#endif
