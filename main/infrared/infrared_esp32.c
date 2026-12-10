#include "infrared.h"
#include "../board.h"
#include "../diagnostics.h"
#include "../display.h"
#include "diode.h"
#include "esp_rom_sys.h"
#include "infrared_decoder.h"
#include "ir_physics.h"
#include "infrared_capture.h"
#include "infrared_calibration.h"
#include "infrared_trace.h"

#include <string.h>
#include "driver/dedic_gpio.h"
#include "driver/gpio.h"
#include "driver/rmt_encoder.h"
#include "driver/rmt_tx.h"
#include "esp_attr.h"
#include "esp_pm.h"
#include "esp_private/esp_clk.h"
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
// reverse-biased at 3.3 V until both 90 us after the last flash and 35 us
// after the stop bit, still well before the fastest reply at 140 us.
#define TRANSMIT_RECOVERY_CYCLES 21600u
#define TRANSMIT_FRAME_TAIL_CYCLES 8400u
// Pace empty polls on CPU0 using CCOUNT so idle waiting does not contend with
// CPU1's sampler over shared DRAM or IRAM (window traps / esp_timer calls).
// 19200 cycles (80 us) is shorter than one UART byte (86.8 us) and below the
// 140 us reply turnaround; only applied when the capture ring is actually empty.
#define EMPTY_POLL_PACE_CYCLES 19200u
#define ACTIVE_POLL_PACE_CYCLES 7200u
/* A poll that leaves fewer readings than this waits out the pace. In bright
 * light a reading arrives every ~240 cycles, about what one poll costs: a poll
 * that waited only for an empty ring chased the sampler one reading at a time
 * and paid the whole call for each. The pace lets at most ~80 readings gather,
 * 1% of the ring. A poll that leaves more is behind and polls again at once. */
#define PACE_BACKLOG 16u
#define MODE_CHANGE_TIMEOUT_US 25000u
// Cover quiet ripple over several milliseconds, not just one locally quiet
// portion. Short windows admitted false bytes on the physical Stick. Allow
// enough budget for 4096 samples even on slow pads (~800-1000 cycles/sample).
#define NOISE_CALIBRATION_SAMPLES 4096u
#define NOISE_CALIBRATION_TIMEOUT_US 25000u
/* The ring stays unread while the noise is measured, and measuring a reading
 * costs CPU0 about what the sampler takes to make one in daylight (~350 of
 * ~400 cycles at 180 uA, priced): 6144 readings measured with 2048 slots left
 * overflowed it. So the wait ends at half the ring, and the last 2048 readings
 * are measured (3.5 ms of daylight, more elsewhere) while the free half
 * gathers ~1800. */
