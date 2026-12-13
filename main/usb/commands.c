#include "management.h"
#include "audio.h"
#include "diagnostics.h"
#include "infrared/report.h"
#include "esp_app_desc.h"
#include "esp_mac.h"
#include "pokewalker_host.h"
#include "save.h"
#include "ui.h"
#include <string.h>

typedef struct {
    unsigned op;
    size_t position;
    uint64_t deadline;
} Transfer;

static Transfer transfer;

bool management_busy(void)
{
    return transfer.op != 0;
}

static bool capture_save(void)
{
    audio_off();
    if (ui_asleep()) {
        board_motion_drain();
    }
    pw_tick();
    if (ui_recovering() || !pw_save()) return false;
    return !ui_recovering();
}

static void transfer_clear(void)
{
    if (transfer.op == MANAGE_WRITE) {
        if (!save_cancel_import()) pw_host_fault("Could not reload the interrupted import");
    }
    transfer = (Transfer){0};
}

static bool begin_import(void)
{
    transfer_clear();
    bool recovery = ui_recovering();
    if (!recovery && !capture_save()) {
        return false;
    }
    if (!save_begin_import(recovery)) return false;
    transfer.op = MANAGE_WRITE;
    return true;
}

static unsigned invalid_transfer(void)
{
    transfer_clear();
    return MANAGE_INVALID;
}

static bool finish_import(void)
{
    bool committed = save_finish_import();
    transfer = (Transfer){0};
    if (!committed) {
        return false;
    }
    ui_restart();
    pw_init();
    return !ui_recovering();
}

unsigned management_request(unsigned op, const uint8_t *in, size_t count,
                            uint8_t *out, size_t *length)
{
    if (op == MANAGE_STATUS && !count) {
        ManagementStatus status = {0};
        const esp_app_desc_t *app = esp_app_get_description();
        memcpy(status.version, app->version, sizeof(status.version));
        memcpy(status.build, app->app_elf_sha256, sizeof(status.build));
        esp_efuse_mac_get_default(status.mac);
        status.state = ui_recovering() ? 2 : 0;
        Battery battery = board_battery();
        status.battery_mv = battery.millivolts;
        status.external_power = battery.external;
        ui_read_settings(&status.settings);
        memcpy(out, &status, sizeof(status));
        *length = sizeof(status) + diagnostics_status(out + sizeof(status));
        *length += ir_report_status(out + *length);
        return MANAGE_OK;
    }
    if (management_busy() && op != transfer.op) {
        return MANAGE_BUSY;
    }
    if (op == MANAGE_REPORT && count == sizeof(uint64_t) + sizeof(uint32_t)) {
        uint64_t start;
        uint32_t offset;
        memcpy(&start, in, sizeof(start));
        memcpy(&offset, in + sizeof(start), sizeof(offset));
        *length = ir_report_read(start, offset, out, MANAGE_PAYLOAD - 1);
        return *length ? MANAGE_OK : MANAGE_INVALID;
    }
    if (op == MANAGE_IDENTIFY && !count) {
        ui_identify();
        return MANAGE_OK;
    }
    if (op == MANAGE_SETTINGS && count == sizeof(ManagementSettings)) {
        ManagementSettings next;
        memcpy(&next, in, sizeof(next));
        return ui_apply_settings(&next) ? MANAGE_OK : MANAGE_INVALID;
    }
    if (op == MANAGE_WRITE) {
        if (!count) {
            if (!begin_import()) {
                return MANAGE_FAILED;
            }
            uint8_t blank[256];
            memset(blank, 0xff, sizeof(blank));
            for (unsigned offset = 0; offset < EEPROM_SIZE; offset += sizeof(blank)) {
                pw_host_eeprom_write(offset, blank, sizeof(blank));
            }
            return finish_import() ? MANAGE_OK : MANAGE_FAILED;
        }
        if (count <= sizeof(uint32_t)) {
            return invalid_transfer();
        }
        uint32_t offset;
        memcpy(&offset, in, sizeof(offset));
        size_t bytes = count - sizeof(offset);
        if (offset > EEPROM_SIZE || bytes > EEPROM_SIZE - offset) {
            return invalid_transfer();
        }
        if (!offset) {
            if (bytes < 8 || memcmp(in + sizeof(offset), "nintendo", 8)) {
                return invalid_transfer();
            }
            if (!begin_import()) {
                return MANAGE_FAILED;
            }
        }
        if (transfer.op != MANAGE_WRITE || offset != transfer.position) {
            return invalid_transfer();
        }
        pw_host_eeprom_write(offset, in + sizeof(offset), bytes);
        transfer.position += bytes;
        transfer.deadline = pw_host_now_us() + 2000000;
        if (transfer.position == EEPROM_SIZE) {
            return finish_import() ? MANAGE_OK : MANAGE_FAILED;
        }
        return MANAGE_OK;
    }
    if (ui_recovering()) {
        return MANAGE_BUSY;
    }
    if (op == MANAGE_PREPARE && !count) {
        return capture_save() && ui_flush_settings() ? MANAGE_OK : MANAGE_FAILED;
    }
    if (op == MANAGE_READ) {
        ManagementRead page;
        if (count != sizeof(page)) return invalid_transfer();
        memcpy(&page, in, sizeof(page));
        if (!page.length || page.length > MANAGE_PAYLOAD - 1 ||
            page.offset > EEPROM_SIZE - page.length) {
            return invalid_transfer();
        }
        if (!page.offset) {
            transfer_clear();
            if (!capture_save()) {
                return MANAGE_FAILED;
            }
            transfer.op = MANAGE_READ;
        }
        if (transfer.op != MANAGE_READ || page.offset != transfer.position) {
            return invalid_transfer();
        }
        pw_host_eeprom_read(page.offset, out, page.length);
        *length = page.length;
        transfer.position += page.length;
        transfer.deadline = pw_host_now_us() + 2000000;
        if (transfer.position == EEPROM_SIZE) {
            transfer_clear();
        }
        return MANAGE_OK;
    }
    return MANAGE_INVALID;
}

void management_poll(uint64_t now)
{
    management_receive();
    // USB can briefly report a disconnect during flash writes. Only a missed
    // page deadline releases the image while the host is transferring it.
    if (management_busy() && now >= transfer.deadline) transfer_clear();
}
