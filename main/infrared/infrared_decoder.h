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
    INFRARED_OPENING_RING = 32,
    INFRARED_MAX_QUIET_VARIATION = 128,
    INFRARED_MAX_HYPOTHESES = 20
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

/* One reading as the background operator sees it: when the pad was released and
 * when it crossed, its photocharge at the mid-poll crossing, and the highest
 * average light rate it allows (Q_SCALE * 256 per cycle). */
typedef struct {
    uint32_t release;
    uint32_t crossing;
    int32_t d;
    int32_t q;
    int32_t r;            /* rate the reading enters the opening at */
    int32_t erosion;      /* lowest r over the shortest window from here spanning S */
    uint32_t window_end;  /* index of that window's last reading */
    uint8_t gap;          /* poll gap: the crossing lies within it */
    bool crossed_floating;
} IrReading;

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

/* The lit run in progress: consecutive readings whose excess cleared the threshold. */
typedef struct {
    uint32_t last_sat_release;
    bool active;
    bool saturated;
} InfraredPulse;

/* Streaming morphological opening over the reading stream. Indices count readings
 * since the last rearm; slots are index & (INFRARED_OPENING_RING - 1). */
typedef struct {
    uint32_t pushed;        /* readings entered */
    uint32_t eroded;        /* readings whose erosion (and so decision) is done */
    uint32_t min_head, min_tail;   /* erosion deque: indices with rising r_hi */
    uint32_t max_head, max_tail;   /* dilation deque: indices with falling erosion */
    uint32_t processed_cycle;      /* crossing of the last decided reading */
    uint16_t quiet_d_est;          /* duration of the last unlit reading */
    uint8_t ready_count;           /* readings decidable without more input */
    bool last_batch_fast_floating;
    bool bg_valid;           /* r_bg holds a measured background */
    bool carry;              /* readings since the reset still lack a full backward window */
    uint32_t first_release;  /* release of the first reading since the reset */
    uint32_t min_q[INFRARED_OPENING_RING];
    uint32_t max_q[INFRARED_OPENING_RING];
    IrReading ring[INFRARED_OPENING_RING];
} IrWindow;

typedef struct {
    int32_t r_pd;
    int32_t r_bg;            /* background rate behind the last decided reading */
    int32_t q_v_allow;       /* excess-charge noise floor: twice noise_q999, plus 512 */
    int32_t noise_q999;      /* 99.9th percentile of quiet excess (1/64 charge), followed while idle */
    int32_t r_i_allow;       /* unused; kept for the trace format */
    int32_t r_i_guard;
    uint16_t probe_dur;
    uint16_t probe_flt;
    uint16_t cal_d_ref;
    uint16_t noise_d_ref;
    uint32_t floating_minimum;
    int32_t byte_peak_depth;
    uint8_t min_gap;
    bool direct_pulled;
    bool cal_floating;
    bool background_ready;
    bool receiving_byte;
    bool r_pd_provisional;
    bool measuring;          /* inside measure_noise(): learn the noise, frame nothing */
    InfraredPulse pulse;
    IrFramer framer;
    uint32_t lead_crossing;
    uint32_t byte_lead_crossing;
    bool lead_lit;
    bool byte_lead;
    uint16_t noise_count;
    bool noise_pending_valid;   /* noise_pending sat on a quiet line; feed it if the next is unlit */
    bool lit_seen;
    int32_t noise_pending;
    uint32_t last_lit_crossing;
    IrWindow win;
} InfraredDecoder;

/* The bytes that determine what the decoder does next. */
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
