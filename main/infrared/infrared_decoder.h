#ifndef STICKWALKER_INFRARED_DECODER_H
#define STICKWALKER_INFRARED_DECODER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "infrared_timing.h"

// The decoder runs from flash through the instruction cache: CPU0 fetches from
// IRAM delay the pin writes of the sampler on CPU1.
#define INFRARED_FAST_CODE

enum {
    INFRARED_OBSERVATION_RECONFIGURE = 0x40u,
    INFRARED_OBSERVATION_REARM = 0x80u,
    INFRARED_LOOKAHEAD_OBSERVATIONS = 64,
    INFRARED_MAX_QUIET_VARIATION = 128,
    INFRARED_MAX_HYPOTHESES = 32,
    INFRARED_NOISE_HIST_CAP = 32
};

typedef struct {
    uint32_t end_cycle;
    uint16_t duration;
    uint8_t flags;
    uint8_t sample_gap_cycles;
    // Light comparison removes measured floating-phase timing variation.
    // duration remains the actual elapsed interval used to locate pulses.
    uint16_t signal_duration;
    uint16_t floating_cycles;
} InfraredObservation;

typedef struct {
    uint32_t completed_cycle;
    uint8_t value;
    uint8_t errors;
} InfraredDecodedByte;

typedef struct {
    uint32_t end_cycle;
    uint16_t duration;
    uint8_t flags;
    bool crossed_floating;
    int32_t q_lo;
    int32_t r_lo;
    int32_t r_dark;
    int32_t r_hi;
    int32_t preceding_r_bg;
    int32_t q_excess;
} InfraredDelayedObservation;

_Static_assert(sizeof(InfraredDelayedObservation) == 32u, "Power-of-2 lookahead slot");

typedef struct {
    uint32_t first_release;
    int32_t peak_r;
    bool saturated;
    bool active;
} InfraredPulse;

typedef struct {
    uint32_t start_earliest;
    uint32_t start_latest;
    uint32_t last_bit_first_crossing;
    uint16_t zero_bits;
    uint8_t last_bit;
    bool last_bit_closed;
} InfraredByteHypothesis;

