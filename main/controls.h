#pragma once
#include "board.h"

enum { CONTROL_LAYOUTS = 4, CONTROL_WAKE = 0x40, CONTROL_SETTINGS = 0x80 };

typedef struct {
    uint8_t layout;
    uint8_t mappings[CONTROL_LAYOUTS];
} Controls;

bool controls_valid(const Controls *controls);
const char *controls_layout(const Controls *controls);
const char *controls_gesture(const Controls *controls, unsigned index);
const char *controls_action(const Controls *controls, unsigned index);
void controls_cycle(Controls *controls, unsigned index);
void controls_wait_release(void);
uint8_t controls_read(const Controls *controls, Switches switches, uint64_t now, bool playing, bool asleep);
