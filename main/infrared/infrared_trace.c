#include "infrared_trace.h"
#include "infrared.h"
#include "infrared_calibration.h"
#include "ir_physics.h"
#include "../board.h"

#include <string.h>
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_rom_crc.h"

typedef struct {
    uint32_t obs_idx;
    uint32_t cycle;
    uint8_t floating_blocks;
    bool valid;
    InfraredDecoder state;
} TraceCheckpoint;

typedef struct {
    IrTraceHeader header;
    IrTraceEvent events[IR_TRACE_MAX_EVENTS];
    TraceCheckpoint ckpt[2];
    uint32_t crc32;
    bool ready;
} IrTraceMeta;

typedef struct {
    uint8_t floating_blocks;
    uint8_t min_gap;
    uint8_t cal_floating;
    uint8_t direct_pulled;
    uint16_t probe_dur;
    uint16_t probe_flt;
    uint16_t cal_d_ref;
    uint16_t noise_d_ref;
    int32_t r_pd;
    int32_t r_bg;
    int32_t q_v_allow;
    int32_t r_i_allow;
    int32_t r_i_guard;
    uint32_t floating_minimum;
} TraceDecoderSnap;

#define IR_TRACE_OBS_CHUNK 1024u
#define IR_TRACE_MAX_CHUNKS (IR_TRACE_MAX_OBS / IR_TRACE_OBS_CHUNK)

static IrTraceMeta *trace_buf;
static InfraredObservation *trace_obs_chunks[IR_TRACE_MAX_CHUNKS];
static uint8_t trace_obs_num_chunks;
static uint16_t trace_obs_cap;
static uint64_t trace_start_us;
static uint32_t trace_turn_start_idx;
static TraceDecoderSnap trace_turn_dec;
static bool trace_turn_has_rx;
static bool trace_turn_has_err;
static uint32_t trace_turn_err_idx;
static uint32_t trace_turn_err_cycle;
static uint8_t trace_rx_first[5];
static uint8_t trace_rx_count;
static uint8_t trace_rx_errors;
static uint32_t trace_rx_start_us;
static int32_t trace_rx_peak_depth;
static uint8_t trace_prev_blocks;
static uint16_t trace_tail_write;
static bool trace_tail_wrapped;
static uint8_t trace_ckpt_head;
static int8_t trace_ckpt_frozen;

static inline uint32_t trace_rel_us(uint64_t abs_us)
{
    if (abs_us <= trace_start_us) return 0u;
    uint64_t d = abs_us - trace_start_us;
    return d > UINT32_MAX ? UINT32_MAX : (uint32_t)d;
}

static inline uint32_t trace_pack4(const uint8_t *b, size_t len)
{
    uint32_t v = 0u;
    if (len > 1u) v |= (uint32_t)b[1];
    if (len > 2u) v |= (uint32_t)b[2] << 8;
    if (len > 3u) v |= (uint32_t)b[3] << 16;
    if (len > 4u) v |= (uint32_t)b[4] << 24;
    return v;
}

static void capture_dec_snap(TraceDecoderSnap *out, const InfraredDecoder *decoder,
                             uint8_t floating_blocks)
{
    *out = (TraceDecoderSnap){
        .floating_blocks = floating_blocks,
        .min_gap = decoder->min_gap,
        .cal_floating = decoder->cal_floating ? 1u : 0u,
        .direct_pulled = decoder->direct_pulled ? 1u : 0u,
        .probe_dur = decoder->probe_dur,
        .probe_flt = decoder->probe_flt,
        .cal_d_ref = decoder->cal_d_ref,
        .noise_d_ref = decoder->noise_d_ref,
        .r_pd = decoder->r_pd,
        .r_bg = decoder->r_bg,
        .q_v_allow = ir_effective_q_v(decoder),
        .r_i_allow = decoder->r_i_allow,
        .r_i_guard = decoder->r_i_guard,
        .floating_minimum = decoder->floating_minimum,
    };
}

