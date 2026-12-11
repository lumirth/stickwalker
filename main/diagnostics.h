#pragma once
#include <stdint.h>

// What the firmware was doing, kept across a reset in RTC memory.
typedef enum {
    ACTIVITY_BOOT = 1,
    ACTIVITY_GAME,
    ACTIVITY_LINK,
    ACTIVITY_SAVE,
    ACTIVITY_USB,
    ACTIVITY_SLEEP,
} Activity;

#pragma pack(push, 1)
typedef struct {
    uint8_t diode_icon;         // DiodeIcon
    uint8_t floating_blocks;    // Final floating blocks
    uint8_t tx_pulse_ticks;     // Final TX pulse width in 80 MHz ticks (100..160)
    uint8_t alpha_q8;           // Floating compensation slope
    uint16_t rail_mv;           // Last measured 5 V IR rail voltage (mV)
    uint16_t background_cycles; // Quiet background crossing duration (CPU cycles)
    uint16_t allowance_q8;      // Noise allowance in 1/256-cycle units
    uint16_t reconfigures;
    uint16_t overflows;
    uint16_t framing_errors;
} IrTelemetry;
#pragma pack(pop)

void diagnostics_init(void);
void diagnostics_mark(Activity activity, uint64_t now_us);
// Records how the last connection ended, for a host to read later.
void diagnostics_link(uint8_t result, uint8_t phase, uint8_t last_command, uint16_t packets, uint16_t damaged);
// Call once the sampler has stopped.
void diagnostics_ir(const IrTelemetry *telemetry);
// Appends the diagnostics record to a status reply; returns its length.
unsigned diagnostics_status(uint8_t *out);
