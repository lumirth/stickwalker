#ifndef STICKWALKER_INFRARED_TRACE_H
#define STICKWALKER_INFRARED_TRACE_H

#include "infrared_decoder.h"
#include <stdint.h>

#define IR_TRACE_MAGIC0 'S'
#define IR_TRACE_MAGIC1 'W'
#define IR_TRACE_MAGIC2 'T'
#define IR_TRACE_MAGIC3 'R'
#define IR_TRACE_VERSION 1u

#define IR_TRACE_MAX_EVENTS 512u
#define IR_TRACE_HEAD_EVENTS 64u
#define IR_TRACE_MAX_OBS 2048u

typedef enum {
    IR_TRACE_SNAP_NONE = 0,
    IR_TRACE_SNAP_QUIET = 1,
    IR_TRACE_SNAP_RX = 2,
    IR_TRACE_SNAP_ERROR = 3,
} IrTraceSnapReason;

typedef enum {
    IR_TRACE_EVT_OPEN = 1,
    IR_TRACE_EVT_TX = 2,
    IR_TRACE_EVT_RX_PACKET = 3,
    IR_TRACE_EVT_RX_ERROR = 4,
    IR_TRACE_EVT_RECONFIG = 5,
    IR_TRACE_EVT_CLOSE = 6,
} IrTraceEventKind;

#pragma pack(push, 1)
typedef struct {
    char magic[4];
    uint8_t version;
    uint8_t snapshot_reason;
    uint8_t diode_icon;
    uint8_t power_external;
    uint16_t battery_mv;
    uint16_t rail_mv;
    char fw_version[16];
    uint8_t fw_build[16];

    /* Exact InfraredDecoder state at the start of the captured observations[] slice. */
    uint8_t snap_floating_blocks;
    uint8_t snap_min_gap;
    uint8_t snap_cal_floating;
    uint8_t snap_direct_pulled;
    uint16_t snap_probe_dur;
    uint16_t snap_probe_flt;
    uint16_t snap_cal_d_ref;
    uint16_t snap_noise_d_ref;
    int32_t snap_r_pd;
    int32_t snap_r_bg;
    int32_t snap_q_v_allow;
    int32_t snap_r_i_allow;
    int32_t snap_r_i_guard;
    uint32_t snap_floating_minimum;
    uint32_t snap_epoch_cycle;

    /* Session outcome & counters. */
    uint8_t link_result;
    uint8_t link_phase;
    uint8_t link_last_command;
    uint8_t final_tx_pulse_ticks;
    uint16_t link_packets;
    uint16_t link_damaged;
    uint16_t session_reconfigures;
    uint16_t session_overflows;
    uint16_t session_framing_errors;
    uint16_t session_dropped_events;
    uint32_t session_duration_us;
    uint16_t event_count;
    uint16_t obs_count;
    uint32_t obs_first_index;
    uint32_t snap_trigger_cycle;
    uint16_t decoder_state_size;
    /* How close the decoder came to losing data: the most observations waiting in
     * the 8192-entry ring, and CPU0 cycles spent decoding over observations decoded. */
    uint16_t ring_peak;
    uint32_t decode_cycles;
    uint32_t decoded_observations;
} IrTraceHeader;

typedef struct {
    uint32_t time_us;
    uint8_t kind;
    uint8_t a;
    uint8_t b;
    uint8_t c;
    uint32_t v0;
    uint32_t v1;
} IrTraceEvent;
#pragma pack(pop)

_Static_assert(sizeof(IrTraceHeader) == 128u, "IR trace header wire size");
_Static_assert(sizeof(IrTraceEvent) == 16u, "IR trace event wire size");

void ir_trace_begin(uint64_t now_us);
void ir_trace_begin_turn(uint32_t start_idx, uint32_t now_cycle,
                         const InfraredDecoder *decoder, uint8_t floating_blocks);
void ir_trace_maybe_checkpoint(uint32_t read_idx, uint32_t now_cycle,
                               const InfraredDecoder *decoder, uint8_t floating_blocks);
void ir_trace_on_open(uint64_t abs_us, uint32_t epoch_cycle, uint8_t floating_blocks,
                      const InfraredDecoder *decoder);
void ir_trace_on_tx(uint64_t abs_us, const uint8_t *bytes, size_t length,
                    uint32_t tx_pulse_ticks, uint32_t duration_us);
void ir_trace_on_reconfig(uint64_t abs_us, uint8_t floating_blocks,
                          const InfraredDecoder *decoder);
void ir_trace_on_overrun(uint64_t abs_us, uint8_t floating_blocks,
                         const InfraredDecoder *decoder);
void ir_trace_on_rx_byte(uint64_t abs_us, uint32_t read_idx, uint32_t completed_cycle,
                         uint8_t value, uint8_t errors, uint8_t floating_blocks,
                         const InfraredDecoder *decoder);
void ir_trace_on_damaged(uint64_t abs_us, uint32_t read_idx, uint32_t cycle,
                         uint8_t floating_blocks, const InfraredDecoder *decoder);
void ir_trace_flush_rx(void);
void ir_trace_snapshot_paused(const InfraredObservation *ring, uint32_t ring_capacity,
                              uint32_t available, const InfraredDecoder *decoder,
                              uint8_t floating_blocks, bool at_close);
void ir_trace_snapshot_on_error(const InfraredObservation *ring, uint32_t ring_capacity,
                                uint32_t read_idx, uint32_t write_idx,
                                const InfraredDecoder *decoder, uint8_t floating_blocks);
void ir_trace_note_headroom(uint32_t ring_peak, uint32_t decode_cycles,
                            uint32_t decoded_observations);
void ir_trace_finalize(uint64_t now_us, uint8_t diode_icon, uint32_t tx_pulse_ticks,
                       uint16_t reconfigures, uint16_t overflows, uint16_t framing_errors,
                       const InfraredDecoder *decoder, uint8_t floating_blocks);

#endif
