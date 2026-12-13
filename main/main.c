#include <string.h>
#include <sys/time.h>
#include "audio.h"
#include "board.h"
#include "diagnostics.h"
#include "driver/usb_serial_jtag.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "management.h"
#include "nvs_flash.h"
#include "pokewalker_host.h"
#include "save.h"
#include "ui.h"

uint64_t pw_host_now_us(void)
{
    return esp_timer_get_time();
}

uint64_t pw_host_calendar_us(void)
{
    struct timeval clock;
    gettimeofday(&clock, NULL);
    return (uint64_t)clock.tv_sec * 1000000 + clock.tv_usec;
}

uint64_t pw_host_acceleration_until(void)
{
    return board_motion_until();
}

bool pw_host_acceleration(uint64_t sample_us, int8_t acceleration[3])
{
    return board_acceleration(sample_us, acceleration);
}

bool pw_host_battery_low(void)
{
    Battery battery = board_battery();
    return battery.known && battery.low && !battery.external;
}

bool pw_host_commit(void)
{
    diagnostics_mark(ACTIVITY_SAVE, pw_host_now_us());
    return save_commit();
}

void pw_host_device_id(uint8_t identity[40])
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    memset(identity, 0, 40);
    /* A binary factory-style ID from the eFuse MAC, so EEPROM and HGSS Trainer
     * House records hold retail-faithful bytes. */
    uint64_t state = 0x535449434b574b52ULL;
    for (unsigned i = 0; i < sizeof(mac); ++i) {
        state = (state ^ mac[i]) * 0x100000001b3ULL;
    }
    for (unsigned i = 0; i < 28; ++i) {
        state ^= state >> 30;
        state *= 0xbf58476d1ce4e5b9ULL;
        state ^= state >> 27;
        state *= 0x94d049bb133111ebULL;
        state ^= state >> 31;
        identity[i] = (uint8_t)(state >> 56);
    }
    memcpy(identity + 34, mac, sizeof(mac));
}

static uint64_t tick_game(uint64_t now)
{
    if (ui_recovering()) return now + 1000000;
    uint64_t next = pw_tick();
    PwMotionMode motion = pw_motion_mode();
    board_motion(motion == PW_MOTION_PAUSED ? MOTION_OFF :
                 motion == PW_MOTION_IDLE ? MOTION_IDLE :
                 ui_asleep() ? MOTION_FIFO : MOTION_LIVE);
    return board_motion_deadline(next);
}

void app_main(void)
{
    board_init();
    management_init();
    board_link_clock(false);
    // A settings partition failure does not prevent playing or accessing USB.
    esp_err_t nvs_error = nvs_flash_init();
    if (nvs_error == ESP_ERR_NVS_NO_FREE_PAGES || nvs_error == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        if (nvs_flash_erase() == ESP_OK) {
            nvs_error = nvs_flash_init();
        }
    }
    ui_init(nvs_error == ESP_OK);
    if (nvs_error == ESP_OK) diagnostics_init();
    board_motion(MOTION_LIVE);
    if (save_open()) {
        pw_init();
    } else {
        pw_host_fault("The save could not be mounted");
    }

    for (;;) {
        uint64_t now = pw_host_now_us();
        diagnostics_mark(management_busy() ? ACTIVITY_USB
                         : ui_asleep() ? ACTIVITY_SLEEP : ACTIVITY_GAME, now);
        management_poll(now);
        if (management_busy()) {
            // The USB transfer borrows the EEPROM image until completion or timeout.
            board_power_tick(ui_asleep());
            board_wait(now + 1000, false);
            continue;
        }
        Switches switches = board_switches(ui_asleep());
        board_power_tick(ui_asleep());
        ui_input(switches, now);
        uint64_t wait = tick_game(now);
        now = pw_host_now_us();
        uint64_t render = ui_render(now);
        // Flush the panel first. Once the score is quiet, spend at most
        // one idle slice preparing the journal before polling USB and input.
        if (render > pw_host_now_us() && !ui_recovering() && !audio_active() &&
            save_maintain()) continue;
        if (render < wait) wait = render;
        if (wait > now + 20000 && usb_serial_jtag_is_connected()) wait = now + 20000;
        board_wait(wait, ui_asleep() && !audio_active());
    }
}