typedef struct {
    uint32_t previous_end;
    uint32_t processed_cycle;

    /* Physical pad constant: pull-down discharge rate in R_SCALE = (1<<24) / cyc,
     * measured directly by the 16-sample 2-point startup probe (or legacy OLS). */
    int32_t r_pd;
    uint16_t probe_dur;
    uint16_t probe_flt;
    uint8_t min_gap;
    bool direct_pulled;

    /* Background photocurrent rate tracker (R_SCALE = 1<<24 units, linear in I_amb). */
    int32_t r_bg;
    bool background_ready;
    unsigned sample_count;
    uint8_t acquire_dips;
    uint32_t acquire_start_cycle;
    uint32_t acquire_dip_start;
    int32_t acquire_r_min_hi;

    /* Two-component physical noise floor:
     *   q_v_allow: voltage/PFM threshold noise (Q_SCALE = 65536, ambient-invariant)
     *   r_i_allow: optical PWM/current noise   (R_SCALE = 1<<24, ambient-invariant)
     *   r_i_guard: temporary startup quantization uncertainty after bright->dark jump */
    int32_t q_v_allow;
    int32_t r_i_allow;
    int32_t r_i_guard;
    uint16_t cal_d_ref;
    uint16_t noise_d_ref;
    uint32_t noise_d_inv_q16;
    bool cal_floating;
    bool fast_noise_pending;
    bool last_batch_fast_floating;

    /* External telemetry & legacy replay compatibility fields (kept synced). */
    uint32_t background_q8;
    uint32_t jitter_allowance_q8;
    uint32_t floating_compensation_q8;
    uint32_t floating_minimum;
    int32_t byte_peak_depth;

    /* Pulse / recovery / byte framing state. */
    bool receiving_byte;
    bool byte_saturated;
    bool recovering;
    uint8_t recovering_quiet;
    uint8_t rearm_recovery;
    uint8_t framing_errors;
    uint8_t consecutive_lit;
    int32_t previous_r_excess;
    uint16_t quiet_d_est;
    uint32_t first_sat_release;
    uint32_t last_sat_crossing;
    uint32_t rearm_tail_start;
    uint32_t non_irda_until;
    uint32_t non_irda_run_start;
    bool non_irda_squelch;
    bool non_irda_in_mark;
    bool quiet_ready;
    uint32_t quiet_bound;
    InfraredPulse pulse;
    uint32_t start_earliest;
    uint32_t start_latest;
    uint32_t start_reference;
    int32_t byte_peak_q;
    int32_t byte_start_r_bg;
    uint16_t zero_bits;
    uint8_t hyp_count;
    InfraredByteHypothesis hyps[INFRARED_MAX_HYPOTHESES];

    /* ~1-bit (2083-cycle) lookahead ring metadata (kept in low struct offsets
     * for single-instruction Xtensa loads inside infrared_decoder_consume). */
    unsigned delayed_head;
    unsigned ready_count;
    unsigned prior_count;
    unsigned current_count;
    uint32_t block_start;
    int32_t cur_min_lo;
    int32_t cur_min_hi;
    int32_t cur_min2_hi;
    int32_t cur_min_clean;
    int32_t cur_max_lo;
    int32_t cur_max_d;
    bool cur_max_d_floating;
    bool cur_has_sat;
    int32_t prior_min_lo;
    int32_t prior_min_hi;
    int32_t prior_min2_hi;
    int32_t prior_min_clean;
    int32_t prior_max_lo;
    int32_t prior_max_d;
    bool prior_max_d_floating;
    bool prior_has_sat;
    uint32_t prior_span_cyc;

    /* Live 64-sample contiguous quiet-window noise tracker. */
    uint8_t quiet_window_samples;
    bool quiet_window_valid;
    bool qw_cooldown_active;
    bool rearm_noise_holdoff;
    uint32_t qw_last_cycle;
    uint32_t qw_next_cycle;
    uint32_t rearm_noise_until;
    int32_t qw_d[64];
    int32_t qw_q_lo[64];
    int32_t qw_r_lo[64];
    int32_t qw_r_dark[64];
    int32_t qw_r_hi[64];
    uint8_t live_windows;
    uint8_t live_up_steps;
    uint8_t live_down_steps;
    int32_t live_step_ri;
    uint32_t live_cycles;
    int64_t live_var_sum;
    int64_t live_cov1_sum;
    int64_t live_cov2_sum;
    int32_t live_q_v[INFRARED_NOISE_HIST_CAP];
    int32_t live_r_i[INFRARED_NOISE_HIST_CAP];
    int32_t live_r_med[INFRARED_NOISE_HIST_CAP];
    uint32_t live_d_sum;

    InfraredDelayedObservation delayed[INFRARED_LOOKAHEAD_OBSERVATIONS];
} InfraredDecoder;

void infrared_decoder_init(InfraredDecoder *decoder);
void infrared_decoder_set_pad_probe(InfraredDecoder *decoder, uint32_t floating_blocks,
                                    uint16_t probe_dur, uint16_t probe_flt);
void infrared_decoder_set_window(InfraredDecoder *decoder, uint32_t floating_blocks);
void infrared_decoder_measure_noise(InfraredDecoder *decoder,
                                    const InfraredObservation *observations, unsigned count);
void infrared_decoder_rearm(InfraredDecoder *decoder);
bool infrared_decoder_consume(InfraredDecoder *decoder, const InfraredObservation *observations,
                              unsigned count, unsigned *consumed, InfraredDecodedByte *byte);
size_t infrared_encode_frame(const uint8_t *bytes, size_t length, uint32_t *symbols,
                             size_t capacity, uint32_t *last_pulse_tick, uint32_t *total_ticks);
size_t infrared_encode_frame_width(const uint8_t *bytes, size_t length, uint32_t *symbols,
                                   size_t capacity, uint32_t pulse_ticks,
                                   uint32_t *last_pulse_tick, uint32_t *total_ticks);

#endif
