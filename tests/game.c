// Run the complete native foreground and real save journal. The SPI host
// splits flash programs at 64 bytes and physical page boundaries.
#include "game.h"
#include "../main/save.h"
#include "fake_idf.h"
#include "pokewalker_host.h"
#include "project.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static Host *host;
static uint8_t flash[0x1f0000], pixels[PW_SCREEN_PIXELS];
static esp_partition_t partition;

const esp_partition_t *esp_partition_find_first(int type, int subtype, const char *label) {
    assert(type == ESP_PARTITION_TYPE_DATA && subtype == 0x41 && !strcmp(label, "walker2"));
    return &partition;
}
int esp_reset_reason(void) {
    return ESP_RST_POWERON;
}
uint32_t esp_rom_crc32_le(uint32_t seed, const void *data, size_t n) {
    return crc32(seed, data, n);
}
int esp_partition_read(const esp_partition_t *p, size_t at, void *out, size_t n) {
    assert(p == &partition && at + n <= sizeof(flash));
    memcpy(out, flash + at, n);
    return ESP_OK;
}
int esp_partition_erase_range(const esp_partition_t *p, size_t at, size_t n) {
    assert(p == &partition && at + n <= sizeof(flash) && !(at % 4096) && !(n % 4096));
    memset(flash + at, 255, n);
    host->erases++;
    host->now += 300000;
    return ESP_OK;
}
int esp_partition_write(const esp_partition_t *p, size_t at, const void *bytes, size_t n) {
    assert(p == &partition && at + n <= sizeof(flash));
    if (host->fail_writes) return -1;
    const uint8_t *data = bytes;
    while (n) {
        size_t take = n > 64 ? 64 : n;
        if (take > 256 - at % 256)
            take = 256 - at % 256;
        host->now += host->program_us;
        host->programs++;
        for (size_t i = 0; i < take; ++i) {
            assert((flash[at] & *data) == *data);
            flash[at++] = *data++;
        }
        n -= take;
    }
    return ESP_OK;
}

uint64_t pw_host_now_us(void) {
    return host->now;
}
uint64_t pw_host_calendar_us(void) {
    return host->now;
}
uint64_t pw_host_acceleration_until(void) {
    return host->now;
}
bool pw_host_acceleration(uint64_t us, int8_t xyz[3]) {
    (void)us;
    xyz[0] = xyz[1] = 0;
    xyz[2] = 64;
    return true;
}
uint8_t pw_host_buttons(void) {
    return host->held;
}
void pw_host_present(const uint8_t frame[PW_SCREEN_PIXELS]) {
    memcpy(pixels, frame, sizeof(pixels));
    host->frames++;
}
void pw_host_display_sleep(bool asleep) {
    (void)asleep;
}
void pw_host_contrast(uint8_t shade) {
    (void)shade;
}
uint64_t pw_host_tone(uint32_t frequency, uint8_t volume) {
    (void)volume;
    if (frequency)
        host->tones++;
    return host->now;
}
bool pw_host_battery_low(void) {
    return false;
}
bool pw_host_commit(void) {
    return save_commit();
}
void pw_host_device_id(uint8_t id[40]) {
    memset(id, host->id, 40);
}
void pw_host_fault(const char *message) {
    fprintf(stderr, "Game fault: %s\n", message);
    abort();
}

bool pw_host_ir_start(bool storage_ready) {
    host->starts++;
    host->storage_ready = storage_ready;
    return storage_ready && host->start(host->context);
}
bool pw_host_ir_cancel(void) { return false; }
bool pw_host_ir_send(const uint8_t *wire, unsigned count, unsigned settle_ms) {
    assert(count && count <= 136);
    host->now += 1000 * settle_ms;
    return host->send(host->context, wire, count);
}
int pw_host_ir_receive(uint8_t *wire, uint32_t timeout) {
    return host->receive(host->context, wire, timeout);
}
void pw_host_ir_stop(uint8_t result, PwIrOutcome outcome, bool save_error) {
    host->result = result;
    host->outcome = outcome;
    host->storage_error = save_error;
    host->stops++;
    if (host->storage_ready)
        host->stop(host->context);
}

static void boot(void) {
    host->held = 0;
    assert(save_open());
    pw_init();
    save_maintain();
}

static void init(Host *h, const uint8_t *image) {
    host = h;
    memset(flash, 255, sizeof(flash));
    if (image)
        memcpy(flash, image, EEPROM_SIZE);
    boot();
}

static void step(uint8_t held) {
    host->held = held;
    host->now += 62500;
    pw_tick();
}
static void copy(uint8_t *out) {
    pw_host_eeprom_read(0, out, EEPROM_SIZE);
}

__attribute__((visibility("default")))
const Game game = {init, boot, step, pw_save, copy, &g_state, &g_ui, pixels};
