#pragma once
#include <stdint.h>

// What the firmware was doing, kept across a reset in RTC memory.
typedef enum {
    ACTIVITY_BOOT = 1,
    ACTIVITY_GAME,
    ACTIVITY_SAVE = 4, // Preserve the activity codes in saved reset records.
    ACTIVITY_USB,
    ACTIVITY_SLEEP,
} Activity;

void diagnostics_init(void);
void diagnostics_mark(Activity activity, uint64_t now_us);
// Appends the diagnostics record to a status reply; returns its length.
unsigned diagnostics_status(uint8_t *out);
