#include "infrared.h"
#include "../board.h"
#include "../diagnostics.h"
#include "../display.h"
#include "diode.h"
#include "esp_rom_sys.h"
#include "infrared_decoder.h"
#include "infrared_capture.h"
#include "infrared_calibration.h"
#include "infrared_trace.h"

#include <string.h>
#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_pm.h"
#include "esp_private/esp_clk.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hal/dedic_gpio_cpu_ll.h"
#include "sdkconfig.h"
#include "soc/gpio_reg.h"
#include "soc/io_mux_reg.h"
#include "soc/soc.h"

#if CONFIG_FREERTOS_UNICORE
#error "The infrared sampler needs the second ESP32-S3 core"
#endif
#if CONFIG_ESP_INT_WDT_CHECK_CPU1 || CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1
#error "CPU1 watchdog checks must be disabled while the infrared sampler owns it"
#endif

#define RECEIVE_PIN GPIO_NUM_5
#define GUARD_PIN_A GPIO_NUM_4
#define GUARD_PIN_B GPIO_NUM_6
#define TRANSMIT_PIN GPIO_NUM_46
#define RECEIVE_PIN_MASK (1u << 5)
#define OBSERVATION_CAPACITY INFRARED_CAPTURE_RING_CAPACITY
#define PUBLISH_INTERVAL INFRARED_CAPTURE_BATCH
#define DMA_SYMBOL_CAPACITY 1536u
// The Stick's own 940 nm flashes can saturate its diode and inject deep-bulk
// minority carriers that diffuse out over tens of microseconds. Hold GPIO5
// reverse-biased at 3.3 V until both 70 us after the last flash and 35 us
// after the stop bit, well before the fastest reply at 140 us.
#define TRANSMIT_RECOVERY_CYCLES 16800u
#define TRANSMIT_FRAME_TAIL_CYCLES 8400u
// Pace empty polls on CPU0 using CCOUNT so idle waiting does not contend with
// CPU1's sampler over shared DRAM or IRAM (window traps / esp_timer calls).
// 19200 cycles (80 us) is shorter than one UART byte (86.8 us), far below the
// 140 us reply turnaround, and uses < 2% of the 8192-entry ring in daylight.
#define EMPTY_POLL_PACE_CYCLES 19200u
#define ACTIVE_POLL_PACE_CYCLES 7200u
#define MODE_CHANGE_TIMEOUT_US 25000u
// Cover quiet ripple over several milliseconds, not just one locally quiet
// portion. Short windows admitted false bytes on the physical Stick. Allow
// enough budget for 4096 samples even on slow pads (~800-1000 cycles/sample).
#define NOISE_CALIBRATION_SAMPLES 4096u
#define NOISE_CALIBRATION_TIMEOUT_US 25000u

typedef enum {
    RECEIVE_OFF,
    RECEIVE_LISTEN,
    RECEIVE_TRANSMIT,
    RECEIVE_RECONFIGURE
} ReceiveMode;

_Static_assert(RECEIVE_LISTEN == INFRARED_CAPTURE_LISTEN_MODE, "Assembly listen mode");
_Static_assert(INFRARED_ERROR_ACQUISITION_GAP == (1u << 2), "Assembly timeout flag");

typedef struct {
    volatile uint32_t requested_mode;
    volatile uint32_t actual_mode;
    volatile uint32_t initialization_failed;
    volatile uint32_t write_count;
    volatile uint32_t read_count;
    volatile uint32_t last_transmit_pulse;
    volatile uint32_t transmit_started;
    volatile uint32_t receive_turn;  // Published by CPU0 after draining the ring.
    volatile uint32_t overflow_turn; // Published by CPU1 for the batch it dropped.
    volatile uint32_t requested_floating_blocks;
    uint32_t floating_mux;
    volatile uint32_t probe_result;
    InfraredCalibration calibration;
    uint32_t epoch_cycle;
    uint64_t epoch_us;
    bool epoch_valid;
    _Alignas(8) InfraredObservation observations[OBSERVATION_CAPACITY];
} Receiver;

static DRAM_ATTR Receiver receiver;
static DRAM_ATTR InfraredCaptureStream capture_stream = {
    .write_count = &receiver.write_count,
    .read_count = &receiver.read_count,
    .requested_mode = &receiver.requested_mode,
    .observations = receiver.observations
};
static DRAM_ATTR InfraredObservation overflow_observations[PUBLISH_INTERVAL];
static DRAM_ATTR uint32_t transmit_symbols[INFRARED_MAX_FRAME * 10];
static DRAM_ATTR StaticTask_t worker_control;
static DRAM_ATTR StackType_t worker_stack[4096 / sizeof(StackType_t)];
static TaskHandle_t worker_task;
static rmt_channel_handle_t transmit_channel;
static rmt_encoder_handle_t transmit_encoder;
static bool transmitter_enabled;
static volatile uint64_t transmit_ended_us;
static bool opened;
static InfraredDecoder decoder;
static InfraredCalibration live_calibration;
static uint32_t consumed_cycle;
static uint64_t elapsed_cycles;
static uint64_t elapsed_us;
static uint32_t elapsed_rem;
static uint64_t epoch_us;
static uint64_t last_event_us;
static uint32_t last_empty_poll_cycle;
static bool last_poll_empty;
static bool listen_failed;
static bool guard_pin_a_active;
static bool guard_pin_b_active;
static uint32_t tx_pulse_ticks = 130u;
static uint8_t session_diode_icon;
static uint16_t session_reconfigures;
static uint16_t session_overflows;
static uint16_t session_framing_errors;
static bool session_started;

typedef struct {
    IrTraceHeader header;
    IrTraceEvent events[IR_TRACE_MAX_EVENTS];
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

static IrTraceMeta *trace_buf;
static InfraredObservation *trace_obs;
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

static void trace_capture_dec_snap(TraceDecoderSnap *out, uint8_t floating_blocks)
{
    *out = (TraceDecoderSnap){
        .floating_blocks = floating_blocks,
        .min_gap = decoder.min_gap,
        .cal_floating = decoder.cal_floating ? 1u : 0u,
        .direct_pulled = decoder.direct_pulled ? 1u : 0u,
        .probe_dur = decoder.probe_dur,
        .probe_flt = decoder.probe_flt,
        .cal_d_ref = decoder.cal_d_ref,
        .noise_d_ref = decoder.noise_d_ref,
        .r_pd = decoder.r_pd,
        .r_bg = decoder.r_bg,
        .q_v_allow = decoder.q_v_allow,
        .r_i_allow = decoder.r_i_allow,
        .r_i_guard = decoder.r_i_guard,
        .floating_minimum = decoder.floating_minimum,
    };
}

static void trace_apply_dec_snap(IrTraceHeader *h, const TraceDecoderSnap *s)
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

static void trace_push_event(uint32_t rel_us, IrTraceEventKind kind,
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
        /* Preserve the first IR_TRACE_HEAD_EVENTS (startup/handshake) and ring-buffer
         * the trailing slots so final retries, errors, and CLOSE are never lost. */
        const uint16_t tail_cap = (uint16_t)(IR_TRACE_MAX_EVENTS - IR_TRACE_HEAD_EVENTS);
        trace_buf->events[IR_TRACE_HEAD_EVENTS + trace_tail_write] = ev;
        trace_tail_write = (uint16_t)((trace_tail_write + 1u) % tail_cap);
        trace_tail_wrapped = true;
        if (trace_buf->header.session_dropped_events < UINT16_MAX) {
            trace_buf->header.session_dropped_events++;
        }
    }
}

