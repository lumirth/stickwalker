#ifndef STICKWALKER_IR_PHYSICS_H
#define STICKWALKER_IR_PHYSICS_H

#include "infrared_decoder.h"

enum {
    IR_Q_SCALE = 65536,          /* 1.0 normalized trip charge (VDD -> V_trip) */
    IR_R_SCALE = 16777216,       /* Q_SCALE * 256: normalized rate (1/cycle) */
    IR_TRAIL_CYCLES = 4,
    IR_NOMINAL_BIT_CYCLES = 2083,
    IR_NOMINAL_INPUT_VARIATION = 4,
    IR_MIN_R_PD = IR_R_SCALE / 1800,
    IR_MAX_R_PD = IR_R_SCALE / 20,
    /* Lowest noise floor: ~2% of the trip charge, below which a weak split
     * pulse's halves on a low-trip direct-pulled pad would be noise. */
    IR_MIN_CHARGE_THRESHOLD = 1344
};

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

static inline __attribute__((always_inline)) int32_t ir_mul_shr8(int32_t a, int32_t b)
{
    if (__builtin_expect(a > -(1 << 20) && a < (1 << 20) && b >= 0 && b < 2048, 1)) {
        return (a * b) >> 8;
    }
    return (int32_t)(((int64_t)a * b) >> 8);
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

void ir_sort_i32(int32_t *a, unsigned n);
void ir_calibrate_r_pd(InfraredDecoder *decoder,
                       const InfraredObservation *observations, unsigned count);

#endif
