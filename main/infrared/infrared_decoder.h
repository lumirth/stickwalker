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
    INFRARED_LOOKAHEAD_OBSERVATIONS = 32,
    INFRARED_MAX_QUIET_VARIATION = 128,
    INFRARED_MAX_HYPOTHESES = 20,
    INFRARED_NOISE_HIST_CAP = 16
};

typedef struct {
    uint32_t end_cycle;
    uint16_t duration;
    uint8_t flags;
    uint8_t sample_gap_cycles;
    uint16_t floating_blocks;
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

typedef enum {
    IR_RX_IDLE = 0,
    IR_RX_PULSE = 1,
    IR_RX_HOLD = 2
} IrRxState;

typedef struct {
    uint32_t first_crossing;
    uint32_t last_release;
    uint32_t hold_start;
    uint32_t hold_until;
    int32_t peak_r;
    int32_t prev_r;
    uint8_t state;
    uint8_t hold_quiet;
    uint8_t hold_elev;
    bool active;
    bool saturated;
    bool hold_rearm;
    bool hold_non_irda;
} InfraredPulse;

typedef struct {
    uint32_t start_earliest;
    uint32_t start_latest;
    uint32_t last_bit_first_crossing;
    uint16_t zero_bits;
    uint16_t e_lo_off;
    uint16_t e_mid_off;
    uint16_t l_mid_off;
    uint16_t l_hi_off;
    uint8_t last_bit;
    bool last_bit_closed;
} InfraredByteHypothesis;

typedef struct {
    uint32_t start_earliest;
    uint32_t start_latest;
    uint32_t quiet_bound;
    uint32_t last_emit_cycle;
    int32_t byte_peak_q;
    int32_t byte_start_r_bg;
    uint16_t zero_bits;
    uint8_t hyp_count;
    uint8_t framing_errors;
    uint8_t consecutive_lit;
    int8_t pkt_rate_bias;
    bool byte_saturated;
    bool quiet_ready;
    bool start_stalled;
    InfraredByteHypothesis hyps[INFRARED_MAX_HYPOTHESES];
} IrFramer;

typedef struct {
    uint32_t previous_end;
    uint32_t processed_cycle;
    uint32_t block_start;
    uint32_t prior_span_cyc;
    uint32_t acquire_start_cycle;
    uint32_t acquire_dip_start;
    int32_t acquire_min1;
    int32_t acquire_min2;
    uint32_t last_sat_crossing;
    uint32_t rearm_noise_until;
    uint32_t rearm_cycle;
    uint32_t qw_last_cycle;
    uint32_t qw_next_cycle;
    uint32_t live_cycles;
    uint32_t live_d_sum;
    int32_t cur_min_lo;
    int32_t cur_min_dark;
    int32_t cur_min2_dark;
    int32_t cur_min_clean;
    int32_t cur_max_lo;
    int32_t cur_max_d;
    int32_t cur_max_p;
    int32_t prior_min_lo;
    int32_t prior_min_dark;
    int32_t prior_min2_dark;
    int32_t prior_min_clean;
    int32_t prior_max_lo;
    int32_t prior_max_d;
    int32_t prior_max_p;
    int32_t qw_max_q;
    int32_t qw_max_qd;
    int32_t qw_min_qd;
    int32_t qw_min2_qd;
    int32_t qw_max_ri;
    int32_t qw_min_ri;
    int32_t qw_prev_r;
    int32_t qw_prev_r_dark;
    int32_t qw_base_r;
    uint32_t qw_d_sum;
    uint16_t quiet_d_est;
    uint16_t cur_min_d_hi;
    uint16_t prior_min_d_hi;
    uint8_t delayed_head;
    uint8_t ready_count;
    uint8_t prior_count;
    uint8_t current_count;
    uint8_t sample_count;
    uint8_t acquire_dips;
    uint8_t qw_samples;
    uint8_t live_windows;
    uint8_t rearm_quiet_windows;
    bool cur_max_d_floating;
    bool prior_max_d_floating;
    bool cur_has_sat;
    bool prior_has_sat;
    bool r_pd_provisional;
    bool fast_noise_pending;
    bool qw_valid;
    bool qw_cooldown;
    bool rearm_noise_holdoff;
    bool last_batch_fast_floating;
    bool cur_lazy_lut;
    bool prior_lazy_lut;
    bool qw_qd_has;
    int32_t live_q[INFRARED_NOISE_HIST_CAP];
    int32_t live_ri[INFRARED_NOISE_HIST_CAP];
    InfraredDelayedObservation delayed[INFRARED_LOOKAHEAD_OBSERVATIONS];
} IrWindow;

typedef struct {
    int32_t r_pd;
    int32_t r_bg;
    int32_t q_v_allow;
    int32_t q_v_rearm;
    int32_t r_i_allow;
    int32_t r_i_guard;
    uint16_t probe_dur;
    uint16_t probe_flt;
    uint16_t cal_d_ref;
    uint16_t noise_d_ref;
    uint32_t noise_d_inv_q16;
    uint32_t floating_minimum;
    int32_t byte_peak_depth;
    uint8_t min_gap;
    bool direct_pulled;
    bool cal_floating;
    bool background_ready;
    bool receiving_byte;
    InfraredPulse pulse;
    IrFramer framer;
    IrWindow win;
    uint32_t lead_crossing;
    uint32_t byte_lead_crossing;
    bool lead_lit;
    bool byte_lead;
} InfraredDecoder;

/* The bytes that determine what the decoder does next; equivalence checks compare
 * them. A cache that never changes a decision would go after them. */
#define INFRARED_DECODER_STATE_BYTES (sizeof(InfraredDecoder))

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

static inline bool infrared_decoder_is_idle(const InfraredDecoder *decoder)
{
    return decoder->background_ready && !decoder->receiving_byte && !decoder->pulse.active;
}

#endif