static void apply_dec_snap(IrTraceHeader *h, const TraceDecoderSnap *s)
{
    h->snap_floating_blocks = s->floating_blocks;
    h->snap_min_gap = s->min_gap;
    h->snap_cal_floating = s->cal_floating;
    h->snap_direct_pulled = s->direct_pulled;
    h->snap_probe_dur = s->probe_dur;
    h->snap_probe_flt = s->probe_flt;
    h->snap_cal_d_ref = s->cal_d_ref;
    h->snap_noise_d_ref = s->noise_d_ref;
    h->snap_r_pd = s->r_pd;
    h->snap_r_bg = s->r_bg;
    h->snap_q_v_allow = s->q_v_allow;
    h->snap_r_i_allow = s->r_i_allow;
    h->snap_r_i_guard = s->r_i_guard;
    h->snap_floating_minimum = s->floating_minimum;
}

static void push_event(uint32_t rel_us, IrTraceEventKind kind,
                       uint8_t a, uint8_t b, uint8_t c, uint32_t v0, uint32_t v1)
{
    if (!trace_buf) return;
    IrTraceEvent ev = {
        .time_us = rel_us, .kind = (uint8_t)kind,
        .a = a, .b = b, .c = c, .v0 = v0, .v1 = v1,
    };
    uint16_t n = trace_buf->header.event_count;
    if (n < IR_TRACE_MAX_EVENTS) {
        trace_buf->events[n] = ev;
        trace_buf->header.event_count = (uint16_t)(n + 1u);
    } else {
        const uint16_t tail_cap = (uint16_t)(IR_TRACE_MAX_EVENTS - IR_TRACE_HEAD_EVENTS);
        trace_buf->events[IR_TRACE_HEAD_EVENTS + trace_tail_write] = ev;
        trace_tail_write = (uint16_t)((trace_tail_write + 1u) % tail_cap);
        trace_tail_wrapped = true;
        if (trace_buf->header.session_dropped_events < UINT16_MAX) {
            trace_buf->header.session_dropped_events++;
        }
    }
}

static void linearize_tail(void)
{
    if (!trace_buf || !trace_tail_wrapped || trace_tail_write == 0u) return;
    const uint16_t tail_cap = (uint16_t)(IR_TRACE_MAX_EVENTS - IR_TRACE_HEAD_EVENTS);
    IrTraceEvent *tail = &trace_buf->events[IR_TRACE_HEAD_EVENTS];
    for (uint16_t lo = 0u, hi = (uint16_t)(trace_tail_write - 1u); lo < hi; ++lo, --hi) {
        IrTraceEvent tmp = tail[lo]; tail[lo] = tail[hi]; tail[hi] = tmp;
    }
    for (uint16_t lo = trace_tail_write, hi = (uint16_t)(tail_cap - 1u); lo < hi; ++lo, --hi) {
        IrTraceEvent tmp = tail[lo]; tail[lo] = tail[hi]; tail[hi] = tmp;
    }
    for (uint16_t lo = 0u, hi = (uint16_t)(tail_cap - 1u); lo < hi; ++lo, --hi) {
        IrTraceEvent tmp = tail[lo]; tail[lo] = tail[hi]; tail[hi] = tmp;
    }
    trace_tail_write = 0u;
    trace_tail_wrapped = false;
}

static void copy_ring_to_trace_obs(const InfraredObservation *ring, uint32_t ring_capacity,
                                   uint32_t start_idx, uint32_t count)
{
    uint32_t copied = 0u;
    while (copied < count) {
        uint32_t cidx = copied / IR_TRACE_OBS_CHUNK;
        uint32_t coff = copied % IR_TRACE_OBS_CHUNK;
        uint32_t chunk_rem = IR_TRACE_OBS_CHUNK - coff;
        uint32_t ring_off = (start_idx + copied) & (ring_capacity - 1u);
        uint32_t ring_rem = ring_capacity - ring_off;
        uint32_t take = count - copied;
        if (take > chunk_rem) take = chunk_rem;
        if (take > ring_rem) take = ring_rem;
        memcpy(trace_obs_chunks[cidx] + coff, &ring[ring_off],
               take * sizeof(InfraredObservation));
        copied += take;
    }
}

