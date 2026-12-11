#pragma once
#include "controls.h"
#include "management.h"

typedef struct {
    uint8_t palette;
    uint8_t reverse;
    Controls controls;
    uint8_t sound; // Stick only
} Settings;

void settings_load(Settings *settings, bool nvs_ready);
bool settings_save(const Settings *settings);
void settings_export(const Settings *settings, ManagementSettings *out);
bool settings_import(Settings *settings, const ManagementSettings *next);
