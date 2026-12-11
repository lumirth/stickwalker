/* Link the command handler with the real save service. No USB transport or game loop. */
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "audio.h"
#include "diagnostics.h"
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "pokewalker_host.h"
#include "save.h"
#include "ui.h"

static uint64_t now;
static unsigned restarts;
static bool recovery;

uint64_t pw_host_now_us(void) { return now; }
uint64_t pw_tick(void) { return now; }
bool pw_save(void) { return save_commit(); }
void pw_init(void) { ++restarts; }
void ui_restart(void) { recovery = false; }
bool ui_recovering(void) { return recovery; }
bool ui_asleep(void) { return false; }
void management_receive(void) {}
void audio_off(void) {}
void board_motion_drain(void) { assert(0); }
void ui_identify(void) { assert(0); }
bool ui_apply_settings(const ManagementSettings *next) { assert(0); }
bool ui_flush_settings(void) { assert(0); }
void ui_read_settings(ManagementSettings *out) { memset(out, 0, sizeof(*out)); }
Battery board_battery(void) { return (Battery){0}; }
unsigned diagnostics_status(uint8_t *out) { return 0; }
void esp_efuse_mac_get_default(uint8_t *mac) { memset(mac, 0, 6); }
const esp_app_desc_t *esp_app_get_description(void) {
    static const esp_app_desc_t app;
    return &app;
}

static uint8_t reply[MANAGE_PAYLOAD];
static size_t length;

static unsigned upload(const uint8_t *image, uint32_t at)
{
    uint8_t request[4 + 1024];
    memcpy(request, &at, 4);
    memcpy(request + 4, image + at, 1024);
    return management_request(MANAGE_WRITE, request, sizeof(request), reply, &length);
}

void check_usb(const uint8_t *previous, const uint8_t *updated)
{
    static uint8_t actual[EEPROM_SIZE];
    assert(upload(updated, 0) == MANAGE_OK && management_busy());
    assert(management_request(MANAGE_STATUS, NULL, 0, reply, &length) == MANAGE_OK);
    assert(management_request(MANAGE_PREPARE, NULL, 0, reply, &length) == MANAGE_BUSY);
    now = 1500000;
    assert(upload(updated, 1024) == MANAGE_OK);
    management_poll(3499999);
    assert(management_busy());
    management_poll(3500000);
    assert(!management_busy() && !restarts);
    pw_host_eeprom_read(0, actual, sizeof(actual));
    assert(!memcmp(previous, actual, sizeof(actual)));

    assert(upload(updated, 0) == MANAGE_OK);
    assert(upload(updated, 2048) == MANAGE_INVALID && !management_busy());
    pw_host_eeprom_read(0, actual, sizeof(actual));
    assert(!memcmp(previous, actual, sizeof(actual)));

    recovery = true;
    for (unsigned at = 0; at < EEPROM_SIZE; at += 1024) {
        assert(upload(updated, at) == MANAGE_OK);
    }
    assert(!management_busy() && !recovery && restarts == 1);
    for (unsigned at = 0; at < EEPROM_SIZE; at += 1024) {
        ManagementRead page = {.offset = at, .length = 1024};
        assert(management_request(MANAGE_READ, (uint8_t *)&page, sizeof(page), reply, &length) == MANAGE_OK);
        assert(length == 1024 && !memcmp(reply, updated + at, length));
    }
    assert(!management_busy());
    puts("USB timeout and out-of-order pages rolled back, recovery import exported intact");
}
