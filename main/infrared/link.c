#include "receive.h"
#include "report.h"
#include "diagnostics.h"
#include "esp_heap_caps.h"
#include "transmit.h"
#include "audio.h"
#include "board.h"
#include "controls.h"
#include "display.h"
#include "ui.h"
#include "pokewalker_host.h"

#include "driver/rmt_tx.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

enum { TX_PIN = 46 };
static rmt_channel_handle_t transmitter;
static rmt_encoder_handle_t copy;
static uint32_t symbols[IR_TX_PULSES];
static int64_t earliest;
static bool enabled;

void pw_host_ir_stop(uint8_t result, PwIrOutcome outcome, bool save_error)
{
    if (enabled) {
        rmt_disable(transmitter);
        enabled = false;
    }
    if (transmitter) {
        rmt_del_channel(transmitter);
        transmitter = NULL;
    }
    if (copy) {
        rmt_del_encoder(copy);
        copy = NULL;
    }
    board_park(1ULL << TX_PIN);
    board_ir_power(false);
    receiver_close();
    display_link(false);
    board_link_clock(false);
    controls_wait_release();
    // The game chooses every protocol result, even if the other
    // player may have acted. Keep that distinction in the report.
    if (save_error) {
        ir_report_fault(IR_STORAGE);
        ui_save_failed();
    }
    ir_report_end(esp_timer_get_time(), result, outcome,
                  heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT), uxTaskGetStackHighWaterMark(NULL));
}

bool pw_host_ir_start(bool storage_ready)
{
    // The port suspends movement and USB management for this foreground.
    // Stop audio DMA. Complete any display traffic before a train.
    uint64_t now = esp_timer_get_time();
    diagnostics_mark(ACTIVITY_IR, now);
    Battery battery = board_battery();
    ir_report_begin(now, battery.millivolts, battery.external);
    if (!storage_ready) return false;
    board_motion(MOTION_OFF);
    audio_off();
    board_park(1ULL << TX_PIN);
    const rmt_tx_channel_config_t config = {
        .gpio_num = TX_PIN,
        .clk_src = RMT_CLK_SRC_APB,
        .resolution_hz = IR_TX_CLOCK,
        .mem_block_symbols = 1280,
        .trans_queue_depth = 1,
        .flags.with_dma = true,
    };
    _Static_assert(IR_TX_PULSES + 1 <= 1280, "Hold a whole packet, including the end symbol");
    const rmt_copy_encoder_config_t encoder = {};
    if (!board_link_clock(true)) {
        ir_report_fault(IR_CLOCK);
        return false;
    }
    if (!board_ir_power(true)) {
        ir_report_fault(IR_SUPPLY);
        return false;
    }
    if (rmt_new_tx_channel(&config, &transmitter) != ESP_OK ||
        rmt_new_copy_encoder(&encoder, &copy) != ESP_OK || rmt_enable(transmitter) != ESP_OK) {
        ir_report_fault(IR_TRANSMITTER);
        return false;
    }
    enabled = true;
    display_link(true);
    // Give the low-speed LEDC update a full period to latch. Let the
    // boost converter and display settle before taking the quiet reference.
    vTaskDelay(pdMS_TO_TICKS(5) + 1);
    IrFault fault = receiver_open();
    if (fault != IR_READY) {
        ir_report_fault(fault);
        return false;
    }
    earliest = esp_timer_get_time();
    // Consume the gesture that opened Connect. Each held switch stays
    // down until its own debounced release. The other can cancel at once.
    board_switches(false);
    return true;
}

bool pw_host_ir_cancel(void)
{
    Switches s = board_switches(false);
    return (s.pressed | s.returned) & (FRONT | SIDE);
}

bool pw_host_ir_send(const uint8_t *wire, unsigned count, unsigned settle_ms)
{
    unsigned n = ir_pulses(symbols, wire, count);
    if (!n) return false;
    // Keep the reason we're back in discovery. Do this while we own
    // the turn, before dispatching the next one-byte probe.
    if (count == 1) ir_report_keep_burst();
    // Only this side has the turn. Render all dirty strips now, then give
    // the other tasks a tick while any optical duty allowance replenishes.
    display_flush();
    if (settle_ms) {
        int64_t ready = esp_timer_get_time() + 1000 * settle_ms;
        if (ready > earliest) earliest = ready;
    }
    int64_t wait = earliest - esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS((wait > 0 ? wait / 1000 : 0) + 1));
    IrCheck check = receiver_prepare(count == 1 ? IR_DISCOVERY : IR_REPLY);
    // A delay can start just before the tick edge. Finish any fractional
    // tick against the same wall clock that charged the preceding train.
    wait = earliest - esp_timer_get_time();
    if (wait > 0) esp_rom_delay_us(wait);
    rmt_transmit_config_t tx = {0};
    int64_t start = esp_timer_get_time();
    IrFault fault = IR_READY;
    if (rmt_transmit(transmitter, copy, symbols, n * sizeof(*symbols), &tx) != ESP_OK) {
        fault = IR_QUEUE;
    } else {
        earliest = esp_timer_get_time() + ir_spacing_us(n);
        if (rmt_tx_wait_all_done(transmitter, 25) != ESP_OK) fault = IR_WAIT;
    }
    ir_report_send(start, esp_timer_get_time(), wire, count, n, fault, check);
    return fault == IR_READY;
}

int pw_host_ir_receive(uint8_t wire[PW_IR_CAPACITY], uint32_t timeout_us)
{
    ir_report_keep_burst();
    return receiver_read(wire, timeout_us);
}
