#pragma once
#include "clock_fit.h"
#include <stdint.h>

// Desktop experiment, times in 240 MHz cycles. The reader knows its own
// repeating actions, nine digital inputs and local TX state.
typedef struct {
    int first, last, slot, peak;
} Mark;

typedef struct {
    double lo, hi;
} Range;
typedef struct {
    Range clock, narrow;
} Evidence;
typedef struct {
    Evidence evidence;
    ClockFit compact;
    unsigned peak;
    int period, threshold, motion;
    int ring[16], seen, half;
    unsigned gates, origin, refused, decided, later, invalid, trains, borrowed;
    int needed, single, multiple; // Intersection of movement budgets over accepted trains
    unsigned uncertain, unresolved;
    unsigned accepted, triple, independent, faint, flashes;
    int start, last, due, frame, used, processed;
    bool blocked, broken, valley;
    Mark pulse[184 * 9];
    int sealed;
    unsigned char bytes[184];
} Listener;

void listen_begin(Listener *, int period, int threshold, int motion);
void listen_break(Listener *);
int listen_count(Listener *, int highs);
