#pragma once
#include "program.h"
#include "../../main/infrared/radio.h"

// CPU instructions and MMIO in 240 MHz ticks. Synchronous stalls
// until the next APB edge. Posted stalls only on readback. Independent
// keeps CPU issue running at the selected price, with the pin changing
// on the last available edge. Immediate has no bus quantization.
typedef struct {
    unsigned issue, write, branch, loop;
    enum { IMMEDIATE, SYNCHRONOUS, POSTED, INDEPENDENT } bus;
} Price;

typedef struct {
    Price price;
    void *pin;
    bool (*step)(void *pin, uint64_t tick, unsigned load);
    unsigned (*sample)(void *pin, const Program *program);
    uint64_t tick;
    unsigned phase; // APB phase relative to the CPU epoch
    unsigned pin_load;
    unsigned calls, trigger, words;
    uint16_t ring[IR_RING];
} Sampler;

void ask(void *, Exposure, uint16_t words[IR_CAL]);
int listen_radio(Sampler *s, const Receiver *r, unsigned wait_us, uint8_t wire[PW_IR_CAPACITY]);

typedef enum {
    APB,
    FAST,
    SLOW,
    LONG_BUS,
    BUSY,
    EARLY_STORE,
    SHORT_BUS,
    GRID,
    HEAVY,
    TIMINGS
} Timing;
extern const Price price[TIMINGS];
extern const char *const timing[TIMINGS];
