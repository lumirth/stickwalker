/* Link the command handler with the real save service. No USB transport or game loop. */
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include "audio.h"
#include "diagnostics.h"
#include "infrared/report.h"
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

static void check_report(void)
{
    uint64_t start = 0x200001234ull;
    uint8_t page[12] = {0};
    memcpy(page, &start, sizeof(start));
    assert(management_request(MANAGE_REPORT, page, sizeof(page), reply, &length) == MANAGE_INVALID);
    DiodeReading seated = {{23, 20}, {76, 62}, {26, 21}, DIODE_READY};
    ir_report_diode(start - 132000, seated);
    ir_report_begin(start, 3900, true);
    assert(management_request(MANAGE_REPORT, page, sizeof(page), reply, &length) == MANAGE_INVALID);
    static uint16_t ring[IR_RING];
    for (unsigned i = 0; i < IR_RING; i++) ring[i] = (5 << 12) | ((i * 309) & IR_STAMP);
    Receiver aim = {{OPEN, OPEN, OPEN, 1, 1, 107, 1}, 309, 5, 0, 2, 234, IR_DISCOVERY};
    // An independent linear clock. 200 fixed cycles plus the three
    // delays, with a quiet landing of five highs in all three queries.
    uint16_t samples[IR_CAL];
    Exposure questions[] = {{OPEN, OPEN, OPEN, 1, 1, 10, 1},
                            {OPEN, OPEN, OPEN, 1, 1, 82, 1}, aim.gate};
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned j = 0; j < IR_CAL; j++)
            samples[j] = (5 << 12) | ((j * (202 + questions[i].after)) & IR_STAMP);
        ir_report_probe(questions[i], samples);
    }
    ir_report_aim(&aim);
    uint8_t wire[136] = {0x56};
    for (unsigned i = 0; i < sizeof(wire); ++i) {
        for (unsigned j = 0; j <= 8; j++) {
            if (j && (wire[i] & (1u << (j - 1)))) continue;
            unsigned at = 2500 + ((10 * i + j) * 6250 + 463) / 927;
            ring[at] &= IR_STAMP;
        }
    }
    for (unsigned i = 0; i < 368; i++) {
        uint64_t at = start + 100 + 16000 * i;
        ir_report_listen(at, at + 14000, wire, 136, &aim, 112, i * IR_RING + 2503,
                         i * IR_RING + 12201, ring);
        ir_report_send(at + 15000, at + 15800, wire, 8, 35, IR_READY, (IrCheck){4, 6, IR_CENTERED});
    }
    ir_report_end(start + 6000000, 0, PW_IR_SAVED, 60000, 12000);
    ir_report_diode(start + 6400000, (DiodeReading){.state = DIODE_MISSING});
    assert(management_request(MANAGE_STATUS, NULL, 0, reply, &length) == MANAGE_OK);
    assert(length == sizeof(ManagementStatus) + 32); // no reset history in this fixture
    uint8_t summary[32];
    memcpy(summary, reply + sizeof(ManagementStatus), sizeof(summary));
    assert(!memcmp(summary, "SWIR\1", 5) && summary[5] == (64 | 32 | 3) && !summary[6] && !summary[7]);
    static uint8_t bytes[88 + 16 + 3 * 30 + 368 * 172 + sizeof(ring)];
    uint32_t size;
    memcpy(&size, summary + 16, 4);
    assert(size == sizeof(bytes));
    for (uint32_t at = 0; at < size; at += length) {
        memcpy(page + 8, &at, sizeof(at));
        assert(management_request(MANAGE_REPORT, page, sizeof(page), reply, &length) == MANAGE_OK);
        assert(length && length < MANAGE_PAYLOAD && at + length <= size && !management_busy());
        memcpy(bytes + at, reply, length);
    }
    assert(!memcmp(summary, bytes, sizeof(summary)));
    assert(!memcmp(bytes + 88, &seated, sizeof(seated)) && bytes[102] == 132 &&
           "Keep the inspection from before Connect, even after the diode comes out");
    assert(!memcmp(bytes + size - sizeof(ring), ring, sizeof(ring)));
    FILE *out = fopen("report.swir", "wb");
    assert(out && fwrite(bytes, 1, size, out) == size && !fclose(out));
    memcpy(page + 8, &size, sizeof(size));
    assert(management_request(MANAGE_REPORT, page, sizeof(page), reply, &length) == MANAGE_INVALID);
    memset(page + 8, 0, sizeof(size));
    ir_report_begin(start + 8000000, 3900, false);
    ir_report_fault(IR_CLOCK);
    ir_report_end(start + 8000100, 2, PW_IR_UNCHANGED, 0, 0);
    assert(management_request(MANAGE_REPORT, page, sizeof(page), reply, &length) == MANAGE_INVALID &&
           "Reject stale report requests after the next exchange starts");
    assert(management_request(MANAGE_REPORT, page, 8, reply, &length) == MANAGE_INVALID);
    assert(ir_report_read(start + 8000000, 0, reply, sizeof(reply)) == 88 &&
           "Leave out stale socket observations");
    assert(reply[7] == IR_CLOCK);
    ir_report_begin(start + 9000000, 3910, false);
    ir_report_end(start + 9100000, 2, PW_IR_CHECK_PARTNER, 0, 0);
    ir_report_status(reply);
    assert(reply[5] == (32 | 16) && "Distinguish partner uncertainty from local publication");
    // A bad reply can be followed by more listening in the same window
    // and by later probes. Both reuse the entire ring.
    for (int recovers = 0; recovers <= 1; ++recovers) {
        uint64_t when = start + 9500000;
        ir_report_begin(when, 3890, false);
        ir_report_aim(&aim);
        ir_report_send(when, when + 100, wire, 1, 5, IR_READY,
                       (IrCheck){4, 5, IR_CENTERED});
        ring[2501] = ring[2500]; // repeated timestamp makes this burst invalid
        ir_report_listen(when + 110, when + 14500, NULL, PW_IR_INVALID, &aim, 112,
                         2503, IR_RING, ring);
        ir_report_keep_burst();
        memset(ring, 0, sizeof(ring));
        ir_report_listen(when + 14600, when + 15600, NULL, 0, &aim, 112, INT32_MAX, 800, ring);
        ir_report_keep_burst();
        ir_report_send(when + 16000, when + 16100, wire, 1, 5, IR_READY,
                       (IrCheck){0, 2, IR_RETUNED});
        Receiver short_gate = {{DOWN, OPEN, UP, 14, 71, 3, 5}, 315, 5, 0, 1, 79, IR_REPLY};
        ir_report_listen(when + 16110, when + 116110, NULL, 0, &short_gate, 1, INT32_MAX, 76000, ring);
        ir_report_keep_burst();
        ir_report_send(when + 117000, when + 117100, wire, 1, 5, IR_READY,
                       (IrCheck){7, 8, IR_KEPT});
        ir_report_listen(when + 117110, when + 118000, wire, recovers, &aim, 106,
                         recovers ? 42 : INT32_MAX, 800, ring);
        ir_report_end(when + 120000, 2, PW_IR_UNCHANGED, 52000, 12000);
        size = ir_report_read(when, 0, bytes, sizeof(bytes));
        assert(bytes[76] == (recovers ? 7 : 2) && bytes[78] == (recovers ? 106 : 112) &&
               "Keep activity over silence and release its storage on the next burst");
        if (recovers) {
            assert(size == 88 + 7 * 14 + 4 + 1600);
        } else {
            assert(size == 88 + 7 * 14 + 3 + sizeof(ring));
            out = fopen("backoff.swir", "wb");
            assert(out && fwrite(bytes, 1, size, out) == size && !fclose(out));
        }
    }
    puts("USB report spans page boundaries, retains failed discovery and rejects stale reads");
}

void check_usb(const uint8_t *previous, const uint8_t *updated)
{
    check_report();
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
