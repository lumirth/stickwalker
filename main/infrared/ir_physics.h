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
    IR_MAX_R_PD = IR_R_SCALE / 20,
    /* Lowest noise floor: ~2% of the trip charge, below which a weak split
     * pulse's halves on a low-trip direct-pulled pad would be noise. */
    IR_MIN_CHARGE_THRESHOLD = 1344
};

/* One reading as charge and time. The crossing happened somewhere inside the
 * poll gap before the recorded end. "mid" places it at the middle of the gap,
 * where the error is at most half the gap either way; the reading's rate lies
 * between q_lo / d_hi (latest crossing) and q_hi / d_lo (earliest). */
typedef struct {
    int32_t d;        /* mid-poll duration, cycles */
    int32_t q;        /* photocharge at the mid-poll crossing */
    int32_t d_hi, d_lo;
    int32_t q_lo, q_hi;
    int32_t gap;
    bool crossed_floating;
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
ir_effective_q_v(const InfraredDecoder *decoder)
{
    return decoder->q_v_allow;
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

static inline __attribute__((always_inline)) IrObsMetrics
ir_obs_to_charge_rate(const InfraredDecoder *decoder, const InfraredObservation *obs)
{
    int32_t d_hi = (int32_t)obs->duration - IR_TRAIL_CYCLES;
    if (d_hi < 6) d_hi = 6;
    int32_t gap = (int32_t)obs->sample_gap_cycles;
    if (gap < 2) gap = 2;
    int32_t half = gap >> 1;
    int32_t d_lo = d_hi - gap;
    if (d_lo < 3) d_lo = 3;
    int32_t d_mid = d_hi - half;
    if (d_mid < 3) d_mid = 3;

    if (!decoder->direct_pulled && obs->floating_cycles == 0u) {
        return (IrObsMetrics){ .d = d_mid, .q = IR_Q_SCALE, .d_hi = d_hi, .d_lo = d_lo,
                               .q_lo = IR_Q_SCALE, .q_hi = IR_Q_SCALE,
                               .gap = gap, .crossed_floating = true };
    }
    int32_t p_hi = d_hi;
    if (!decoder->direct_pulled) {
        int32_t f = (int32_t)obs->floating_cycles;
        p_hi = d_hi > f ? d_hi - f : 0;
    }
    int32_t p_mid = p_hi > half ? p_hi - half : 0;
    int32_t p_lo = p_hi > gap ? p_hi - gap : 0;
    int32_t r_pd = decoder->r_pd;
    int32_t q_lo, q_mid, q_hi;
    if (__builtin_expect((uint32_t)p_hi < 2048u, 1)) {
        uint32_t rpu = (uint32_t)r_pd;
        q_lo = IR_Q_SCALE - (int32_t)((rpu * (uint32_t)p_hi) >> 8);
        q_mid = IR_Q_SCALE - (int32_t)((rpu * (uint32_t)p_mid) >> 8);
        q_hi = IR_Q_SCALE - (int32_t)((rpu * (uint32_t)p_lo) >> 8);
    } else {
        q_lo = IR_Q_SCALE - (int32_t)(((int64_t)r_pd * p_hi) >> 8);
        q_mid = IR_Q_SCALE - (int32_t)(((int64_t)r_pd * p_mid) >> 8);
        q_hi = IR_Q_SCALE - (int32_t)(((int64_t)r_pd * p_lo) >> 8);
    }
    if (q_lo < -(1 << 22)) q_lo = -(1 << 22);
    if (q_mid < -(1 << 22)) q_mid = -(1 << 22);
    if (q_hi < -(1 << 22)) q_hi = -(1 << 22);
    return (IrObsMetrics){ .d = d_mid, .q = q_mid, .d_hi = d_hi, .d_lo = d_lo,
                           .q_lo = q_lo, .q_hi = q_hi, .gap = gap, .crossed_floating = false };
}

void ir_sort_i32(int32_t *a, unsigned n);
void ir_calibrate_r_pd(InfraredDecoder *decoder,
                       const InfraredObservation *observations, unsigned count);
bool ir_refine_provisional_r_pd(InfraredDecoder *decoder, int32_t p_quiet, int32_t d_quiet);

#endif