static void compute_crc(void)
{
    if (!trace_buf) return;
    uint32_t crc = esp_rom_crc32_le(0u, (const uint8_t *)&trace_buf->header,
                                    sizeof(trace_buf->header));
    if (trace_buf->header.event_count) {
        crc = esp_rom_crc32_le(crc, (const uint8_t *)trace_buf->events,
                               (uint32_t)trace_buf->header.event_count * sizeof(IrTraceEvent));
    }
    uint32_t rem_obs = trace_buf->header.obs_count;
    for (unsigned c = 0u; c < trace_obs_num_chunks && rem_obs > 0u; ++c) {
        uint32_t take = rem_obs > IR_TRACE_OBS_CHUNK ? IR_TRACE_OBS_CHUNK : rem_obs;
        crc = esp_rom_crc32_le(crc, (const uint8_t *)trace_obs_chunks[c],
                               take * sizeof(InfraredObservation));
        rem_obs -= take;
    }
    if (trace_buf->header.decoder_state_size && trace_ckpt_frozen >= 0) {
        crc = esp_rom_crc32_le(crc, (const uint8_t *)&trace_buf->ckpt[trace_ckpt_frozen].state,
                               (uint32_t)trace_buf->header.decoder_state_size);
    }
    trace_buf->crc32 = crc;
}

void ir_trace_flush_rx(void)
{
    if (!trace_rx_count && !trace_rx_errors) return;
    push_event(trace_rx_start_us, IR_TRACE_EVT_RX_PACKET,
               trace_rx_count ? trace_rx_first[0] : 0u,
               trace_rx_count, trace_rx_errors,
               trace_pack4(trace_rx_first, trace_rx_count),
               (uint32_t)trace_rx_peak_depth);
    trace_rx_count = 0u;
    trace_rx_errors = 0u;
    trace_rx_peak_depth = 0;
}