static void trace_linearize_tail(void)
{
    if (!trace_buf || !trace_tail_wrapped || trace_tail_write == 0u) return;
    const uint16_t tail_cap = (uint16_t)(IR_TRACE_MAX_EVENTS - IR_TRACE_HEAD_EVENTS);
    IrTraceEvent *tail = &trace_buf->events[IR_TRACE_HEAD_EVENTS];
    /* In-place three-reversal rotation by trace_tail_write: O(N), zero extra RAM. */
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

static void trace_flush_rx_burst(void)
{
    if (!trace_rx_count && !trace_rx_errors) return;
    trace_push_event(trace_rx_start_us, IR_TRACE_EVT_RX_PACKET,
                     trace_rx_count ? trace_rx_first[0] : 0u,
                     trace_rx_count, trace_rx_errors,
                     trace_pack4(trace_rx_first, trace_rx_count),
                     (uint32_t)trace_rx_peak_depth);
    trace_rx_count = 0u;
    trace_rx_errors = 0u;
    trace_rx_peak_depth = 0;
}

static void trace_compute_crc(void)
{
    if (!trace_buf) return;
    uint32_t crc = esp_rom_crc32_le(0u, (const uint8_t *)&trace_buf->header,
                                    sizeof(trace_buf->header));
    if (trace_buf->header.event_count) {
        crc = esp_rom_crc32_le(crc, (const uint8_t *)trace_buf->events,
                               (uint32_t)trace_buf->header.event_count * sizeof(IrTraceEvent));
    }
    if (trace_buf->header.obs_count && trace_obs) {
        crc = esp_rom_crc32_le(crc, (const uint8_t *)trace_obs,
                               (uint32_t)trace_buf->header.obs_count * sizeof(InfraredObservation));
    }
    trace_buf->crc32 = crc;
}

/* Copy up to trace_obs_cap raw observations ONLY while CPU1 is paused
 * (RECEIVE_TRANSMIT or RECEIVE_OFF) so GPIO5 sampling sees zero bus contention. */
static void trace_maybe_snapshot_paused(uint32_t available, bool at_close)
{
    if (!trace_buf || !trace_obs || !trace_obs_cap || !available) return;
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

    uint32_t oldest = available > OBSERVATION_CAPACITY ? available - OBSERVATION_CAPACITY : 0u;
    uint32_t floor_idx = trace_turn_start_idx > oldest ? trace_turn_start_idx : oldest;
    if (floor_idx >= available) return;

    uint32_t cap = trace_obs_cap;
    uint32_t end_idx = available;
    uint32_t start_idx;
    uint32_t trigger_cycle = 0u;
    if (want == IR_TRACE_SNAP_ERROR && trace_turn_err_idx >= floor_idx &&
        trace_turn_err_idx <= available) {
        uint32_t post = cap >> 2;
        uint32_t target_end = trace_turn_err_idx + post;
        if (target_end < end_idx) end_idx = target_end;
        start_idx = end_idx > cap ? end_idx - cap : 0u;
        if (start_idx < floor_idx) start_idx = floor_idx;
        trigger_cycle = trace_turn_err_cycle;
    } else {
        start_idx = end_idx > cap ? end_idx - cap : 0u;
        if (start_idx < floor_idx) start_idx = floor_idx;
    }

    uint32_t count = end_idx - start_idx;
    if (!count) return;
    if (count > cap) {
        start_idx = end_idx - cap;
        count = cap;
    }

    uint32_t ring_off = start_idx & (OBSERVATION_CAPACITY - 1u);
    uint32_t first = OBSERVATION_CAPACITY - ring_off;
    if (first > count) first = count;
    memcpy(trace_obs, &receiver.observations[ring_off],
           first * sizeof(InfraredObservation));
    if (count > first) {
        memcpy(trace_obs + first, &receiver.observations[0],
               (count - first) * sizeof(InfraredObservation));
    }

    TraceDecoderSnap snap;
    if (start_idx == trace_turn_start_idx) {
        snap = trace_turn_dec;
    } else {
        trace_capture_dec_snap(&snap, (uint8_t)live_calibration.floating_blocks);
    }
    trace_apply_dec_snap(&trace_buf->header, &snap);
    trace_buf->header.snapshot_reason = (uint8_t)want;
    trace_buf->header.obs_count = (uint16_t)count;
    trace_buf->header.obs_first_index = start_idx;
    trace_buf->header.snap_trigger_cycle = trigger_cycle;
}

/* On a link-ending error (framing or checksum), the protocol may wait ~100 ms
 * before closing IR, which rolls the 8,192-entry ring past the failing packet.
 * Capture the error snapshot once during the quiet idle gap after the packet
 * (never mid-byte, and only while write_count stays well ahead of ring wrap). */
static void trace_maybe_snapshot_error_idle(void)
{
    if (!trace_buf || !trace_turn_has_err ||
        trace_buf->header.snapshot_reason >= IR_TRACE_SNAP_ERROR) {
        return;
    }
    if (decoder.receiving_byte || decoder.pulse.active) {
        return;
    }
    uint32_t avail = __atomic_load_n(&receiver.write_count, __ATOMIC_ACQUIRE);
    uint32_t post = trace_obs_cap >> 2;
    if ((int32_t)(avail - trace_turn_err_idx) >= (int32_t)post) {
        /* Copy only slots that are strictly below avail and >= avail - 4096 so
         * CPU1 cannot wrap over the copied range during the ~25 us SRAM copy. */
        uint32_t safe_end = trace_turn_err_idx + post;
        if (safe_end > avail) safe_end = avail;
        trace_maybe_snapshot_paused(safe_end, false);
    }
}

static void trace_session_begin(void)
{
    if (!trace_buf) {
        trace_buf = heap_caps_malloc(sizeof(IrTraceMeta),
                                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    if (trace_buf && !trace_obs) {
        static const uint16_t caps[] = {IR_TRACE_MAX_OBS, 1024u, 512u};
        for (unsigned i = 0; i < sizeof(caps) / sizeof(caps[0]); ++i) {
            trace_obs = heap_caps_malloc((size_t)caps[i] * sizeof(InfraredObservation),
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
            if (trace_obs) {
                trace_obs_cap = caps[i];
                break;
            }
        }
    }
    trace_start_us = pw_host_now_us();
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

static void trace_session_finalize(void)
{
    if (!trace_buf) return;
    trace_flush_rx_burst();
    uint64_t now_us = pw_host_now_us();
    uint32_t dur_us = trace_rel_us(now_us);
    trace_push_event(dur_us, IR_TRACE_EVT_CLOSE,
                     session_diode_icon,
                     (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks),
                     (uint8_t)(session_framing_errors > UINT8_MAX ? UINT8_MAX : session_framing_errors),
                     (uint32_t)decoder.r_bg, (uint32_t)decoder.q_v_allow);
    trace_linearize_tail();
    if (trace_buf->header.snapshot_reason == IR_TRACE_SNAP_NONE) {
        TraceDecoderSnap snap;
        trace_capture_dec_snap(&snap, (uint8_t)live_calibration.floating_blocks);
        trace_apply_dec_snap(&trace_buf->header, &snap);
    }
    Battery bat = board_battery();
    trace_buf->header.diode_icon = session_diode_icon;
    trace_buf->header.power_external = bat.external ? 1u : 0u;
    trace_buf->header.battery_mv = bat.millivolts;
    trace_buf->header.rail_mv = board_ir_rail_mv();
    trace_buf->header.final_tx_pulse_ticks =
        (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks);
    trace_buf->header.session_reconfigures = session_reconfigures;
    trace_buf->header.session_overflows = session_overflows;
    trace_buf->header.session_framing_errors = session_framing_errors;
    trace_buf->header.session_duration_us = dur_us;
    trace_compute_crc();
    trace_buf->ready = true;
}

uint32_t infrared_trace_size(void)
{
    if (!trace_buf || !trace_buf->ready) return 0u;
    return (uint32_t)sizeof(IrTraceHeader) +
           (uint32_t)trace_buf->header.event_count * (uint32_t)sizeof(IrTraceEvent) +
           (uint32_t)trace_buf->header.obs_count * (uint32_t)sizeof(InfraredObservation) +
           (uint32_t)sizeof(uint32_t);
}

bool infrared_trace_read(uint32_t offset, uint8_t *out, uint16_t length)
{
    uint32_t total = infrared_trace_size();
    if (!out || !total || offset > total || length > total - offset) {
        return false;
    }
    const uint8_t *parts[4] = {
        (const uint8_t *)&trace_buf->header,
        (const uint8_t *)trace_buf->events,
        (const uint8_t *)trace_obs,
        (const uint8_t *)&trace_buf->crc32,
    };
    const uint32_t sizes[4] = {
        (uint32_t)sizeof(IrTraceHeader),
        (uint32_t)trace_buf->header.event_count * (uint32_t)sizeof(IrTraceEvent),
        (uint32_t)trace_buf->header.obs_count * (uint32_t)sizeof(InfraredObservation),
        (uint32_t)sizeof(uint32_t),
    };
    uint32_t pos = 0u;
    uint32_t rem = length;
    uint32_t cur = offset;
    for (unsigned i = 0; i < 4u && rem > 0u; ++i) {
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
    trace_compute_crc();
}

#if CONFIG_PM_ENABLE
static esp_pm_lock_handle_t cpu_clock_lock;
static esp_pm_lock_handle_t peripheral_clock_lock;
static esp_pm_lock_handle_t awake_lock;
#endif

static inline __attribute__((always_inline)) uint32_t cycle_count(void)
{
    uint32_t cycles;
    __asm__ volatile("rsr.ccount %0" : "=a"(cycles));
    return cycles;
}

static inline __attribute__((always_inline)) uint32_t acquire_word(volatile uint32_t *word)
{
    return __atomic_load_n(word, __ATOMIC_ACQUIRE);
}

static inline __attribute__((always_inline)) void publish_word(volatile uint32_t *word,
                                                              uint32_t value)
{
    __atomic_store_n(word, value, __ATOMIC_RELEASE);
}

static inline __attribute__((always_inline)) void charge_node(void)
{
    REG_WRITE(GPIO_ENABLE_W1TS_REG, RECEIVE_PIN_MASK);
    REG_WRITE(IO_MUX_GPIO5_REG, receiver.floating_mux);
    __asm__ volatile("memw");
}

static bool wait_for_mode(ReceiveMode mode, uint32_t timeout_us)
{
    uint32_t started = cycle_count();
    uint32_t timeout_cycles = timeout_us * (INFRARED_CPU_HZ / 1000000u);
    while (acquire_word(&receiver.actual_mode) != (uint32_t)mode) {
        if (acquire_word(&receiver.initialization_failed) ||
            cycle_count() - started >= timeout_cycles) {
            return false;
        }
        if (cycle_count() - started >= 480000u) {
            vTaskDelay(1);
        } else {
            // Pace short mode handoffs with CCOUNT instead of taskYIELD() so
            // CPU0 does not hammer IRAM/APB (SYSTEM_CPU_INTR_FROM_CPU_0) while
            // CPU1 finishes its active capture batch.
            uint32_t wait_until = cycle_count() + 1200u;
            while ((int32_t)(wait_until - cycle_count()) > 0) {
            }
        }
    }
    return true;
}

static inline __attribute__((always_inline)) void set_capture_window(InfraredCaptureSettings *capture,
                                                                    uint32_t floating_blocks)
{
    const uint32_t reads_per_block = INFRARED_POLL_BLOCK_CYCLES / INFRARED_POLL_PAIR_CYCLES;
    capture->floating_reads = floating_blocks ? floating_blocks * reads_per_block - 1u : 0;
    capture->pulled_reads = (INFRARED_MEASUREMENT_BLOCKS - floating_blocks) * reads_per_block - 3u;
}

static void IRAM_ATTR __attribute__((noinline)) capture_loop(void)
{
    InfraredCalibration calibration = receiver.calibration;
    InfraredCaptureSettings capture = {
        .floating_mux = receiver.floating_mux,
        .previous_release = 0
    };
    set_capture_window(&capture, calibration.floating_blocks);
    uint32_t write_count = receiver.write_count;
    uint8_t next_flags = INFRARED_OBSERVATION_REARM;

    charge_node();
    uint32_t charged_at = cycle_count();
    while (cycle_count() - charged_at < INFRARED_RECHARGE_CYCLES) {
    }

    for (;;) {
        ReceiveMode requested = (ReceiveMode)acquire_word(&receiver.requested_mode);
        if (requested == RECEIVE_OFF) {
            break;
        }
        if (requested == RECEIVE_RECONFIGURE) {
            calibration.floating_blocks = acquire_word(&receiver.requested_floating_blocks);
            set_capture_window(&capture, calibration.floating_blocks);
            capture.previous_release = 0;
            next_flags |= INFRARED_OBSERVATION_RECONFIGURE;
            uint32_t expected = RECEIVE_RECONFIGURE;
            __atomic_compare_exchange_n(&receiver.requested_mode, &expected, RECEIVE_LISTEN,
                                        false, __ATOMIC_RELEASE, __ATOMIC_RELAXED);
            publish_word(&receiver.actual_mode, RECEIVE_LISTEN);
            continue;
        }
        if (requested == RECEIVE_TRANSMIT) {
            charge_node();
            publish_word(&receiver.write_count, write_count);
            publish_word(&receiver.actual_mode, RECEIVE_TRANSMIT);

            uint32_t waiting_since = cycle_count();
            while ((dedic_gpio_cpu_ll_read_in() & 2u) == 0) {
                if (acquire_word(&receiver.requested_mode) != RECEIVE_TRANSMIT) {
                    break;
                }
                if (cycle_count() - waiting_since >= 2400000u) {
                    publish_word(&receiver.transmit_started, 2);
                    publish_word(&receiver.requested_mode, RECEIVE_LISTEN);
                    break;
                }
            }

            if (acquire_word(&receiver.requested_mode) == RECEIVE_TRANSMIT) {
                uint32_t first_pulse = cycle_count();
                uint32_t rearm_after = receiver.last_transmit_pulse;
                publish_word(&receiver.transmit_started, 1);
                while (cycle_count() - first_pulse < rearm_after) {
                    if (acquire_word(&receiver.requested_mode) != RECEIVE_TRANSMIT) {
                        break;
                    }
                }
                if (acquire_word(&receiver.requested_mode) == RECEIVE_TRANSMIT) {
                    publish_word(&receiver.requested_mode, RECEIVE_LISTEN);
                }
            }

            capture.previous_release = 0;
            next_flags |= INFRARED_OBSERVATION_REARM;
            uint32_t target_blocks = acquire_word(&receiver.requested_floating_blocks);
            if (calibration.ready && calibration.floating_blocks != target_blocks) {
                calibration.floating_blocks = target_blocks;
                set_capture_window(&capture, calibration.floating_blocks);
                next_flags |= INFRARED_OBSERVATION_RECONFIGURE;
            }
            publish_word(&receiver.actual_mode, RECEIVE_LISTEN);
            continue;
        }

        uint32_t turn = acquire_word(&receiver.receive_turn);
        bool ring_has_room = write_count - acquire_word(&receiver.read_count) <=
                             OBSERVATION_CAPACITY - PUBLISH_INTERVAL;
        InfraredObservation *records = ring_has_room
            ? &receiver.observations[write_count & (OBSERVATION_CAPACITY - 1u)]
            : overflow_observations;

        if (calibration.ready && !next_flags && ring_has_room) {
            capture.stream = &capture_stream;
            infrared_capture_batch(records, &capture);
            capture.stream = NULL;
            write_count = acquire_word(&receiver.write_count);
            continue;
        }

        infrared_capture_batch(records, &capture);
        records[0].flags |= next_flags;
        next_flags = 0;
        if (ring_has_room) {
            write_count += PUBLISH_INTERVAL;
            publish_word(&receiver.write_count, write_count);
        } else {
            publish_word(&receiver.overflow_turn, turn);
            next_flags = INFRARED_OBSERVATION_REARM;
        }

        if (!calibration.ready) {
            if (calibration.probe_batches == 1u || calibration.probe_batches == 2u) {
                unsigned base = (calibration.probe_batches - 1u) * PUBLISH_INTERVAL;
                for (unsigned index = 0; index < PUBLISH_INTERVAL; index++) {
                    calibration.probe_dur[base + index] = records[index].duration;
                    calibration.probe_flt[base + index] = records[index].floating_cycles;
                }
                if (calibration.probe_batches == 1u) {
                    calibration.probe_batches = 2u;
                } else {
                    infrared_calibration_finish_probe(&calibration);
                    uint32_t packed = (uint32_t)calibration.probe_median_dur |
                                      ((uint32_t)calibration.probe_median_flt << 16);
                    publish_word(&receiver.probe_result, packed);
                    calibration.floating_blocks = calibration.settled_blocks;
                    set_capture_window(&capture, calibration.floating_blocks);
                    next_flags |= INFRARED_OBSERVATION_RECONFIGURE;
                    calibration.probe_batches = 3u;
                    calibration.ready = true;
                    publish_word(&receiver.requested_floating_blocks, calibration.floating_blocks);
                }
            } else {
                uint32_t longest = 0;
                bool deadzone = true;
                for (unsigned index = 0; index < PUBLISH_INTERVAL; index++) {
                    if (records[index].duration > longest) {
                        longest = records[index].duration;
                    }
                    if (!records[index].floating_cycles ||
                        records[index].duration > records[index].floating_cycles + 10u) {
                        deadzone = false;
                    }
                }
                uint32_t previous_blocks = calibration.floating_blocks;
                infrared_calibration_observe(&calibration, longest, deadzone);
                if (calibration.floating_blocks != previous_blocks) {
                    set_capture_window(&capture, calibration.floating_blocks);
                    next_flags |= INFRARED_OBSERVATION_RECONFIGURE;
                }
                if (calibration.ready) {
                    if (calibration.floating_blocks > 0u && calibration.probe_batches == 0u) {
                        /* Deterministic 16-sample direct-pulled pad probe (~10-40 us)
                         * measures exact pull-down rate r_pd with maximum lever arm,
                         * zero floating-crossing ambiguity under 100/120 Hz flicker,
                         * and zero dependence on CPU0 bus stalls. */
                        calibration.settled_blocks = calibration.floating_blocks;
                        calibration.floating_blocks = 0u;
                        set_capture_window(&capture, 0u);
                        next_flags |= INFRARED_OBSERVATION_RECONFIGURE;
                        calibration.probe_batches = 1u;
                        calibration.ready = false;
                    } else {
                        publish_word(&receiver.requested_floating_blocks, calibration.floating_blocks);
                    }
                }
            }
        }
    }

    publish_word(&receiver.write_count, write_count);
    receiver.calibration = calibration;
    charge_node();
}

static void capture_worker(void *unused)
{
    (void)unused;
    const int pins[] = { RECEIVE_PIN, TRANSMIT_PIN };
    dedic_gpio_bundle_config_t configuration = {
        .gpio_array = pins,
        .array_size = 2,
        .flags = { .in_en = 1 }
    };
    dedic_gpio_bundle_handle_t inputs;
    if (dedic_gpio_new_bundle(&configuration, &inputs) != ESP_OK) {
        publish_word(&receiver.initialization_failed, 1);
        vTaskDelete(NULL);
        return;
    }

    uint32_t input_offset;
    dedic_gpio_get_in_offset(inputs, &input_offset);
    if (input_offset != 0) {
        dedic_gpio_del_bundle(inputs);
        publish_word(&receiver.initialization_failed, 1);
        vTaskDelete(NULL);
        return;
    }

    portMUX_TYPE interrupt_lock = portMUX_INITIALIZER_UNLOCKED;
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        while (acquire_word(&receiver.requested_mode) != RECEIVE_OFF) {
            if (!receiver.epoch_valid) {
                receiver.epoch_us = esp_timer_get_time();
                receiver.epoch_cycle = cycle_count();
                receiver.epoch_valid = true;
            }
            portENTER_CRITICAL(&interrupt_lock);
            publish_word(&receiver.actual_mode, RECEIVE_LISTEN);
            capture_loop();
            portEXIT_CRITICAL(&interrupt_lock);
        }
        publish_word(&receiver.actual_mode, RECEIVE_OFF);
    }
}

static bool IRAM_ATTR transmit_done(rmt_channel_handle_t channel,
                                    const rmt_tx_done_event_data_t *event, void *context)
{
    (void)channel;
    (void)event;
    (void)context;
    transmit_ended_us = esp_timer_get_time();
    return false;
}

static bool initialize_transmitter(void)
{
    if (transmit_channel) {
        return true;
    }
    rmt_tx_channel_config_t channel_configuration = {
        .gpio_num = TRANSMIT_PIN,
        .clk_src = RMT_CLK_SRC_APB,
        .resolution_hz = 80000000,
        .mem_block_symbols = DMA_SYMBOL_CAPACITY,
        .trans_queue_depth = 1,
        .intr_priority = 1,
        .flags = { .with_dma = 1, .io_loop_back = 1 }
    };
    if (rmt_new_tx_channel(&channel_configuration, &transmit_channel) != ESP_OK) {
        return false;
    }
    rmt_copy_encoder_config_t encoder_configuration = {};
    if (rmt_new_copy_encoder(&encoder_configuration, &transmit_encoder) != ESP_OK) {
        rmt_del_channel(transmit_channel);
        transmit_channel = NULL;
        return false;
    }
    const rmt_tx_event_callbacks_t callbacks = {.on_trans_done = transmit_done};
    if (rmt_tx_register_event_callbacks(transmit_channel, &callbacks, NULL) == ESP_OK) return true;
    rmt_del_channel(transmit_channel);
    rmt_del_encoder(transmit_encoder);
    transmit_channel = NULL;
    transmit_encoder = NULL;
    return false;
}

static void release_guard_pin(gpio_num_t pin, bool *active)
{
    if (*active) {
        gpio_set_direction(pin, GPIO_MODE_DISABLE);
        gpio_set_pull_mode(pin, GPIO_FLOATING);
        *active = false;
    }
}

static void release_receive_pin(void)
{
    /* Clamp idle GPIO5 through internal pull-down so bright sunlight cannot
     * drive the BPV10NF cathode below -0.3 V into the negative ESD clamp. */
    gpio_set_direction(RECEIVE_PIN, GPIO_MODE_INPUT);
    gpio_set_pull_mode(RECEIVE_PIN, GPIO_PULLDOWN_ONLY);
    release_guard_pin(GUARD_PIN_A, &guard_pin_a_active);
    release_guard_pin(GUARD_PIN_B, &guard_pin_b_active);
}

/* On the StickS3 PCB (K150 schematic: U20 pins 9/10/11, CN1 pins 11/13/15,
 * CN2 pins 14/15/16), GPIO4 and GPIO6 flank GPIO5 on both sides all the way
 * from the ESP32-S3 die through CN1 (shielding from LED_TX on CN1 pin 16) to
 * the Hat2 header. Ground each open pin as a passive coplanar shield trace;
 * never drive a pin if anything external pulls it high or low. */
static void probe_and_ground_guard(gpio_num_t pin, bool *active)
{
    if (REG_READ(GPIO_ENABLE_REG) & (1u << (unsigned)pin)) {
        return;
    }
    gpio_set_direction(pin, GPIO_MODE_INPUT);
    gpio_set_pull_mode(pin, GPIO_PULLDOWN_ONLY);
    esp_rom_delay_us(50);
    bool pulls_low = !gpio_get_level(pin);
    gpio_set_pull_mode(pin, GPIO_PULLUP_ONLY);
    esp_rom_delay_us(50);
    bool pulls_high = gpio_get_level(pin);
    gpio_set_pull_mode(pin, GPIO_FLOATING);
    if (pulls_low && pulls_high) {
        gpio_set_level(pin, 0);
        gpio_set_direction(pin, GPIO_MODE_OUTPUT);
        *active = true;
    }
}

static void enable_guard_pins(void)
{
    probe_and_ground_guard(GUARD_PIN_A, &guard_pin_a_active);
    probe_and_ground_guard(GUARD_PIN_B, &guard_pin_b_active);
}

static void rearm_receive_turn(uint32_t consumed)
{
    publish_word(&receiver.read_count, consumed);
    publish_word(&receiver.receive_turn, receiver.receive_turn + 1u);
    last_poll_empty = false;
    live_calibration.ready = true;
    live_calibration.dark_streak = 0;
    live_calibration.dark_longest = 0;
    live_calibration.bright_streak = 0;
    live_calibration.bright_longest = 0;
    live_calibration.deadzone_streak = 0;
    infrared_decoder_rearm(&decoder);
    trace_turn_start_idx = consumed;
    trace_turn_has_rx = false;
    trace_turn_has_err = false;
    trace_turn_err_idx = 0u;
    trace_turn_err_cycle = 0u;
    trace_capture_dec_snap(&trace_turn_dec, (uint8_t)live_calibration.floating_blocks);
}

static void measure_receiver_noise(void)
{
    const uint32_t started = cycle_count();
    const uint32_t timeout_cycles = NOISE_CALIBRATION_TIMEOUT_US * (INFRARED_CPU_HZ / 1000000u);
    unsigned clean_start = 0;
    unsigned scanned = 0;
    uint32_t published;
    do {
        published = acquire_word(&receiver.write_count);
        // No records can be overwritten until read_count advances. Measure
        // only after the last capture-window change, not a fixed skip count.
        for (; scanned < published; ++scanned) {
            if (receiver.observations[scanned].flags) clean_start = scanned + 1;
        }
        if (published - clean_start >= NOISE_CALIBRATION_SAMPLES ||
            published >= OBSERVATION_CAPACITY - 2048u) {
            break;
        }
        // Pace from flash/I-cache using CCOUNT (zero IRAM/APB traffic) so CPU0
        // never perturbs CPU1's sampler during startup noise calibration itself.
        uint32_t pause_until = cycle_count() + 48000u; // 200 us
        while ((int32_t)(pause_until - cycle_count()) > 0) {
        }
    } while ((uint32_t)(cycle_count() - started) < timeout_cycles);
    uint32_t settled_blocks = acquire_word(&receiver.requested_floating_blocks);
    uint32_t probe_packed = acquire_word(&receiver.probe_result);
    infrared_decoder_set_pad_probe(&decoder, settled_blocks,
                                   (uint16_t)(probe_packed & 0xffffu),
                                   (uint16_t)(probe_packed >> 16));
    if (published > clean_start) {
        infrared_decoder_measure_noise(&decoder, receiver.observations + clean_start,
                                       published - clean_start);
    }
    // Seed background_ready and floating_minimum from the trailing quiet window
    // without re-running live quiet analysis across all 4096 samples while CPU1
    // continues filling the ring.
    unsigned position = published > clean_start + 256u ? published - 256u : clean_start;
    while (position < published) {
        unsigned consumed;
        InfraredDecodedByte ignored;
        infrared_decoder_consume(&decoder, receiver.observations + position,
                                 published - position, &consumed, &ignored);
        position += consumed;
    }
    if (published) {
        uint32_t cycle = receiver.observations[published - 1].end_cycle;
        uint32_t delta = cycle - consumed_cycle;
        consumed_cycle = cycle;
        elapsed_cycles += delta;
        uint32_t sum = elapsed_rem + delta;
        elapsed_us += sum / 240u;
        elapsed_rem = sum % 240u;
    }
    // Keep the measured background, but start the first receive turn cleanly.
    rearm_receive_turn(published);
}

bool infrared_open(void)
{
    if (opened) {
        return true;
    }
    if (acquire_word(&receiver.initialization_failed)) {
        return false;
    }

#if CONFIG_PM_ENABLE
    bool clocks_acquired = false;
    if ((!cpu_clock_lock && esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "infrared_cpu", &cpu_clock_lock) != ESP_OK) ||
        (!peripheral_clock_lock && esp_pm_lock_create(ESP_PM_APB_FREQ_MAX, 0, "infrared_bus", &peripheral_clock_lock) != ESP_OK) ||
        (!awake_lock && esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "infrared_awake", &awake_lock) != ESP_OK)) {
        goto failed;
    }
    esp_pm_lock_acquire(cpu_clock_lock);
    esp_pm_lock_acquire(peripheral_clock_lock);
    esp_pm_lock_acquire(awake_lock);
    clocks_acquired = true;
#endif

    if (esp_clk_cpu_freq() != INFRARED_CPU_HZ) {
        goto failed;
    }
    gpio_config_t receive_configuration = {
        .pin_bit_mask = 1ULL << RECEIVE_PIN,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE
    };
    if (gpio_config(&receive_configuration) != ESP_OK ||
        gpio_set_drive_capability(RECEIVE_PIN, GPIO_DRIVE_CAP_3) != ESP_OK ||
        gpio_set_level(RECEIVE_PIN, 1) != ESP_OK) {
        goto failed;
    }
    enable_guard_pins();
    tx_pulse_ticks = 130u;
    if (!initialize_transmitter() || rmt_enable(transmit_channel) != ESP_OK) {
        goto failed;
    }
    transmitter_enabled = true;
    gpio_input_enable(TRANSMIT_PIN);

    receiver.write_count = 0;
    receiver.read_count = 0;
    receiver.receive_turn = 1;
    receiver.overflow_turn = 0;
    receiver.epoch_valid = false;
    receiver.calibration = (InfraredCalibration){
        .floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS
    };
    receiver.requested_floating_blocks = INFRARED_INITIAL_FLOAT_BLOCKS;
    receiver.probe_result = 0;
    receiver.floating_mux = REG_READ(IO_MUX_GPIO5_REG) & ~(FUN_PD | FUN_PU | FILTER_EN);
    infrared_decoder_init(&decoder);

    if (!worker_task) {
        worker_task = xTaskCreateStaticPinnedToCore(capture_worker, "infrared", sizeof(worker_stack),
                                                   NULL, configMAX_PRIORITIES - 2,
                                                   worker_stack, &worker_control, 1);
        if (!worker_task) {
            goto failed;
        }
    }
    publish_word(&receiver.requested_mode, RECEIVE_LISTEN);
    xTaskNotifyGive(worker_task);
    if (!wait_for_mode(RECEIVE_LISTEN, MODE_CHANGE_TIMEOUT_US)) {
        goto failed;
    }

    epoch_us = receiver.epoch_us;
    consumed_cycle = receiver.epoch_cycle;
    elapsed_cycles = 0;
    elapsed_us = 0;
    elapsed_rem = 0;
    last_event_us = epoch_us;
    last_poll_empty = false;
    listen_failed = false;
    measure_receiver_noise();
    live_calibration = (InfraredCalibration){
        .floating_blocks = acquire_word(&receiver.requested_floating_blocks),
        .ready = true
    };
    trace_prev_blocks = (uint8_t)live_calibration.floating_blocks;
    trace_capture_dec_snap(&trace_turn_dec, trace_prev_blocks);
    if (trace_buf) {
        trace_buf->header.snap_epoch_cycle = receiver.epoch_cycle;
    }
    trace_push_event(trace_rel_us(epoch_us + elapsed_us), IR_TRACE_EVT_OPEN,
                     trace_prev_blocks, decoder.min_gap,
                     (uint8_t)(decoder.cal_d_ref > 2040u ? 255u : (decoder.cal_d_ref >> 3)),
                     (uint32_t)decoder.r_bg, (uint32_t)decoder.q_v_allow);
    opened = true;
    return true;

failed:
    publish_word(&receiver.requested_mode, RECEIVE_OFF);
    if (worker_task && !acquire_word(&receiver.initialization_failed)) {
        xTaskNotifyGive(worker_task);
        if (!wait_for_mode(RECEIVE_OFF, MODE_CHANGE_TIMEOUT_US)) {
            opened = true;
            return false;
        }
    }
    if (transmitter_enabled) {
        rmt_disable(transmit_channel);
        transmitter_enabled = false;
    }
    release_receive_pin();
#if CONFIG_PM_ENABLE
    if (clocks_acquired) {
        esp_pm_lock_release(cpu_clock_lock);
        esp_pm_lock_release(peripheral_clock_lock);
        esp_pm_lock_release(awake_lock);
    }
#endif
    return false;
}

bool infrared_close(void)
{
    if (!opened) {
        return true;
    }
    publish_word(&receiver.requested_mode, RECEIVE_OFF);
    xTaskNotifyGive(worker_task);
    if (!wait_for_mode(RECEIVE_OFF, MODE_CHANGE_TIMEOUT_US)) {
        return false;
    }
    release_receive_pin();
    if (transmitter_enabled) {
        rmt_disable(transmit_channel);
        transmitter_enabled = false;
    }
    opened = false;
#if CONFIG_PM_ENABLE
    esp_pm_lock_release(cpu_clock_lock);
    esp_pm_lock_release(peripheral_clock_lock);
    esp_pm_lock_release(awake_lock);
#endif
    return true;
}

static inline void account_for_cycles(uint32_t cycle)
{
    uint32_t delta = cycle - consumed_cycle;
    consumed_cycle = cycle;
    elapsed_cycles += delta;
    /* Exact 32-bit incremental microsecond accumulator (avoids 64-bit __udivdi3
     * on every byte and quiet event; safe up to delta < 2^32 - 240 = 17.8 s). */
    uint32_t sum = elapsed_rem + delta;
    if (__builtin_expect(sum >= elapsed_rem, 1)) {
        elapsed_us += sum / 240u;
        elapsed_rem = sum % 240u;
    } else {
        uint64_t full = (uint64_t)elapsed_rem + delta;
        elapsed_us += full / 240u;
        elapsed_rem = (uint32_t)(full % 240u);
    }
}

static inline uint64_t elapsed_us_minus(uint32_t back_cycles)
{
    uint32_t back_us = back_cycles / 240u;
    uint32_t back_rem = back_cycles % 240u;
    if (back_rem <= elapsed_rem) {
        return epoch_us + elapsed_us - back_us;
    }
    return epoch_us + elapsed_us - back_us - 1u;
}

static void discard_observations(void)
{
    uint32_t available = acquire_word(&receiver.write_count);
    if (available != receiver.read_count) {
        unsigned last = (available - 1u) & (OBSERVATION_CAPACITY - 1u);
        account_for_cycles(receiver.observations[last].end_cycle);
    }
    rearm_receive_turn(available);
}

void infrared_set_tx_pulse_ticks(uint32_t ticks)
{
    tx_pulse_ticks = ticks;
}

bool infrared_transmit(const uint8_t *bytes, size_t length, uint64_t *ended_us)
{
    if (!opened || !bytes || !length || length > INFRARED_MAX_FRAME) {
        return false;
    }
    uint32_t last_pulse;
    uint32_t total_ticks;
    size_t symbol_count = infrared_encode_frame_width(bytes, length, transmit_symbols,
                                                      INFRARED_MAX_FRAME * 10u,
                                                      tx_pulse_ticks,
                                                      &last_pulse, &total_ticks);
    if (!symbol_count || symbol_count + 1u > DMA_SYMBOL_CAPACITY) {
        return false;
    }

    uint32_t after_last_pulse = last_pulse * 3u + TRANSMIT_RECOVERY_CYCLES;
    uint32_t after_frame = total_ticks * 3u + TRANSMIT_FRAME_TAIL_CYCLES;
    receiver.last_transmit_pulse = after_last_pulse > after_frame ? after_last_pulse : after_frame;
    receiver.transmit_started = 0;
    publish_word(&receiver.requested_mode, RECEIVE_TRANSMIT);
    if (!wait_for_mode(RECEIVE_TRANSMIT, MODE_CHANGE_TIMEOUT_US)) {
        return false;
    }
    /* Transmitting takes ownership of the half-duplex port. Samples from
     * the previous receive turn cannot belong to the next reply. CPU1 is now
     * paused in RECEIVE_TRANSMIT, so snapshotting the ring has zero impact. */
    trace_flush_rx_burst();
    trace_maybe_snapshot_paused(acquire_word(&receiver.write_count), false);
    discard_observations();
    rmt_transmit_config_t configuration = {
        .loop_count = 0,
        .flags = { .eot_level = 0 }
    };
    transmit_ended_us = 0;
    esp_err_t result = rmt_transmit(transmit_channel, transmit_encoder, transmit_symbols,
                                     symbol_count * sizeof(uint32_t), &configuration);
    if (result != ESP_OK || rmt_tx_wait_all_done(transmit_channel, 30) != ESP_OK) {
        rmt_disable(transmit_channel);
        transmitter_enabled = false;
        publish_word(&receiver.requested_mode, RECEIVE_LISTEN);
        return false;
    }
    if (acquire_word(&receiver.transmit_started) != 1) {
        return false;
    }
    /* The packet has left the emitter, so the peer may act on it: a final
     * acknowledgement commits a transfer on the cartridge. Report it as sent
     * even if the receiver is slow to listen again; the next receive turn
     * fails instead. */
    *ended_us = transmit_ended_us ? transmit_ended_us : pw_host_now_us();
    trace_push_event(trace_rel_us(*ended_us), IR_TRACE_EVT_TX,
                     bytes[0],
                     (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks),
                     (uint8_t)(length > UINT8_MAX ? UINT8_MAX : length),
                     trace_pack4(bytes, length),
                     (total_ticks + 40u) / 80u);
    listen_failed = !wait_for_mode(RECEIVE_LISTEN, MODE_CHANGE_TIMEOUT_US);
    last_poll_empty = false;
    return true;
}

static inline __attribute__((always_inline)) bool infrared_receive_impl(InfraredEvent *event)
{
    if (!opened || !event) {
        return false;
    }
    if (listen_failed) {
        listen_failed = false;
        *event = (InfraredEvent){.time_us = pw_host_now_us(), .errors = INFRARED_ERROR_OVERRUN,
                                 .kind = INFRARED_EVENT_BYTE};
        last_event_us = event->time_us;
        return true;
    }
    uint32_t pace = (decoder.receiving_byte || decoder.pulse.active)
        ? ACTIVE_POLL_PACE_CYCLES : EMPTY_POLL_PACE_CYCLES;
    if (last_poll_empty && !decoder.ready_count &&
        (uint32_t)(cycle_count() - last_empty_poll_cycle) < pace) {
        return false;
    }
    if (acquire_word(&receiver.overflow_turn) == receiver.receive_turn) {
        if (session_overflows < UINT16_MAX) session_overflows++;
        trace_push_event(trace_rel_us(epoch_us + elapsed_us), IR_TRACE_EVT_RX_ERROR,
                         INFRARED_ERROR_OVERRUN, trace_rx_count,
                         (uint8_t)live_calibration.floating_blocks,
                         (uint32_t)decoder.r_bg, (uint32_t)decoder.q_v_allow);
        if (trace_rx_errors < UINT8_MAX) trace_rx_errors++;
        trace_flush_rx_burst();
        discard_observations();
        event->value = 0;
        event->errors = INFRARED_ERROR_OVERRUN;
        event->kind = INFRARED_EVENT_BYTE;
        event->time_us = epoch_us + elapsed_us;
        last_event_us = event->time_us;
        return true;
    }

    uint32_t read_count = receiver.read_count;
    uint32_t available = acquire_word(&receiver.write_count);
    uint32_t last_cycle = consumed_cycle;
    bool progressed = read_count != available;
    while (read_count != available || decoder.ready_count) {
        unsigned offset = read_count & (OBSERVATION_CAPACITY - 1u);
        unsigned count = available - read_count;
        if (count > 256u) {
            count = 256u;
        }
        if (count > OBSERVATION_CAPACITY - offset) {
            count = OBSERVATION_CAPACITY - offset;
        }
        unsigned consumed = 0;
        InfraredDecodedByte decoded;
        const InfraredObservation *observations = &receiver.observations[offset];
        bool received = infrared_decoder_consume(&decoder, observations, count, &consumed, &decoded);
        if (consumed > 0u) {
            read_count += consumed;
            last_cycle = observations[consumed - 1u].end_cycle;
            publish_word(&receiver.read_count, read_count);
            if (__builtin_expect(decoder.last_batch_fast_floating, 0)) {
                /* Every observation in this batch was verified by enqueue_floating_batch()
                 * to have flags == 0, floating_cycles == 0, and duration < 512, so none
                 * can reconfigure, time out, or advance any calibration streak. */
                if (__builtin_expect((live_calibration.dark_streak |
                                      live_calibration.deadzone_streak |
                                      live_calibration.bright_streak) != 0u, 0)) {
                    live_calibration.dark_streak = 0;
                    live_calibration.dark_longest = 0;
                    live_calibration.deadzone_streak = 0;
                    live_calibration.bright_streak = 0;
                    live_calibration.bright_longest = 0;
                }
            } else {
            bool adapt_allowed = !received || (decoded.errors & INFRARED_ERROR_ACQUISITION_GAP);
            bool idle = decoder.background_ready && !decoder.receiving_byte && !decoder.pulse.active;
            bool need_bright = live_calibration.floating_blocks < INFRARED_INITIAL_FLOAT_BLOCKS;
            for (unsigned i = 0; i < consumed; ++i) {
                uint8_t flg = observations[i].flags;
                if (__builtin_expect((flg & INFRARED_OBSERVATION_RECONFIGURE) != 0, 0)) {
                    if (session_reconfigures < UINT16_MAX) session_reconfigures++;
                    infrared_decoder_set_window(&decoder, live_calibration.floating_blocks);
                    trace_push_event(trace_rel_us(epoch_us + elapsed_us), IR_TRACE_EVT_RECONFIG,
                                     (uint8_t)live_calibration.floating_blocks, trace_prev_blocks, 0u,
                                     (uint32_t)decoder.r_bg, (uint32_t)decoder.q_v_allow);
                    trace_prev_blocks = (uint8_t)live_calibration.floating_blocks;
                    live_calibration.ready = true;
                    live_calibration.dark_streak = 0;
                    live_calibration.dark_longest = 0;
                    live_calibration.bright_streak = 0;
                    live_calibration.bright_longest = 0;
                    live_calibration.deadzone_streak = 0;
                    need_bright = live_calibration.floating_blocks < INFRARED_INITIAL_FLOAT_BLOCKS;
                }
                if (live_calibration.ready && adapt_allowed) {
                    uint32_t dur = observations[i].duration;
                    uint32_t flt = observations[i].floating_cycles;
                    bool timed_out = (flg & INFRARED_ERROR_ACQUISITION_GAP) != 0;
                    /* Exact fast-skip when sample cannot advance any adaptation streak. */
                    if (__builtin_expect(!timed_out &&
                                         (!idle ||
                                          (dur <= INFRARED_DARK_TARGET_CYCLES + 240u &&
                                           (flt == 0u || dur > flt + 10u) &&
                                           (!need_bright || flt == 0u ||
                                            dur >= INFRARED_DARK_TARGET_CYCLES - 200u))), 1)) {
                        if (__builtin_expect((live_calibration.dark_streak |
                                              live_calibration.deadzone_streak |
                                              live_calibration.bright_streak) != 0u, 0)) {
                            live_calibration.dark_streak = 0;
                            live_calibration.dark_longest = 0;
                            live_calibration.deadzone_streak = 0;
                            live_calibration.bright_streak = 0;
                            live_calibration.bright_longest = 0;
                        }
                        continue;
                    }
                    InfraredAdaptAction action = infrared_calibration_adapt(
                        &live_calibration, dur, flt, timed_out, idle);
                    if (__builtin_expect(action != INFRARED_ADAPT_NONE, 0)) {
                        live_calibration.ready = false;
                        publish_word(&receiver.requested_floating_blocks,
                                     live_calibration.floating_blocks);
                        /* Timeout and deadzone emergencies apply immediately
                         * (seamless in charge/rate space); upward bright steps
                         * defer cleanly to RECEIVE_TRANSMIT. */
                        if (action == INFRARED_ADAPT_NOW) {
                            uint32_t expected = RECEIVE_LISTEN;
                            __atomic_compare_exchange_n(&receiver.requested_mode, &expected,
                                                        RECEIVE_RECONFIGURE, false,
                                                        __ATOMIC_RELEASE, __ATOMIC_RELAXED);
                        }
                        adapt_allowed = false;
                    }
                }
            }
            }
        }
        if (received) {
            if ((decoded.errors & INFRARED_ERROR_FRAMING) && session_framing_errors < UINT16_MAX) {
                session_framing_errors++;
            }
            last_poll_empty = false;
            account_for_cycles(last_cycle);
            uint32_t back = last_cycle - decoded.completed_cycle;
            event->time_us = elapsed_us_minus(back);
            event->value = decoded.value;
            event->errors = decoded.errors;
            event->kind = INFRARED_EVENT_BYTE;
            last_event_us = event->time_us;
            if (decoded.errors) {
                if (trace_rx_errors < UINT8_MAX) trace_rx_errors++;
                if (!trace_turn_has_err) {
                    trace_turn_has_err = true;
                    trace_turn_err_idx = read_count;
                    trace_turn_err_cycle = decoded.completed_cycle;
                }
                trace_push_event(trace_rel_us(event->time_us), IR_TRACE_EVT_RX_ERROR,
                                 decoded.errors, trace_rx_count,
                                 (uint8_t)live_calibration.floating_blocks,
                                 (uint32_t)decoder.r_bg, (uint32_t)decoder.q_v_allow);
            } else {
                trace_turn_has_rx = true;
                if (trace_rx_count == 0u) {
                    trace_rx_start_us = trace_rel_us(event->time_us);
                }
                if (trace_rx_count < sizeof(trace_rx_first)) {
                    trace_rx_first[trace_rx_count] = decoded.value;
                }
                if (trace_rx_count < UINT8_MAX) trace_rx_count++;
                if (decoder.byte_peak_depth > trace_rx_peak_depth) {
                    trace_rx_peak_depth = decoder.byte_peak_depth;
                }
            }
            return true;
        }
    }

    if (progressed) {
        account_for_cycles(last_cycle);
    }
    if (decoder.processed_cycle && !decoder.receiving_byte && !decoder.pulse.active) {
        uint32_t quiet_cycle = decoder.processed_cycle - INFRARED_MAX_PULSE_CYCLES -
                               INFRARED_RELEASE_LEAD_CYCLES;
        uint32_t pending_cycles = last_cycle - quiet_cycle;
        if (elapsed_cycles >= pending_cycles) {
            uint64_t quiet_us = elapsed_us_minus(pending_cycles);
            if (quiet_us > last_event_us) {
                trace_flush_rx_burst();
                trace_maybe_snapshot_error_idle();
                last_empty_poll_cycle = cycle_count();
                last_poll_empty = true;
                *event = (InfraredEvent){.time_us = quiet_us, .kind = INFRARED_EVENT_QUIET};
                last_event_us = quiet_us;
                return true;
            }
        }
    }
    last_empty_poll_cycle = cycle_count();
    last_poll_empty = true;
    return false;
}

bool infrared_can_yield(void)
{
    uint32_t pending = acquire_word(&receiver.write_count) - receiver.read_count;
    return !opened || (!decoder.receiving_byte && !decoder.pulse.active &&
                       pending <= OBSERVATION_CAPACITY / 4u);
}

void infrared_pace_idle(void)
{
    /* Wait out EMPTY_POLL_PACE_CYCLES in flash/I-cache using CCOUNT instead of
     * spinning app_main -> pw_tick -> IrProtocolTick -> infrared_receive, which
     * triggers millions of Xtensa register-window overflow traps in IRAM and
     * contends with CPU1's sampler. */
    if (opened && last_poll_empty && !decoder.ready_count) {
        uint32_t pace = (decoder.receiving_byte || decoder.pulse.active)
            ? ACTIVE_POLL_PACE_CYCLES : EMPTY_POLL_PACE_CYCLES;
        while ((uint32_t)(cycle_count() - last_empty_poll_cycle) < pace) {
        }
    }
}

static void record_ir_telemetry(void)
{
    uint32_t bg_cycles = decoder.background_q8 >> 8;
    uint32_t allow_q8 = decoder.jitter_allowance_q8;
    uint32_t alpha_q8 = decoder.floating_compensation_q8;
    IrTelemetry telemetry = {
        .diode_icon = session_diode_icon,
        .floating_blocks = (uint8_t)live_calibration.floating_blocks,
        .tx_pulse_ticks = (uint8_t)(tx_pulse_ticks > UINT8_MAX ? UINT8_MAX : tx_pulse_ticks),
        .alpha_q8 = (uint8_t)(alpha_q8 > UINT8_MAX ? UINT8_MAX : alpha_q8),
        .rail_mv = board_ir_rail_mv(),
        .background_cycles = (uint16_t)(bg_cycles > UINT16_MAX ? UINT16_MAX : bg_cycles),
        .allowance_q8 = (uint16_t)(allow_q8 > UINT16_MAX ? UINT16_MAX : allow_q8),
        .reconfigures = session_reconfigures,
        .overflows = session_overflows,
        .framing_errors = session_framing_errors,
    };
    diagnostics_ir(&telemetry);
}

bool pw_host_infrared_open(void)
{
    // A previous stop may have timed out. Reclaim CPU1 before touching its pin.
    if (!infrared_close()) return false;
    session_reconfigures = 0;
    session_overflows = 0;
    session_framing_errors = 0;
    session_started = true;
    trace_session_begin();
    DiodeProbe probe = diode_probe();
    session_diode_icon = (uint8_t)probe.icon;
    display_diode(probe.icon);
    // If the LCD is mid-wake (e.g. unregistered walker woken directly into Connect),
    // finish bringing it to PANEL_LIT before OWNER_IR pauses display_tick().
    uint64_t wake_deadline = (uint64_t)esp_timer_get_time() + 350000u;
    while (display_waking()) {
        uint64_t next = display_tick();
        uint64_t now = (uint64_t)esp_timer_get_time();
        if (!display_waking() || now >= wake_deadline) break;
        if (next > now) {
            uint64_t wait_us = next - now;
            if (wait_us > wake_deadline - now) wait_us = wake_deadline - now;
            if (wait_us >= 10000u) {
                vTaskDelay(pdMS_TO_TICKS((wait_us + 999u) / 1000u));
            } else {
                esp_rom_delay_us((uint32_t)wait_us);
            }
        }
    }
    // Finish ready display strips before CPU1 starts measuring the optical pin.
    while (display_tick() <= (uint64_t)esp_timer_get_time()) {}
    if (!probe.receive_safe || !board_ir_power(true)) {
        record_ir_telemetry();
        trace_session_finalize();
        session_started = false;
        return false;
    }
    if (!diode_post_power_safe()) {
        board_ir_power(false);
        session_diode_icon = (uint8_t)DIODE_REVERSED;
        display_diode(DIODE_REVERSED);
        while (display_tick() <= (uint64_t)esp_timer_get_time()) {}
        record_ir_telemetry();
        trace_session_finalize();
        session_started = false;
        return false;
    }
    display_backlight_dc(true);
    /* Allow backlight DC switch rail transient to settle before startup noise
     * calibration begins sampling GPIO5. */
    vTaskDelay(pdMS_TO_TICKS(5) + 1);
    if (!infrared_open()) {
        infrared_stop();
        return false;
    }
    pw_host_cycle_clock(true);
    return true;
}

bool infrared_is_open(void)
{
    return opened;
}

void infrared_stop(void)
{
    pw_host_cycle_clock(false);
    infrared_close();
    if (session_started) {
        trace_maybe_snapshot_paused(acquire_word(&receiver.write_count), true);
        record_ir_telemetry();
        trace_session_finalize();
        session_started = false;
    }
    display_backlight_dc(false);
    board_ir_power(false);
}

void pw_host_infrared_close(void)
{
    infrared_stop();
}

bool infrared_receive(InfraredEvent *event)
{
    return infrared_receive_impl(event);
}

bool pw_host_infrared_receive(PwInfraredEvent *event)
{
    InfraredEvent sample;
    if (!infrared_receive_impl(&sample)) return false;
    *event = (PwInfraredEvent){.time_us = sample.time_us, .value = sample.value,
                              .errors = sample.errors,
                              .byte = sample.kind == INFRARED_EVENT_BYTE};
    return true;
}

uint64_t pw_host_infrared_transmit(const uint8_t *bytes, size_t length)
{
    uint64_t ended_us;
    return infrared_transmit(bytes, length, &ended_us) ? ended_us : UINT64_MAX;
}

void pw_host_infrared_tx_width(uint16_t ticks)
{
    infrared_set_tx_pulse_ticks(ticks);
}

void pw_host_infrared_damaged(void)
{
    if (!trace_buf) return;
    if (!trace_turn_has_err) {
        trace_turn_has_err = true;
        trace_turn_err_idx = receiver.read_count;
        trace_turn_err_cycle = consumed_cycle;
    }
    trace_push_event(trace_rel_us(epoch_us + elapsed_us), IR_TRACE_EVT_RX_ERROR,
                     0x08u, trace_rx_count,
                     (uint8_t)live_calibration.floating_blocks,
                     (uint32_t)decoder.r_bg, (uint32_t)decoder.q_v_allow);
    /* Snapshot immediately (the packet just finished past frame gap, so CPU0
     * is idle) before any ~100 ms timeout rolls the ring past this packet. */
    if (trace_buf->header.snapshot_reason < IR_TRACE_SNAP_ERROR) {
        trace_maybe_snapshot_paused(acquire_word(&receiver.write_count), false);
    }
}

void infrared_yield(void)
{
    static uint64_t last_yield;
    uint64_t now = pw_host_now_us();
    if (now - last_yield >= 20000 && infrared_can_yield()) {
        vTaskDelay(1);
        last_yield = pw_host_now_us();
    }
}

void pw_host_infrared_detected(void)
{
    session_diode_icon = (uint8_t)DIODE_ACTIVE;
    display_diode(DIODE_ACTIVE);
}