#define NOISE_CALIBRATION_WAIT_LIMIT (OBSERVATION_CAPACITY / 2u)
#define NOISE_CALIBRATION_MEASURED 2048u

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
static uint64_t adapt_holdoff_until_us;
static uint32_t last_empty_poll_cycle;
static bool last_poll_empty;     /* the last poll caught up: wait out the pace */
static bool listen_failed;
static bool guard_pin_a_active;
static bool guard_pin_b_active;
static uint32_t tx_pulse_ticks = 130u;
static uint8_t session_diode_icon;
static uint16_t session_reconfigures;
static uint16_t session_overflows;
static uint32_t session_ring_peak;
static uint32_t session_decode_cycles;
static uint32_t session_decoded_observations;
#ifdef IR_DECODER_COST
unsigned long long IR_DECODER_COST[6];
#endif
static uint16_t session_framing_errors;
static bool session_started;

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
    (void)REG_READ(GPIO_ENABLE_REG);
    (void)REG_READ(IO_MUX_GPIO5_REG);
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
    capture->floating_blocks = floating_blocks;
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
                    uint32_t trip = infrared_trip_cycles(&records[index]);
                    uint32_t pulled = infrared_pulled_after(&records[index]);
                    if (trip > longest) {
                        longest = trip;
                    }
                    if (!pulled || trip > pulled + 10u) {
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
    uint32_t actual_blocks = consumed > 0u
        ? receiver.observations[(consumed - 1u) & (OBSERVATION_CAPACITY - 1u)].floating_blocks
        : acquire_word(&receiver.requested_floating_blocks);
    live_calibration.floating_blocks = actual_blocks;
    live_calibration.ready = true;
    live_calibration.dark_streak = 0;
    live_calibration.dark_longest = 0;
    live_calibration.bright_streak = 0;
    live_calibration.bright_longest = 0;
    live_calibration.deadzone_streak = 0;
    infrared_decoder_set_window(&decoder, actual_blocks);
    infrared_decoder_rearm(&decoder);
    ir_trace_begin_turn(consumed, cycle_count(), &decoder, (uint8_t)actual_blocks);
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
            /* A merged reading's trip count is not a flag: counted as one, every
             * daylight reading restarted the clean run, and the fallback below
             * measured all ~4096 readings while the free half filled (turn-1
             * overflows in retail-peer-daylight). */
            if (receiver.observations[scanned].flags & ~INFRARED_OBSERVATION_TRIPS_MASK) clean_start = scanned + 1;
        }
        if (published - clean_start >= NOISE_CALIBRATION_SAMPLES ||
            published >= NOISE_CALIBRATION_WAIT_LIMIT) {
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
    /* If a late startup flag left < 64 trailing samples before timeout, pass the
     * full buffer (measure_noise skips flagged records) rather than exiting uncalibrated. */
    if (published - clean_start > NOISE_CALIBRATION_MEASURED) clean_start = published - NOISE_CALIBRATION_MEASURED;
    if (published - clean_start >= 64u) {
        infrared_decoder_measure_noise(&decoder, receiver.observations + clean_start,
                                       published - clean_start);
    } else if (published >= 16u) {
        infrared_decoder_measure_noise(&decoder, receiver.observations, published);
    }
    // Seed the background and noise floor from the trailing quiet window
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
    // Keep the measured background, but advance past observations captured
    // while measure_noise() ran so turn 2 starts with zero ring backlog.
    uint32_t latest = acquire_word(&receiver.write_count);
    if (latest != published && latest > 0u) {
        uint32_t cycle = receiver.observations[(latest - 1u) & (OBSERVATION_CAPACITY - 1u)].end_cycle;
        uint32_t delta = cycle - consumed_cycle;
        consumed_cycle = cycle;
        elapsed_cycles += delta;
        uint32_t sum = elapsed_rem + delta;
        elapsed_us += sum / 240u;
        elapsed_rem = sum % 240u;
    }
    rearm_receive_turn(latest);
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
    ir_trace_on_open(epoch_us + elapsed_us, receiver.epoch_cycle,
                     (uint8_t)live_calibration.floating_blocks, &decoder);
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
    ir_trace_flush_rx();
    ir_trace_snapshot_paused(receiver.observations, OBSERVATION_CAPACITY,
                             acquire_word(&receiver.write_count), &decoder,
                             (uint8_t)live_calibration.floating_blocks, false);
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
    adapt_holdoff_until_us = *ended_us + 2500u;
    ir_trace_on_tx(*ended_us, bytes, length, tx_pulse_ticks, (total_ticks + 40u) / 80u);
    listen_failed = !wait_for_mode(RECEIVE_LISTEN, MODE_CHANGE_TIMEOUT_US);
    last_poll_empty = false;
    return true;
}

/* Whether every reading of a batch leaves the window as it is: none too dark,
 * none at the pull-down switch, none bright enough to narrow it. Such a batch
 * only ends the adaptation streaks (infrared_calibration_adapt). */
