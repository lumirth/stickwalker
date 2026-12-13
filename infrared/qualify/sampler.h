#pragma once
#include "../../main/infrared/radio.h"

// Issue and bus costs in 240 MHz cycles. A write reaches the pad at
// the next bus edge. A synchronous port also holds the following issue.
typedef struct {
    unsigned issue, write, branch;
    enum { IMMEDIATE, SYNCHRONOUS, POSTED } bus;
} Price;

typedef struct {
    Price price;
    void *pin;
    bool (*step)(void *pin, uint64_t tick, unsigned load);
    uint64_t tick;
    unsigned pin_load;
    unsigned calls, trigger, words;
    uint16_t ring[IR_RING];
} Sampler;

void ask(void *, Exposure, uint16_t words[IR_CAL]);
int listen_radio(Sampler *s, const Receiver *r, unsigned wait_us, uint8_t wire[PW_IR_CAPACITY]);

typedef enum { APB, FAST, SLOW, LONG_BUS, BUSY, EARLY_STORE, SHORT_BUS, TIMINGS } Timing;
extern const Price price[TIMINGS];
extern const char *const timing[TIMINGS];
