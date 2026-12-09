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
    /* Readings kept: a byte and a slot either side of it at the shortest
     * reading period, 12 slots x 2135 cycles / 224 cycles = 115. */
    INFRARED_READING_RING = 128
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

/* One reading: the pad collected q of photocharge (IR_Q_SCALE is the trip
 * charge) between its release and its crossing, placed mid-poll. The crossing
 * lay anywhere in the gap-cycle poll gap, so q is uncertain by half the gap
 * times the rate charge moved at: u for the pull-down's share, plus the
 * light's. */
typedef struct {
    uint32_t release;
    uint32_t crossing;
    int32_t q;
    int32_t u;
    int32_t x;   /* least excess over the background the poll gap allows, when scanned */
    uint16_t gap;
} IrReading;

typedef struct {
    /* The pad. */
    int32_t r_pd;              /* pull-down rate, IR_R_SCALE per cycle */
    uint16_t probe_dur;
    uint16_t probe_flt;
    uint16_t floating_blocks;  /* window of the last reading */
    bool direct_pulled;

    /* The light. */
    int32_t r_bg;              /* background rate, IR_R_SCALE per cycle */
    int32_t q_v_allow;         /* noise floor of one reading's excess: twice noise_q999, plus 512 */
    int32_t noise_q999;        /* 99.9th percentile of quiet excess (1/64 charge) */
    int32_t noise_pending;
    int32_t byte_amplitude;    /* charge of one pulse in the last byte */
    int32_t prev_s;            /* start evidence of the last scanned reading */
    uint32_t last_lit_crossing;
    uint32_t run_release;      /* release of the first reading of the off-background run in progress */
    uint16_t quiet_d;          /* duration of the last unlit reading */
    uint16_t noise_count;
    bool noise_pending_valid;
    bool lit_seen;
    int8_t run_sign;           /* +1 brighter than the background, -1 darker, 0 neither */
    bool background_ready;
    bool measuring;            /* inside measure_noise(): learn the light, frame nothing */

    /* The readings. Indices count readings since the ring was reset. */
    bool pending;              /* a start was seen: a byte may be in flight */
    uint32_t pushed;
    uint32_t scanned;          /* readings checked for a start */
    uint32_t trigger;          /* the reading that started the pending byte */
    uint32_t settled_cycle;    /* crossing of the last reading judged */
    /* The packet in progress: the last byte's lattice, which the next byte's follows. */
    bool track_valid;
    bool predicted;            /* the pending byte is where the track puts it, unscanned */
    uint32_t predicted_onset;
    int32_t predicted_reach;
    uint32_t track_anchor;     /* onset of the packet's first byte */
    uint32_t track_bytes;      /* bytes since, back to back */
    uint32_t track_wsum;       /* their widths, the first's included */
    int64_t track_st, track_skt; /* onsets after the anchor: sums of t and k t */
    float track_sigma;         /* one onset's error, cycles */
    float track_r2;            /* sum of squared misses of the onsets it predicted */
    uint32_t track_rn;
    int32_t track_period;
    int32_t track_width;
    IrReading ring[INFRARED_READING_RING];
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

/* No byte in flight: every reading consumed so far has been judged. */
static inline bool infrared_decoder_is_idle(const InfraredDecoder *decoder)
{
    return decoder->background_ready && !decoder->pending;
}

#endif
