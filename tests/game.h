#pragma once
#include <stdbool.h>
#include <stdint.h>

// The test host presents the same byte, button, display and clock interfaces
// as the board. Each loaded game owns a separate EEPROM, journal and runtime.
#pragma pack(push, 8)
typedef struct {
    void *context;
    uint64_t now;
    unsigned program_us, erases, programs, starts, stops, frames, tones;
    uint8_t id, held, result;
    bool storage_ready, storage_error, fail_writes;
    uint8_t outcome;
    bool (*start)(void *);
    bool (*send)(void *, const uint8_t *, unsigned);
    int (*receive)(void *, uint8_t *, unsigned);
    void (*stop)(void *);
} Host;

typedef struct {
    void (*init)(Host *host, const uint8_t *image);
    void (*boot)(void);
    void (*step)(uint8_t held);
    bool (*save)(void);
    void (*copy)(uint8_t *image);
    const void *state;
    const void *ui;
    const uint8_t *pixels;
} Game;
#pragma pack(pop)
