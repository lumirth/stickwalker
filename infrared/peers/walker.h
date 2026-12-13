#pragma once
#pragma pack(push, 2)
#include "project.h"
#include "support/ir.h"
#pragma pack(pop)
#include <stdbool.h>

// The simulation grid represents both a whole SCI3 bit and a watch
// tick exactly. One H8 system clock period spans two simulation units.
enum {
    H8_HZ = 3686400,
    SCI_BAUD = H8_HZ / 32,
    WATCH_HZ = 32768,
    GRID_HZ = 2 * H8_HZ,
    COUNT = GRID_HZ / WATCH_HZ,
    CHAR_TIME = 10 * GRID_HZ / SCI_BAUD,
    NO_BYTE = -1
};
#define GRID_PER_US (GRID_HZ / 1e6)
_Static_assert(SCI_BAUD == 115200 && COUNT * WATCH_HZ == GRID_HZ &&
                   CHAR_TIME * SCI_BAUD == 10 * GRID_HZ,
               "Derive SCI3 from H8 phi, then choose a grid exact for both SCI3 and Timer W");
typedef struct {
    u32 start;
    unsigned size;
    u8 wire[136];
} Burst;

typedef struct {
    bool serial;
    u32 program, ready, bytes, pages, extra;
} Storage;

typedef struct {
    Storage storage;
    RuntimeState state;
    Workspace work;
    PresentationState ui;
    u8 image[EEPROM_CAPACITY];
    double character_ticks;
    u32 disconnected;      // IrFinish, before local rewards and history
    u32 now, packet_delay; // Additional work before the first byte of each packet
    bool done;
    u8 action; // Completion action actually dispatched, before scratch reuse
    Burst tx;
} Walker;

void check_gift(const Walker *w, bool awarded);
typedef enum { RAM_CONTROL, WALKER_SSU } StorageMode;
void provision_as(Walker *w, u8 id, StorageMode mode, DeviceStatus status);
void provision_new(Walker *w, u8 id);
void provision(Walker *w, u8 id, StorageMode mode);
void begin(Walker *w, u32 now);
void poll_walker(Walker *w, u32 now, int byte);
void storage(Walker *w);
void check_storage(void);
