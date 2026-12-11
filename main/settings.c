#include "settings.h"
#include "audio.h"
#include "display.h"
#include "nvs.h"
#include <string.h>

_Static_assert(CONTROL_LAYOUTS == sizeof(((ManagementSettings *)0)->mappings),
               "Keep the four USB layout mappings compatible with Desktop");
_Static_assert(PALETTES == sizeof(((ManagementSettings *)0)->names) / sizeof(*palette_names),
               "Keep the six USB palettes compatible with Desktop");

static bool palette_name_valid(const char name[16])
{
    if (!name[0] || name[0] == ' ') {
        return false;
    }
    for (unsigned i = 0; i < 16; ++i) {
        if (!name[i]) {
            return name[i - 1] != ' ';
        }
        if (name[i] < 32 || name[i] > 126 || name[i] == '|') {
            return false;
        }
    }
    return false;
}

static bool settings_valid(const Settings *saved)
{
    return saved->palette < PALETTES && saved->reverse <= 1 &&
           controls_valid(&saved->controls);
}

void settings_load(Settings *settings, bool nvs_ready)
{
    *settings = (Settings){.controls = {.layout = 1, .mappings = {1, 0, 4, 1}}, .sound = SOUND_PIEZO};
    display_palette_table(NULL, true);
    if (!nvs_ready) return;
    nvs_handle_t nvs;
    if (nvs_open("stick", NVS_READONLY, &nvs) != ESP_OK) {
        return;
    }
    uint16_t table[PALETTES][4];
    size_t table_size = sizeof(table);
    if (nvs_get_blob(nvs, "palettes", table, &table_size) == ESP_OK && table_size == sizeof(table))
        display_palette_table(table, true);
    char names[PALETTES][16];
    size_t names_size = sizeof(names);
    if (nvs_get_blob(nvs, "names", names, &names_size) == ESP_OK && names_size == sizeof(names)) {
        for (unsigned i = 0; i < PALETTES; ++i) {
            if (palette_name_valid(names[i])) {
                memcpy(palette_names[i], names[i], sizeof(names[i]));
            }
        }
    }
    Settings saved = *settings;
    size_t mappings_size = sizeof(saved.controls.mappings);
    bool keyed = nvs_get_u8(nvs, "palette", &saved.palette) == ESP_OK &&
                 nvs_get_u8(nvs, "orientation", &saved.reverse) == ESP_OK &&
                 nvs_get_u8(nvs, "layout", &saved.controls.layout) == ESP_OK &&
                 nvs_get_blob(nvs, "mappings", saved.controls.mappings, &mappings_size) == ESP_OK &&
                 mappings_size == sizeof(saved.controls.mappings);
    uint8_t mode;
    if (keyed && settings_valid(&saved)) *settings = saved;
    if (nvs_get_u8(nvs, "sound", &mode) == ESP_OK && mode < SOUND_MODES) settings->sound = mode;
    nvs_close(nvs);
    audio_mode(settings->sound);
}

bool settings_save(const Settings *settings)
{
    nvs_handle_t nvs;
    if (nvs_open("stick", NVS_READWRITE, &nvs) != ESP_OK) return false;
    uint16_t table[PALETTES][4];
    display_palette_table(table, false);
    bool ok = nvs_set_u8(nvs, "palette", settings->palette) == ESP_OK &&
              nvs_set_u8(nvs, "orientation", settings->reverse) == ESP_OK &&
              nvs_set_u8(nvs, "layout", settings->controls.layout) == ESP_OK &&
              nvs_set_blob(nvs, "mappings", settings->controls.mappings, sizeof(settings->controls.mappings)) == ESP_OK &&
              nvs_set_u8(nvs, "sound", settings->sound) == ESP_OK &&
              nvs_set_blob(nvs, "palettes", table, sizeof(table)) == ESP_OK &&
              nvs_set_blob(nvs, "names", palette_names, sizeof(palette_names)) == ESP_OK &&
              nvs_commit(nvs) == ESP_OK;
    nvs_close(nvs);
    return ok;
}

void settings_export(const Settings *settings, ManagementSettings *out)
{
    out->palette = settings->palette;
    out->reverse = settings->reverse;
    out->layout = settings->controls.layout;
    memcpy(out->mappings, settings->controls.mappings, sizeof(out->mappings));
    uint16_t colors[PALETTES][4];
    display_palette_table(colors, false);
    memcpy(out->colors, colors, sizeof(colors));
    memcpy(out->names, palette_names, sizeof(palette_names));
}

bool settings_import(Settings *settings, const ManagementSettings *next)
{
    Settings updated = *settings;
    updated.palette = next->palette & ~MANAGE_PALETTE_ONLY;
    if (!(next->palette & MANAGE_PALETTE_ONLY)) {
        updated.reverse = next->reverse;
        updated.controls.layout = next->layout;
        memcpy(updated.controls.mappings, next->mappings, sizeof(next->mappings));
    }
    if (!settings_valid(&updated)) return false;
    for (unsigned i = 0; i < PALETTES; ++i) {
        if (!palette_name_valid(next->names[i])) return false;
    }
    *settings = updated;
    memcpy(palette_names, next->names, sizeof(palette_names));
    uint16_t colors[PALETTES][4];
    memcpy(colors, next->colors, sizeof(colors));
    display_palette_table(colors, true);
    return true;
}
