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
    /* Trips merged into one reading, less one (bits 3..5): the pad tripped,
     * was recharged and released again until the window ran out. The reading
     * spans all of them; its floating time is the time the pad was released. */
    INFRARED_OBSERVATION_TRIPS_SHIFT = 3u,
    INFRARED_OBSERVATION_TRIPS_MASK = 0x38u,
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

/* What a reading's fields mean. One trip: duration runs from the release to
 * the crossing, and floating_cycles is the time floating before the pull-down
 * switch, 0 if the pad crossed floating. Merged trips (all crossed floating):
 * duration is the span from the first release, floating_cycles the time the
 * pad was released. Read them through these. */
static inline uint32_t infrared_observation_trips(const InfraredObservation *o)
{
    return (((uint32_t)o->flags & INFRARED_OBSERVATION_TRIPS_MASK) >> INFRARED_OBSERVATION_TRIPS_SHIFT) + 1u;
}

/* One trip's time from release to crossing: a merged reading's mean. */
static inline uint32_t infrared_trip_cycles(const InfraredObservation *o)
{
    uint32_t n = infrared_observation_trips(o);
    return n == 1u ? o->duration : o->floating_cycles / n;
}

/* The time floating before the pull-down switch; 0 if the trip crossed floating. */
static inline uint32_t infrared_pulled_after(const InfraredObservation *o)
{
    return (o->flags & INFRARED_OBSERVATION_TRIPS_MASK) ? 0u : o->floating_cycles;
}

/* Flags other than the trip count: errors and the sampler's marks. */
static inline uint32_t infrared_observation_marks(const InfraredObservation *o)
{
    return (uint32_t)o->flags & ~(uint32_t)INFRARED_OBSERVATION_TRIPS_MASK;
}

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
    int32_t x;     /* excess over the scan's background, the least the poll gap allows */
    uint16_t gap;
    uint8_t path;  /* the sampler's path: 0 pulled, 1, 2 or 3+ trips floating */
} IrReading;

typedef struct {
    /* The pad. */
    int32_t r_pd;              /* pull-down rate, IR_R_SCALE per cycle */
    uint16_t probe_dur;
    uint16_t probe_flt;
    uint16_t floating_blocks;  /* window of the last reading */
    bool direct_pulled;
    bool restarted;            /* a rearm, window change or rejected reading since cleared */

    /* The light, as the scan follows it between bytes. */
    int32_t r_bg;              /* background rate, IR_R_SCALE per cycle */
    int32_t r_trend;           /* its change per quiet reading, 1/16 of r_bg's unit */
    int32_t bg_clip;           /* the most one quiet reading moves it, r_bg's unit */
    int32_t quiet_rate;        /* light rate of the last scanned reading, followed once the next shows no start */
    int32_t quiet_hw;          /* half the range of rates its pull-down's poll allows */
    int32_t q_v_allow;         /* noise floor of one reading's excess: twice noise_q999, plus 512 */
    int32_t scan_thresh;       /* a start's threshold: one and a half q_v_allow */
    int32_t noise_q999;        /* 99.9th percentile of quiet shortfall, the dark side (1/64 charge) */
    int32_t slot_allow;        /* noise floor of a slot's charge: twice noise_s999, plus 512 */
    int32_t noise_s999;        /* the same of three readings' quiet shortfall (1/64 charge) */
    int32_t noise_b999;        /* 99.9th percentile of quiet excess, the bright side (1/64 charge) */
    int32_t noise_sb999;       /* the same of three readings' quiet excess (1/64 charge) */
    int32_t noise_x, noise_sx, noise_slack; /* the quiet reading awaiting the next: its excess, three readings', its poll's range */
    uint32_t noise_fed;        /* release of the reading the noise last took: it takes one NOISE_SPACING later */
    int32_t hw_inv;            /* 128 * 256 / quiet_d: a poll's range in charge to half of it in rate */
    int32_t byte_amplitude;    /* charge of one pulse in the last byte */
    int32_t prev_s;            /* start evidence of the last scanned reading */
    int32_t x1, x2;            /* excess of the last two scanned readings */
    uint32_t last_lit_crossing;
    uint32_t run_crossing;     /* crossing of the first reading of the off-background run in progress */
    uint32_t bright_since;     /* release of the run that set a brighter background */
    uint32_t foreign_until;    /* a burst of light outlasting any pulse ended: another emitter */
    bool bright_valid;
    bool foreign_seen;
    uint16_t quiet_d;          /* duration of the last unlit reading */
    uint16_t noise_count;
    bool noise_pending_valid;
    bool prev_quiet;           /* the last reading scanned lies on the quiet line: the background follows it */
    bool lit_seen;
    int8_t run_sign;           /* +1 brighter than the background, -1 darker, 0 neither */
    bool background_ready;
    bool measuring;            /* inside measure_noise(): learn the light, frame nothing */
    uint8_t floor_age;         /* readings since the floors were recomputed */

    /* The readings. Indices count readings since the ring was reset. */
    bool pending;              /* a start was seen: a byte may be in flight */
    uint32_t pushed;
    uint32_t scanned;          /* readings checked for a start */
    uint32_t trigger;          /* the reading that started the pending byte */
    uint32_t horizon;          /* the pending byte's readings are in past this cycle */
    uint32_t settled_cycle;    /* crossing of the last reading judged */
    /* A pulse no frame explained: starts wait for a frame's worth of dark. */
    bool resync;
    uint32_t resync_until;
    /* The packet in progress: its bit period and pulse window, and where its
     * last byte's stop slot ended. */
    bool track_valid;
    uint32_t track_bytes;
    int32_t period_lo, period_hi; /* the bounds a byte's lattice period moves within */
    bool bg_settling;  /* the noise waits for a reading within its floors after a byte */
    uint32_t track_end;
    int32_t track_period16;    /* the packet's bit period, 1/16 cycle */
    int32_t track_window;
    IrReading ring[INFRARED_READING_RING];
    /* Each sampler path's quiet readings' mean excess (pulled, then one, two,
     * three or more trips), and how many each learned. */
    int32_t path_x[4];
    uint8_t path_n[4];
    uint16_t path_w[4];        /* each path's share of recent quiet readings, of 65535 */
    uint8_t path_ref;          /* the path with the largest share */
    int32_t path_off[4];       /* each path's offset from path_ref's, 0 until both learned */
    uint8_t noise_path;        /* the path of the reading the noise takes next */
    /* The last first byte turned down, kept until a byte opening a packet
     * vouches for it (infrared_decoder.c: decide()): its slots' charge. */
    uint32_t lone_t0;
    int32_t lone_e[11];
    int32_t lone_period;
    int32_t lone_window;
    bool lone_valid;
    bool beyond;               /* a start past 20 bits may still go on in the packet */
} InfraredDecoder;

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
