#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    DIODE_OFF, // outside Connect, asleep or input unavailable
    DIODE_MISSING,
    DIODE_REVERSED,
    DIODE_READY,
} Diode;

typedef struct {
    uint16_t fall, rise; // elapsed cycles at 240 MHz, clipped at the end of the observation
} Swing;

typedef enum {
    DIODE_HELD,       // retained a weak charge with both pulls open
    DIODE_DISCHARGED, // lost it during the open interval
    DIODE_ACTIVE,     // needed the active drive
    DIODE_CLAMPED,    // low even during active drive
} DiodeBias;

typedef struct {
    Swing g4, g5, g6;
    uint8_t state, bias;
} DiodeReading;

static inline unsigned swing(Swing s) {
    return s.fall + s.rise;
}

Diode diode_state(const DiodeReading *reading);
Diode diode_check(uint64_t now);
bool diode_charges(unsigned mask);
