#pragma once
#include "project.h"
#include "support/ir.h"
#include <stdbool.h>

// 7,372,800 units/s. Each UART character includes the start and stop bits.
enum { COUNT = 225, CHAR_TIME = 640, NO_BYTE = -1 };
typedef struct {
    u32 start;
    unsigned size;
    u8 wire[136];
} Burst;

typedef struct {
    RuntimeState state;
    Workspace work;
    PresentationState ui;
    u8 image[EEPROM_CAPACITY];
    double character_ticks;
    u32 now, packet_delay; // Additional work before the first byte of each packet
    bool done;
    Burst tx;
} Walker;

void check_gift(const Walker *w, bool awarded);
void provision(Walker *w, u8 id);
void begin(Walker *w, u32 now);
void poll_walker(Walker *w, u32 now, int byte);
