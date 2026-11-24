#pragma once
#include <stdbool.h>

typedef enum { DIODE_HIDDEN, DIODE_MISSING, DIODE_REVERSED, DIODE_READY, DIODE_ACTIVE } DiodeIcon;
typedef struct { DiodeIcon icon; bool receive_safe; } DiodeProbe;

/* Owns G4/G5 only before optical capture starts; no background probing. */
DiodeProbe diode_probe(void);
/* Post-5V-power pulldown check to catch an off-by-one 5V-to-G5 header miswire. */
bool diode_post_power_safe(void);