static inline bool window_holds(const InfraredObservation *o, unsigned n, uint32_t blocks,
                                bool need_bright)
{
    uint32_t lo = need_bright ? INFRARED_DARK_TARGET_CYCLES - 200u : 0u;
    uint32_t lo_floating = blocks == 0u ? lo : 0u;
    for (unsigned i = 0; i < n; ++i) {
        uint32_t dur = infrared_trip_cycles(&o[i]), flt = infrared_pulled_after(&o[i]);
        if (dur > INFRARED_DARK_TARGET_CYCLES + 240u) return false;
        if (flt == 0u ? dur < lo_floating : (dur <= flt + 10u || dur < lo)) return false;
    }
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
    uint32_t pace = decoder.pending ? ACTIVE_POLL_PACE_CYCLES : EMPTY_POLL_PACE_CYCLES;
    if (last_poll_empty &&
        (uint32_t)(cycle_count() - last_empty_poll_cycle) < pace) {
        return false;
    }
    if (acquire_word(&receiver.overflow_turn) == receiver.receive_turn) {
        if (session_overflows < UINT16_MAX) session_overflows++;
        ir_trace_on_overrun(epoch_us + elapsed_us, (uint8_t)live_calibration.floating_blocks, &decoder);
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
    if (available - read_count > session_ring_peak) session_ring_peak = available - read_count;
    uint32_t last_cycle = consumed_cycle;
    bool progressed = read_count != available;
    while (read_count != available) {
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
        ir_trace_maybe_checkpoint(read_count, cycle_count(), &decoder,
                                  (uint8_t)live_calibration.floating_blocks);
        uint32_t decode_start = cycle_count();
        /* With the window unchanged and no reading restarting the decoder, no
         * reading in the batch is a rearm or a timeout. */
        bool steady = live_calibration.floating_blocks == decoder.floating_blocks;
        decoder.restarted = false;
        bool received = infrared_decoder_consume(&decoder, observations, count, &consumed, &decoded);
        steady = steady && !decoder.restarted;
        session_decode_cycles += cycle_count() - decode_start;
        session_decoded_observations += consumed;
        if (consumed > 0u) {
            read_count += consumed;
            last_cycle = observations[consumed - 1u].end_cycle;
            publish_word(&receiver.read_count, read_count);
            bool adapt_allowed = !received || (decoded.errors & INFRARED_ERROR_ACQUISITION_GAP);
            bool idle = infrared_decoder_is_idle(&decoder) &&
                        (epoch_us + elapsed_us >= adapt_holdoff_until_us);
            bool need_bright = live_calibration.floating_blocks < INFRARED_INITIAL_FLOAT_BLOCKS;
            /* The loop below, for the batches where it can change nothing but
             * the streaks: exactly what it would do, once per batch. */
            if (__builtin_expect(steady, 1)) {
                if (!live_calibration.ready || !adapt_allowed) goto adapted;
                if (!idle || window_holds(observations, consumed, live_calibration.floating_blocks,
                                          need_bright)) {
                    live_calibration.dark_streak = 0;
                    live_calibration.dark_longest = 0;
                    live_calibration.deadzone_streak = 0;
                    live_calibration.bright_streak = 0;
                    live_calibration.bright_longest = 0;
                    goto adapted;
                }
            }
            for (unsigned i = 0; i < consumed; ++i) {
                uint8_t flg = observations[i].flags;
                uint32_t obs_blocks = observations[i].floating_blocks;
                if (__builtin_expect((flg & INFRARED_OBSERVATION_RECONFIGURE) != 0 ||
                                     obs_blocks != live_calibration.floating_blocks, 0)) {
                    if (session_reconfigures < UINT16_MAX) session_reconfigures++;
                    live_calibration.floating_blocks = obs_blocks;
                    infrared_decoder_set_window(&decoder, live_calibration.floating_blocks);
                    ir_trace_on_reconfig(epoch_us + elapsed_us,
                                         (uint8_t)live_calibration.floating_blocks, &decoder);
                    live_calibration.ready = true;
                    live_calibration.dark_streak = 0;
                    live_calibration.dark_longest = 0;
                    live_calibration.bright_streak = 0;
                    live_calibration.bright_longest = 0;
                    live_calibration.deadzone_streak = 0;
                    need_bright = live_calibration.floating_blocks < INFRARED_INITIAL_FLOAT_BLOCKS;
                }
                if (live_calibration.ready && adapt_allowed) {
                    uint32_t dur = infrared_trip_cycles(&observations[i]);
                    uint32_t flt = infrared_pulled_after(&observations[i]);
                    bool timed_out = (flg & INFRARED_ERROR_ACQUISITION_GAP) != 0;
                    /* Exact fast-skip when sample cannot advance any adaptation streak. */
                    if (__builtin_expect(!timed_out &&
                                         (!idle ||
                                          (dur <= INFRARED_DARK_TARGET_CYCLES + 240u &&
                                           (flt == 0u || dur > flt + 10u) &&
                                           (!need_bright ||
                                            (flt == 0u && live_calibration.floating_blocks > 0u) ||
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
                    if (__builtin_expect(action == INFRARED_ADAPT_NOW, 0)) {
                        publish_word(&receiver.requested_floating_blocks,
                                     live_calibration.floating_blocks);
                        live_calibration.ready = false;
                        uint32_t expected = RECEIVE_LISTEN;
                        __atomic_compare_exchange_n(&receiver.requested_mode, &expected,
                                                    RECEIVE_RECONFIGURE, false,
                                                    __ATOMIC_RELEASE, __ATOMIC_RELAXED);
                        adapt_allowed = false;
                    }
                }
            }
        adapted:;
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
            ir_trace_on_rx_byte(event->time_us, read_count, decoded.completed_cycle,
                                decoded.value, decoded.errors,
                                (uint8_t)live_calibration.floating_blocks, &decoder);
            if (decoded.errors != 0u) {
                ir_trace_snapshot_on_error(receiver.observations, OBSERVATION_CAPACITY,
                                           read_count, acquire_word(&receiver.write_count),
                                           &decoder, (uint8_t)live_calibration.floating_blocks);
            }
            return true;
        }
    }

    if (progressed) {
        account_for_cycles(last_cycle);
    }
    if (decoder.settled_cycle && !decoder.pending) {
        uint32_t quiet_cycle = decoder.settled_cycle - INFRARED_MAX_PULSE_CYCLES -
                               INFRARED_RELEASE_LEAD_CYCLES;
        uint32_t pending_cycles = last_cycle - quiet_cycle;
        if (elapsed_cycles >= pending_cycles) {
            uint64_t quiet_us = elapsed_us_minus(pending_cycles);
            if (quiet_us > last_event_us) {
                ir_trace_flush_rx();
                bool caught_up = acquire_word(&receiver.write_count) - read_count < PACE_BACKLOG;
                last_empty_poll_cycle = cycle_count();
                last_poll_empty = caught_up;
                *event = (InfraredEvent){.time_us = quiet_us, .kind = INFRARED_EVENT_QUIET};
                last_event_us = quiet_us;
                return true;
            }
        }
    }
    last_empty_poll_cycle = cycle_count();
    last_poll_empty = acquire_word(&receiver.write_count) - read_count < PACE_BACKLOG;
    return false;
}

bool infrared_can_yield(void)
{
    uint32_t pending = acquire_word(&receiver.write_count) - receiver.read_count;
    return !opened || (!decoder.pending &&
                       pending <= OBSERVATION_CAPACITY / 16u);
}

void infrared_pace_idle(void)
{
    /* Wait out EMPTY_POLL_PACE_CYCLES in flash/I-cache using CCOUNT instead of
     * spinning app_main -> pw_tick -> IrProtocolTick -> infrared_receive, which
     * triggers millions of Xtensa register-window overflow traps in IRAM and
     * contends with CPU1's sampler. */
    if (opened && last_poll_empty) {
        uint32_t pace = decoder.pending ? ACTIVE_POLL_PACE_CYCLES : EMPTY_POLL_PACE_CYCLES;
        while ((uint32_t)(cycle_count() - last_empty_poll_cycle) < pace) {
        }
    }
}

static void record_ir_telemetry(void)
{
    int32_t d_hi = decoder.quiet_d ? (int32_t)decoder.quiet_d : 240;
    bool is_flt = !decoder.direct_pulled;
    int32_t r_cross = ir_crossing_rate(&decoder, is_flt);
    int32_t thresh = decoder.q_v_allow;
    uint32_t rc_half = (uint32_t)r_cross >> 1;
    uint32_t allow_q8 = rc_half > 0u ? (((uint32_t)thresh << 15) / rc_half) : 65535u;
    if (allow_q8 < IR_NOMINAL_INPUT_VARIATION * 256u) allow_q8 = IR_NOMINAL_INPUT_VARIATION * 256u;
    if (allow_q8 > 65535u) allow_q8 = 65535u;
    uint32_t r_amb = decoder.r_bg > 0 ? (uint32_t)decoder.r_bg : 0u;
    uint32_t d4 = (r_amb + (uint32_t)decoder.r_pd) >> 4;
    uint32_t alpha_q8 = d4 > 0u
        ? (uint32_t)ir_clamp_i32((int32_t)(((r_amb << 4) + (d4 >> 1)) / d4), 0, 256)
        : 0u;
    int32_t bg_cyc = d_hi + IR_TRAIL_CYCLES;
    uint32_t bg_cycles = bg_cyc > 0 ? (uint32_t)bg_cyc : 0u;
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
    /* The transmitter's DMA buffer needs 6 KiB contiguous and is kept once made.
     * Take it before the trace sizes its buffers from the free heap: free bytes
     * are not a contiguous block, and a trace chunk taken first left RMT with
     * ESP_ERR_NO_MEM whenever the layout put the heap just over a chunk. */
    if (!initialize_transmitter()) return false;
    session_reconfigures = 0;
    session_overflows = 0;
    session_ring_peak = 0;
    session_decode_cycles = 0;
    session_decoded_observations = 0;
    session_framing_errors = 0;
    session_started = true;
    ir_trace_begin(pw_host_now_us());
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
        ir_trace_note_headroom(session_ring_peak, session_decode_cycles,
                               session_decoded_observations);
        ir_trace_finalize(pw_host_now_us(), session_diode_icon, tx_pulse_ticks,
                          session_reconfigures, session_overflows, session_framing_errors,
                          &decoder, (uint8_t)live_calibration.floating_blocks);
        session_started = false;
        return false;
    }
    if (!diode_post_power_safe()) {
        board_ir_power(false);
        session_diode_icon = (uint8_t)DIODE_REVERSED;
        display_diode(DIODE_REVERSED);
        while (display_tick() <= (uint64_t)esp_timer_get_time()) {}
        record_ir_telemetry();
        ir_trace_note_headroom(session_ring_peak, session_decode_cycles,
                               session_decoded_observations);
        ir_trace_finalize(pw_host_now_us(), session_diode_icon, tx_pulse_ticks,
                          session_reconfigures, session_overflows, session_framing_errors,
                          &decoder, (uint8_t)live_calibration.floating_blocks);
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
        ir_trace_snapshot_paused(receiver.observations, OBSERVATION_CAPACITY,
                                 acquire_word(&receiver.write_count), &decoder,
                                 (uint8_t)live_calibration.floating_blocks, true);
        record_ir_telemetry();
        ir_trace_note_headroom(session_ring_peak, session_decode_cycles,
                               session_decoded_observations);
        ir_trace_finalize(pw_host_now_us(), session_diode_icon, tx_pulse_ticks,
                          session_reconfigures, session_overflows, session_framing_errors,
                          &decoder, (uint8_t)live_calibration.floating_blocks);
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
    ir_trace_on_damaged(epoch_us + elapsed_us, receiver.read_count, consumed_cycle,
                        (uint8_t)live_calibration.floating_blocks, &decoder);
    ir_trace_snapshot_on_error(receiver.observations, OBSERVATION_CAPACITY,
                               receiver.read_count, acquire_word(&receiver.write_count),
                               &decoder, (uint8_t)live_calibration.floating_blocks);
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
