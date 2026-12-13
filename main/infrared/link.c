#include "receive.h"
#include "transmit.h"
#include "audio.h"
#include "board.h"
#include "controls.h"
#include "display.h"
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
static bool enabled, released;

void pw_host_ir_stop(void)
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
    board_link_clock(false);
    controls_wait_release();
}

bool pw_host_ir_start(void)
{
    // The port suspends movement and USB management for this foreground.
    // Stop audio DMA. Complete any display traffic before a train.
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
    if (!board_link_clock(true) || !board_ir_power(true) ||
        rmt_new_tx_channel(&config, &transmitter) != ESP_OK ||
        rmt_new_copy_encoder(&encoder, &copy) != ESP_OK || rmt_enable(transmitter) != ESP_OK)
        goto fail;
    enabled = true;
    if (!receiver_open()) goto fail;
    earliest = esp_timer_get_time() + 5000;
    released = false;
    return true;
fail:
    pw_host_ir_stop();
    return false;
}

bool pw_host_ir_cancel(void)
{
    Switches s = board_switches(false);
    unsigned buttons = FRONT | SIDE;
    bool cancel = released && (s.pressed & buttons);
    if (!(s.held & buttons)) released = true;
    return cancel;
}

bool pw_host_ir_send(const uint8_t *wire, unsigned count)
{
    unsigned n = ir_pulses(symbols, wire, count);
    if (!n) return false;
    // Only this side has the turn. Render all dirty strips now, then give
    // the other tasks a tick while any optical duty allowance replenishes.
    for (unsigned i = 0; i < SCREEN_H && display_tick() <= (uint64_t)esp_timer_get_time(); ++i) {
    }
    int64_t wait = earliest - esp_timer_get_time();
    vTaskDelay(pdMS_TO_TICKS((wait > 0 ? wait / 1000 : 0) + 1));
    receiver_prepare();
    // A delay can start just before the tick edge. Finish any fractional
    // tick against the same wall clock that charged the preceding train.
    wait = earliest - esp_timer_get_time();
    if (wait > 0) esp_rom_delay_us(wait);
    rmt_transmit_config_t tx = {0};
    if (rmt_transmit(transmitter, copy, symbols, n * sizeof(*symbols), &tx) != ESP_OK) return false;
    earliest = esp_timer_get_time() + ir_spacing_us(n);
    return rmt_tx_wait_all_done(transmitter, 25) == ESP_OK;
}

int pw_host_ir_receive(uint8_t wire[PW_IR_CAPACITY], uint32_t timeout_us)
{
    return receiver_read(wire, timeout_us);
}