void ir_trace_begin(uint64_t now_us)
{
    if (!trace_buf) {
        trace_buf = heap_caps_malloc(sizeof(IrTraceMeta),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (trace_buf && trace_obs_num_chunks == 0u) {
        /* Allocate up to 2048 observations (2 x 12 KiB chunks) in internal DRAM
         * heap (above _bss_end, physically separated from DRAM_ATTR receiver by
         * >150 KiB / 2+ 64 KiB SRAM banks) while keeping >= 16 KiB free for RMT. */
        const size_t chunk_bytes = IR_TRACE_OBS_CHUNK * sizeof(InfraredObservation);
        const size_t reserve_bytes = 16384u;
        for (unsigned c = 0u; c < IR_TRACE_MAX_CHUNKS; ++c) {
            if (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) <
                chunk_bytes + reserve_bytes) {
                break;
            }
            InfraredObservation *chunk = heap_caps_malloc(
                chunk_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (!chunk) break;
            trace_obs_chunks[trace_obs_num_chunks++] = chunk;
        }
        trace_obs_cap = (uint16_t)(trace_obs_num_chunks * IR_TRACE_OBS_CHUNK);
    }
    trace_start_us = now_us;
    trace_turn_start_idx = 0u;
    trace_turn_has_rx = false;
    trace_turn_has_err = false;
    trace_turn_err_idx = 0u;
    trace_turn_err_cycle = 0u;
    trace_rx_count = 0u;
    trace_rx_errors = 0u;
    trace_rx_peak_depth = 0;
    trace_prev_blocks = INFRARED_INITIAL_FLOAT_BLOCKS;
    trace_tail_write = 0u;
    trace_tail_wrapped = false;
    memset(&trace_turn_dec, 0, sizeof(trace_turn_dec));
    if (!trace_buf) return;

    trace_buf->ready = false;
    trace_buf->ckpt[0].valid = false;
    trace_buf->ckpt[1].valid = false;
    trace_ckpt_head = 0u;
    trace_ckpt_frozen = -1;
    memset(&trace_buf->header, 0, sizeof(trace_buf->header));
    trace_buf->header.magic[0] = IR_TRACE_MAGIC0;
    trace_buf->header.magic[1] = IR_TRACE_MAGIC1;
    trace_buf->header.magic[2] = IR_TRACE_MAGIC2;
    trace_buf->header.magic[3] = IR_TRACE_MAGIC3;
    trace_buf->header.version = IR_TRACE_VERSION;
    trace_buf->header.link_result = 0xffu;
    const esp_app_desc_t *app = esp_app_get_description();
    if (app) {
        memcpy(trace_buf->header.fw_version, app->version, sizeof(trace_buf->header.fw_version));
        memcpy(trace_buf->header.fw_build, app->app_elf_sha256, sizeof(trace_buf->header.fw_build));
    }
}

void ir_trace_begin_turn(uint32_t start_idx, uint32_t now_cycle,
                         const InfraredDecoder *decoder, uint8_t floating_blocks)
{
    trace_turn_start_idx = start_idx;
    trace_turn_has_rx = false;
    trace_turn_has_err = false;
    trace_turn_err_idx = 0u;
    trace_turn_err_cycle = 0u;
    capture_dec_snap(&trace_turn_dec, decoder, floating_blocks);
    if (trace_buf && (IrTraceSnapReason)trace_buf->header.snapshot_reason < IR_TRACE_SNAP_ERROR) {
        uint8_t slot = trace_ckpt_frozen == 0 ? 1u : 0u;
        trace_ckpt_head = slot;
        trace_buf->ckpt[slot].obs_idx = start_idx;
        trace_buf->ckpt[slot].cycle = now_cycle;
        trace_buf->ckpt[slot].floating_blocks = floating_blocks;
        trace_buf->ckpt[slot].valid = true;
        trace_buf->ckpt[slot].state = *decoder;
        uint8_t other = slot ^ 1u;
        if (trace_ckpt_frozen != (int8_t)other) {
            trace_buf->ckpt[other].valid = false;
        }
    }
}

void ir_trace_maybe_checkpoint(uint32_t read_idx, uint32_t now_cycle,
                               const InfraredDecoder *decoder, uint8_t floating_blocks)
{
    if (!trace_buf || !trace_obs_cap) return;
    if ((IrTraceSnapReason)trace_buf->header.snapshot_reason >= IR_TRACE_SNAP_ERROR) return;
    const TraceCheckpoint *cur = &trace_buf->ckpt[trace_ckpt_head];
    /* Checkpoint every trace_obs_cap / 2 observations (1024 obs at 2048 cap)
     * into heap-allocated IrTraceMeta (different 64 KiB SRAM bank from
     * receiver.observations) so alternating slots retain [cap/2 .. cap] pre-error
     * observations from an exact decoder state. */
    uint32_t step = (uint32_t)trace_obs_cap >> 1;
    if (!cur->valid || (uint32_t)(read_idx - cur->obs_idx) >= step) {
        uint8_t next = trace_ckpt_head ^ 1u;
        if (trace_ckpt_frozen == (int8_t)next) {
            next = trace_ckpt_head;
        }
        trace_ckpt_head = next;
        TraceCheckpoint *dst = &trace_buf->ckpt[next];
        dst->obs_idx = read_idx;
        dst->cycle = now_cycle;
        dst->floating_blocks = floating_blocks;
        dst->valid = true;
        dst->state = *decoder;
    }
}

void ir_trace_on_open(uint64_t abs_us, uint32_t epoch_cycle, uint8_t floating_blocks,
                      const InfraredDecoder *decoder)
{
    trace_prev_blocks = floating_blocks;
    capture_dec_snap(&trace_turn_dec, decoder, floating_blocks);
    if (trace_buf) {
        trace_buf->header.snap_epoch_cycle = epoch_cycle;
    }
    push_event(trace_rel_us(abs_us), IR_TRACE_EVT_OPEN,
               floating_blocks, decoder->min_gap,
               (uint8_t)(decoder->cal_d_ref > 2040u ? 255u : (decoder->cal_d_ref >> 3)),
               (uint32_t)decoder->r_bg, (uint32_t)decoder->q_v_allow);
}

void ir_trace_on_tx(uint64_t abs_us, const uint8_t *bytes, size_t length,
                    uint32_t tx_pulse_ticks, uint32_t duration_us)
{
    push_event(trace_rel_us(abs_us), IR_TRACE_EVT_TX,
               bytes[0],
               (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks),
               (uint8_t)(length > UINT8_MAX ? UINT8_MAX : length),
               trace_pack4(bytes, length), duration_us);
}

void ir_trace_on_reconfig(uint64_t abs_us, uint8_t floating_blocks,
                          const InfraredDecoder *decoder)
{
    push_event(trace_rel_us(abs_us), IR_TRACE_EVT_RECONFIG,
               floating_blocks, trace_prev_blocks, 0u,
               (uint32_t)decoder->r_bg, (uint32_t)ir_effective_q_v(decoder));
    trace_prev_blocks = floating_blocks;
}

void ir_trace_on_overrun(uint64_t abs_us, uint8_t floating_blocks,
                         const InfraredDecoder *decoder)
{
    push_event(trace_rel_us(abs_us), IR_TRACE_EVT_RX_ERROR,
               INFRARED_ERROR_OVERRUN, trace_rx_count, floating_blocks,
               (uint32_t)decoder->r_bg, (uint32_t)ir_effective_q_v(decoder));
    if (trace_rx_errors < UINT8_MAX) trace_rx_errors++;
    ir_trace_flush_rx();
}

void ir_trace_on_rx_byte(uint64_t abs_us, uint32_t read_idx, uint32_t completed_cycle,
                         uint8_t value, uint8_t errors, uint8_t floating_blocks,
                         const InfraredDecoder *decoder)
{
    if (errors) {
        if (trace_rx_errors < UINT8_MAX) trace_rx_errors++;
        if (!trace_turn_has_err) {
            trace_turn_has_err = true;
            trace_turn_err_idx = read_idx;
            trace_turn_err_cycle = completed_cycle;
        }
        push_event(trace_rel_us(abs_us), IR_TRACE_EVT_RX_ERROR,
                   errors, trace_rx_count, floating_blocks,
                   (uint32_t)decoder->r_bg, (uint32_t)ir_effective_q_v(decoder));
        return;
    }
    trace_turn_has_rx = true;
    if (trace_rx_count == 0u) {
        trace_rx_start_us = trace_rel_us(abs_us);
    }
    if (trace_rx_count < sizeof(trace_rx_first)) {
        trace_rx_first[trace_rx_count] = value;
    }
    if (trace_rx_count < UINT8_MAX) trace_rx_count++;
    if (decoder->byte_peak_depth > trace_rx_peak_depth) {
        trace_rx_peak_depth = decoder->byte_peak_depth;
    }
}

void ir_trace_on_damaged(uint64_t abs_us, uint32_t read_idx, uint32_t cycle,
                         uint8_t floating_blocks, const InfraredDecoder *decoder)
{
    if (!trace_buf) return;
    if (!trace_turn_has_err) {
        trace_turn_has_err = true;
        trace_turn_err_idx = read_idx;
        trace_turn_err_cycle = cycle;
    }
    push_event(trace_rel_us(abs_us), IR_TRACE_EVT_RX_ERROR,
               0x08u, trace_rx_count, floating_blocks,
               (uint32_t)decoder->r_bg, (uint32_t)ir_effective_q_v(decoder));
}

static int8_t select_checkpoint(uint32_t floor_idx, uint32_t end_idx, uint32_t cap)
{
    if (!trace_buf) return -1;
    uint8_t older_idx = trace_ckpt_head ^ 1u;
    uint8_t newer_idx = trace_ckpt_head;
    const TraceCheckpoint *older = &trace_buf->ckpt[older_idx];
    const TraceCheckpoint *newer = &trace_buf->ckpt[newer_idx];
    if (older->valid && older->obs_idx >= floor_idx && older->obs_idx < end_idx &&
        (end_idx - older->obs_idx) <= cap) {
        return (int8_t)older_idx;
    }
    if (newer->valid && newer->obs_idx >= floor_idx && newer->obs_idx < end_idx &&
        (end_idx - newer->obs_idx) <= cap) {
        return (int8_t)newer_idx;
    }
    return -1;
}

/* Freeze the GPIO5 waveform snapshot immediately on the first receive error
 * (FRAMING / CHECKSUM / OVERRUN) starting from the newest pre-error full
 * InfraredDecoder checkpoint so offline replay reproduces the failure
 * bit-for-bit without post-reject() state mutation. */
void ir_trace_snapshot_on_error(const InfraredObservation *ring, uint32_t ring_capacity,
                                uint32_t read_idx, uint32_t write_idx,
                                const InfraredDecoder *decoder, uint8_t floating_blocks)
{
    if (!trace_buf || !trace_obs_cap || !read_idx) return;
    if ((IrTraceSnapReason)trace_buf->header.snapshot_reason >= IR_TRACE_SNAP_ERROR) return;

    uint32_t safe_oldest = write_idx + 256u > ring_capacity
        ? (write_idx + 256u - ring_capacity) : 0u;
    uint32_t floor_idx = trace_turn_start_idx > safe_oldest ? trace_turn_start_idx : safe_oldest;
    uint32_t end_idx = read_idx;
    if (floor_idx >= end_idx) return;

    uint32_t cap = trace_obs_cap;
    int8_t ckpt_idx = select_checkpoint(floor_idx, end_idx, cap);
    uint32_t start_idx;
    if (ckpt_idx >= 0) {
        start_idx = trace_buf->ckpt[ckpt_idx].obs_idx;
    } else {
        start_idx = end_idx > cap ? end_idx - cap : 0u;
        if (start_idx < floor_idx) start_idx = floor_idx;
    }
    uint32_t count = end_idx - start_idx;
    if (!count) return;
    if (count > cap) {
        start_idx = end_idx - cap;
        count = cap;
        ckpt_idx = -1;
    }

    copy_ring_to_trace_obs(ring, ring_capacity, start_idx, count);

    TraceDecoderSnap snap;
    if (ckpt_idx >= 0) {
        trace_ckpt_frozen = ckpt_idx;
        trace_buf->header.decoder_state_size = (uint16_t)sizeof(InfraredDecoder);
        capture_dec_snap(&snap, &trace_buf->ckpt[ckpt_idx].state,
                         trace_buf->ckpt[ckpt_idx].floating_blocks);
    } else {
        trace_ckpt_frozen = -1;
        trace_buf->header.decoder_state_size = 0u;
        if (start_idx == trace_turn_start_idx) {
            snap = trace_turn_dec;
        } else {
            capture_dec_snap(&snap, decoder, floating_blocks);
        }
    }
    apply_dec_snap(&trace_buf->header, &snap);
    trace_buf->header.snapshot_reason = (uint8_t)IR_TRACE_SNAP_ERROR;
    trace_buf->header.obs_count = (uint16_t)count;
    trace_buf->header.obs_first_index = start_idx;
    trace_buf->header.snap_trigger_cycle = trace_turn_err_cycle;
}

/* Copy up to trace_obs_cap raw observations ONLY while CPU1 is paused
 * (RECEIVE_TRANSMIT or RECEIVE_OFF) so GPIO5 sampling sees zero bus contention. */
void ir_trace_snapshot_paused(const InfraredObservation *ring, uint32_t ring_capacity,
                              uint32_t available, const InfraredDecoder *decoder,
                              uint8_t floating_blocks, bool at_close)
{
    if (!trace_buf || !trace_obs_cap || !available) return;
    IrTraceSnapReason want = IR_TRACE_SNAP_NONE;
    if (trace_turn_has_err) {
        want = IR_TRACE_SNAP_ERROR;
    } else if (trace_turn_has_rx) {
        want = IR_TRACE_SNAP_RX;
    } else if (at_close) {
        want = IR_TRACE_SNAP_QUIET;
    }
    if (want == IR_TRACE_SNAP_NONE || want <= (IrTraceSnapReason)trace_buf->header.snapshot_reason) {
        return;
    }

    uint32_t oldest = available > ring_capacity ? available - ring_capacity : 0u;
    uint32_t floor_idx = trace_turn_start_idx > oldest ? trace_turn_start_idx : oldest;
    if (floor_idx >= available) return;

    uint32_t cap = trace_obs_cap;
    uint32_t end_idx = available;
    uint32_t trigger_cycle = 0u;
    if (want == IR_TRACE_SNAP_ERROR && trace_turn_err_idx >= floor_idx &&
        trace_turn_err_idx <= available) {
        uint32_t post = cap >> 2;
        uint32_t target_end = trace_turn_err_idx + post;
        if (target_end < end_idx) end_idx = target_end;
        trigger_cycle = trace_turn_err_cycle;
    }

    int8_t ckpt_idx = select_checkpoint(floor_idx, end_idx, cap);
    uint32_t start_idx;
    if (ckpt_idx >= 0) {
        start_idx = trace_buf->ckpt[ckpt_idx].obs_idx;
    } else {
        start_idx = end_idx > cap ? end_idx - cap : 0u;
        if (start_idx < floor_idx) start_idx = floor_idx;
    }

    uint32_t count = end_idx - start_idx;
    if (!count) return;
    if (count > cap) {
        start_idx = end_idx - cap;
        count = cap;
        ckpt_idx = -1;
    }

    copy_ring_to_trace_obs(ring, ring_capacity, start_idx, count);

    TraceDecoderSnap snap;
    if (ckpt_idx >= 0) {
        trace_ckpt_frozen = ckpt_idx;
        trace_buf->header.decoder_state_size = (uint16_t)sizeof(InfraredDecoder);
        capture_dec_snap(&snap, &trace_buf->ckpt[ckpt_idx].state,
                         trace_buf->ckpt[ckpt_idx].floating_blocks);
    } else {
        trace_ckpt_frozen = -1;
        trace_buf->header.decoder_state_size = 0u;
        if (start_idx == trace_turn_start_idx) {
            snap = trace_turn_dec;
        } else {
            capture_dec_snap(&snap, decoder, floating_blocks);
        }
    }
    apply_dec_snap(&trace_buf->header, &snap);
    trace_buf->header.snapshot_reason = (uint8_t)want;
    trace_buf->header.obs_count = (uint16_t)count;
    trace_buf->header.obs_first_index = start_idx;
    trace_buf->header.snap_trigger_cycle = trigger_cycle;
}

void ir_trace_note_headroom(uint32_t ring_peak, uint32_t decode_cycles,
                            uint32_t decoded_observations)
{
    if (!trace_buf) return;
    trace_buf->header.ring_peak = (uint16_t)(ring_peak > UINT16_MAX ? UINT16_MAX : ring_peak);
    trace_buf->header.decode_cycles = decode_cycles;
    trace_buf->header.decoded_observations = decoded_observations;
}

void ir_trace_finalize(uint64_t now_us, uint8_t diode_icon, uint32_t tx_pulse_ticks,
                       uint16_t reconfigures, uint16_t overflows, uint16_t framing_errors,
                       const InfraredDecoder *decoder, uint8_t floating_blocks)
{
    if (!trace_buf) return;
    ir_trace_flush_rx();
    uint32_t dur_us = trace_rel_us(now_us);
    push_event(dur_us, IR_TRACE_EVT_CLOSE,
               diode_icon,
               (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks),
               (uint8_t)(framing_errors > UINT8_MAX ? UINT8_MAX : framing_errors),
               (uint32_t)decoder->r_bg, (uint32_t)decoder->q_v_allow);
    linearize_tail();
    if (trace_buf->header.snapshot_reason == IR_TRACE_SNAP_NONE) {
        TraceDecoderSnap snap;
        capture_dec_snap(&snap, decoder, floating_blocks);
        apply_dec_snap(&trace_buf->header, &snap);
    }
    Battery bat = board_battery();
    trace_buf->header.diode_icon = diode_icon;
    trace_buf->header.power_external = bat.external ? 1u : 0u;
    trace_buf->header.battery_mv = bat.millivolts;
    trace_buf->header.rail_mv = board_ir_rail_mv();
    trace_buf->header.final_tx_pulse_ticks =
        (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks);
    trace_buf->header.session_reconfigures = reconfigures;
    trace_buf->header.session_overflows = overflows;
    trace_buf->header.session_framing_errors = framing_errors;
    trace_buf->header.session_duration_us = dur_us;
    compute_crc();
    trace_buf->ready = true;
}

uint32_t infrared_trace_size(void)
{
    if (!trace_buf || !trace_buf->ready) return 0u;
    return (uint32_t)sizeof(IrTraceHeader) +
           (uint32_t)trace_buf->header.event_count * (uint32_t)sizeof(IrTraceEvent) +
           (uint32_t)trace_buf->header.obs_count * (uint32_t)sizeof(InfraredObservation) +
           (uint32_t)trace_buf->header.decoder_state_size +
           (uint32_t)sizeof(uint32_t);
}

bool infrared_trace_read(uint32_t offset, uint8_t *out, uint16_t length)
{
    uint32_t total = infrared_trace_size();
    if (!out || !total || offset > total || length > total - offset) {
        return false;
    }
    const uint8_t *parts[4u + IR_TRACE_MAX_CHUNKS];
    uint32_t sizes[4u + IR_TRACE_MAX_CHUNKS];
    unsigned nparts = 0u;
    parts[nparts] = (const uint8_t *)&trace_buf->header;
    sizes[nparts++] = (uint32_t)sizeof(IrTraceHeader);
    parts[nparts] = (const uint8_t *)trace_buf->events;
    sizes[nparts++] = (uint32_t)trace_buf->header.event_count * (uint32_t)sizeof(IrTraceEvent);
    uint32_t rem_obs = trace_buf->header.obs_count;
    for (unsigned c = 0u; c < trace_obs_num_chunks && rem_obs > 0u; ++c) {
        uint32_t take = rem_obs > IR_TRACE_OBS_CHUNK ? IR_TRACE_OBS_CHUNK : rem_obs;
        parts[nparts] = (const uint8_t *)trace_obs_chunks[c];
        sizes[nparts++] = take * (uint32_t)sizeof(InfraredObservation);
        rem_obs -= take;
    }
    if (trace_buf->header.decoder_state_size && trace_ckpt_frozen >= 0) {
        parts[nparts] = (const uint8_t *)&trace_buf->ckpt[trace_ckpt_frozen].state;
        sizes[nparts++] = (uint32_t)trace_buf->header.decoder_state_size;
    }
    parts[nparts] = (const uint8_t *)&trace_buf->crc32;
    sizes[nparts++] = (uint32_t)sizeof(uint32_t);

    uint32_t pos = 0u;
    uint32_t rem = length;
    uint32_t cur = offset;
    for (unsigned i = 0; i < nparts && rem > 0u; ++i) {
        if (cur < pos + sizes[i]) {
            uint32_t start = cur - pos;
            uint32_t take = sizes[i] - start;
            if (take > rem) take = rem;
            memcpy(out, parts[i] + start, take);
            out += take;
            cur += take;
            rem -= take;
        }
        pos += sizes[i];
    }
    return rem == 0u;
}

void infrared_trace_set_link(uint8_t result, uint8_t phase, uint8_t last_command,
                             uint16_t packets, uint16_t damaged)
{
    if (!trace_buf || !trace_buf->ready) return;
    trace_buf->header.link_result = result;
    trace_buf->header.link_phase = phase;
    trace_buf->header.link_last_command = last_command;
    trace_buf->header.link_packets = packets;
    trace_buf->header.link_damaged = damaged;
    compute_crc();
}
