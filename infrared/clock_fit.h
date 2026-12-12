#pragma once
#include <stdbool.h>

// Each endpoint is an exact ratio of elapsed cycles to elapsed slots.
// A hull has at most 19 vertices for 184 characters. One temporary
// entry for the incoming point. See conversation.md.
typedef struct {
    int ticks, slots;
} Ratio;
typedef struct {
    Ratio point[20];
    int count;
} ClockHull;
typedef struct {
    ClockHull first_min, first_max, last_min, last_max;
    Ratio lo, hi, narrow_lo, narrow_hi;
    unsigned peak;
} ClockFit;
void clock_start(ClockFit *);
void clock_add(ClockFit *, int first, int last, int slot, int cadence, int motion);
bool clock_possible(const ClockFit *);
bool clock_visible(const ClockFit *);
