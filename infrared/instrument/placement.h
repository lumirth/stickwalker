#pragma once
#include <stdbool.h>

enum Assistance { NO_UP, UP_TWO_TICKS, UP_ONE_TICK, UP_LAST_EDGE, UP_ADAPT, UP_WORD };

typedef struct {
    int period, pull, read, early, up; // no pull or up means floating
    int extra;                         // additional spacing, keep the middle G5 read fixed
} Setting;

typedef struct {
    Setting setting;
    enum { FREE_DISCHARGE, FIND_PULL, MOVE_READS, LATE_ONLY, MOVE_TWELVE, MOVE_AGAIN } question;
    int low, high, index, first, count;
    int initial, probe, previous, neighbor;
    bool spread, stable;
    bool split, tune, one_phase;
    enum Assistance assist;
    enum ReadBank { AUTO_BANK, TIGHT_BANK, WIDE_BANK } bank;
    int fallback;
    bool ready, failed;
} Placement;
void locate(Placement *, int period);
void answer(Placement *, int highs);
