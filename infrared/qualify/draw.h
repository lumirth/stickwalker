#pragma once
#include <stdbool.h>

// Fixed keys keep a given draw reproducible when we add a dimension.
// Share a key only when two quantities should vary together.
typedef enum {
    DRAW_BASE = 13, DRAW_SERIAL = 17, DRAW_RIPPLE = 19, DRAW_SUPPLY = 23, DRAW_HYSTERESIS = 29,
    DRAW_CAP_SCALE = 31, DRAW_FORWARD_PF = 37, DRAW_CAP_SHAPE = 41, DRAW_PULL_SHAPE = 43,
    DRAW_PART = 47, DRAW_PACKING = 53, DRAW_DISTANCE = 59, DRAW_OFFSET = 61, DRAW_HEIGHT = 67,
    DRAW_YAW = 71, DRAW_FLIP = 73, DRAW_WINDOW = 79, DRAW_LEFT_TIP = 83, DRAW_RIGHT_TIP = 89,
    DRAW_EEPROM = 97, DRAW_START = 101, DRAW_WIDTH = 103, DRAW_FILTER = 107, DRAW_ALTERNATE = 109,
    DRAW_LEFT_POWER = 113, DRAW_RIGHT_POWER = 127, DRAW_DIM = 131, DRAW_INTENSITY = 137,
    DRAW_RESPONSE = 139, DRAW_EDGE = 149, DRAW_ECHO = 151, DRAW_RELEASE = 157, DRAW_PHASE = 163,
    DRAW_HZ = 167, DRAW_ROLE = 173, DRAW_POLL = 179, DRAW_DISPATCH = 181, DRAW_PROGRAM = 191,
    DRAW_DARK = 193, DRAW_LEAK = 197, DRAW_STRENGTH = 199, DRAW_TAIL = 211, DRAW_SETTLING = 223,
    DRAW_ROTATION = 227, DRAW_ROLL = 229, DRAW_SPI = 233, DRAW_PARTNER = 239, DRAW_MOTION = 241,
    DRAW_PERIOD = 251, DRAW_HIGH = 257, DRAW_FIRST = 263, DRAW_CHARGE = 269, DRAW_LEVEL = 271,
    DRAW_TURN = 277,
} Coordinate;

double draw_unit(unsigned index, Coordinate column);
double radical(unsigned index, unsigned prime);
unsigned partner_index(unsigned index);
bool right_first(unsigned index);
unsigned field_job(unsigned index);
void check_draws(void);
