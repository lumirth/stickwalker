#pragma once
#include <stdbool.h>

/* Weak-drive pull-up check parameters (shared with host Monte Carlo verification):
 * GPIO_DRIVE_CAP_1 (~140 ohm, <=23 mA into a dead GND short) with ADC >= 700 mV
 * separates 3.5 mA outdoor sunlight + 450 ohm loose contact (>830 mV) from
 * <=20 ohm GND shorts (<580 mV) across full VDD and ADC_ATTEN_DB_6 tolerances. */
#define DIODE_WEAK_DRIVE_CAP 1u
#define DIODE_WEAK_DRIVE_MV 700u

typedef enum { DIODE_HIDDEN, DIODE_MISSING, DIODE_REVERSED, DIODE_READY, DIODE_ACTIVE } DiodeIcon;
typedef struct { DiodeIcon icon; bool receive_safe; } DiodeProbe;
typedef struct { int up, both, down; } DiodeBiasWindow;

/* Shared polarity classifier (used by diode.c and host Monte Carlo tests).
 * Every sweep window must satisfy either:
 *  - photocurrent proof: sustained positive voltage >= 80 mV under internal
 *    pull-down (a correctly reverse-biased cathode-on-GPIO5 diode can only
 *    pull GPIO5 toward GND/negative, never positive >= 80 mV), OR
 *  - dark/dim junction proof: weak pull-up and dual-pull both clamp near V_F
 *    within [-25, +65] mV across V_F, up to 450 ohm contact, and +/-35 mV ADC error.
 * Allowing each window to pass either proof keeps detection 100% reliable even
 * when 100/120 Hz room lighting sweeps a reversed diode between 40 mV and 450 mV. */
static inline DiodeIcon diode_bias_state(const DiodeBiasWindow windows[3])
{
    int minimum = 10000, maximum = 0;
    bool all_photo = true, all_rev = true;
    for (unsigned i = 0; i < 3; ++i) {
        const DiodeBiasWindow *w = &windows[i];
        if (w->up < minimum) minimum = w->up;
        if (w->up > maximum) maximum = w->up;
        bool photo = w->down >= 80 && w->down <= 900 && w->up >= w->down - 30;
        bool junc = w->up >= 300 && w->up <= 1050 && w->down >= -60 &&
                    w->down <= 900 && w->up - w->both >= -25 && w->up - w->both <= 65;
        all_photo &= photo;
        all_rev &= (photo || junc);
    }
    return all_photo || (all_rev && maximum - minimum <= 120)
        ? DIODE_REVERSED : DIODE_HIDDEN;
}

/* Owns G4/G5 only before optical capture starts; no background probing. */
DiodeProbe diode_probe(void);
/* Post-5V-power pulldown check to catch an off-by-one 5V-to-G5 header miswire. */
bool diode_post_power_safe(void);
