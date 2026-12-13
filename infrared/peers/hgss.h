#pragma once
#include <stdbool.h>
#include <stdint.h>

// Overlay 112 buffers. Each multi-byte field retains the order on the wire.
// The game supplies a job, the link worker fills the returned fields.
typedef enum {
    DS_RESET = 0x2a,
    DS_SEND = 0x32,
    DS_RETURN = 0x40,
    DS_UPDATE = 0x52,
    DS_COLLECT = 0x60
} DsMode;

typedef struct {
    DsMode mode;
    bool compressed;
    uint8_t trainer[104], resources[0x8c50], course[0x28be], record[548];
    uint8_t device[104], name[42], walk[0xd4c], events[0x6c8], friends[5480];
} HgssJob;

typedef struct {
    enum { LISTEN, PENDING, LINKED, REGISTERED, REFUSED, COMPLETE, TIMED_OUT } state;
    uint32_t token;
    uint64_t last;
    unsigned errors;
    uint32_t steps;
    unsigned writes, size[2];
    uint8_t wire[2][136];

    HgssJob *job; // NULL runs just the registration gate on an already paired unit.
    unsigned result, expected, pages, packed, reads;
    unsigned address, left, chunk;
    uint8_t *cursor;
    enum { ASSETS, COURSE, RECORD, NAME, WALK, EVENTS, FRIENDS } segment;
} Hgss;

// One SPI read range per call, time in OS_GetTick units. Zero to two writes.
void read_range(Hgss *ds, uint64_t tick, unsigned count, const uint8_t *wire);
