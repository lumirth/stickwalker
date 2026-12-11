#include "controls.h"
#include "pokewalker_host.h"
#include <string.h>

enum { SETTINGS_HOLD_US = 1500000 };

typedef enum { INPUT_IDLE, INPUT_PRESSING, INPUT_WAIT_RELEASE } InputPhase;

typedef struct {
    InputPhase phase;
    uint8_t switches;
    uint64_t power_since;
} Input;

typedef struct {
    uint8_t used;
    uint8_t gestures[3];
    const char *name;
} Layout;

static const Layout layouts[] = {
    {POWER | FRONT, {POWER, FRONT, POWER | FRONT}, "Power + Front"},
    {ALL_BUTTONS, {POWER, FRONT, SIDE}, "All three"},
    {FRONT | SIDE, {FRONT, SIDE, FRONT | SIDE}, "Front + Side"},
    {POWER | SIDE, {POWER, SIDE, POWER | SIDE}, "Power + Side"},
};
// Each index lists the gestures for Left, Center and Right respectively.
static const uint8_t permutations[][3] = {
    {0, 1, 2}, {0, 2, 1}, {1, 0, 2}, {1, 2, 0}, {2, 0, 1}, {2, 1, 0},
};

static Input input;

_Static_assert(sizeof(layouts) / sizeof(*layouts) == CONTROL_LAYOUTS, "Update the stored layout count");

bool controls_valid(const Controls *controls)
{
    if (controls->layout >= CONTROL_LAYOUTS) return false;
    for (unsigned i = 0; i < CONTROL_LAYOUTS; ++i) {
        if (controls->mappings[i] >= sizeof(permutations) / sizeof(*permutations)) return false;
    }
    return true;
}

const char *controls_layout(const Controls *controls)
{
    return layouts[controls->layout].name;
}

static const char *physical(uint8_t mask)
{
    switch (mask) {
    case POWER: return "Power";
    case FRONT: return "Front";
    case SIDE: return "Side";
    case POWER | FRONT: return "Power + Front";
    case FRONT | SIDE: return "Front + Side";
    default: return "Power + Side";
    }
}

static uint8_t logical(const Controls *controls, uint8_t mask)
{
    static const uint8_t inputs[] = {LEFT, CENTER, RIGHT};
    const Layout *layout = &layouts[controls->layout];
    const uint8_t *mapping = permutations[controls->mappings[controls->layout]];
    for (unsigned i = 0; i < 3; ++i) {
        if (mask == layout->gestures[mapping[i]]) {
            return inputs[i];
        }
    }
    return 0;
}

static unsigned selected_input(const Controls *prefs, unsigned index)
{
    const uint8_t *mapping = permutations[prefs->mappings[prefs->layout]];
    for (unsigned input = 0; input < 3; ++input) {
        if (mapping[input] == index) {
            return input;
        }
    }
    return 0;
}

void controls_cycle(Controls *controls, unsigned index)
{
    uint8_t mapping[3];
    memcpy(mapping, permutations[controls->mappings[controls->layout]], sizeof(mapping));
    unsigned previous = selected_input(controls, index), next = (previous + 1) % 3;
    mapping[previous] = mapping[next];
    mapping[next] = index;
    for (unsigned i = 0; i < sizeof(permutations) / sizeof(*permutations); ++i) {
        if (!memcmp(mapping, permutations[i], sizeof(mapping))) {
            controls->mappings[controls->layout] = i;
            return;
        }
    }
}

const char *controls_gesture(const Controls *controls, unsigned index)
{
    return physical(layouts[controls->layout].gestures[index]);
}

const char *controls_action(const Controls *controls, unsigned index)
{
    static const char *const labels[] = {"Left", "Center", "Right"};
    return labels[selected_input(controls, index)];
}

void controls_wait_release(void)
{
    input = (Input){.phase = INPUT_WAIT_RELEASE};
}

static uint8_t three_button_input(const Controls *controls, Switches switches, bool playing)
{
    uint8_t direct = switches.pressed & (FRONT | SIDE);
    if (playing) {
        direct |= switches.held & (FRONT | SIDE);
    }
    // Power is dispatched on release, so a hold can open Settings.
    direct |= switches.released & POWER;
    uint8_t levels = 0;
    for (unsigned bit = FRONT; bit <= POWER; bit <<= 1) {
        if (direct & bit) {
            levels |= logical(controls, bit);
            if (!playing) {
                break;
            }
        }
    }
    return levels;
}

uint8_t controls_read(const Controls *controls, Switches switches, uint64_t now, bool playing, bool asleep)
{
    if (input.phase == INPUT_WAIT_RELEASE) {
        if (!switches.held) {
            input = (Input){0};
        }
        return 0;
    }
    if (asleep) {
        if (!switches.pressed) return 0;
        input = (Input){.phase = switches.held ? INPUT_WAIT_RELEASE : INPUT_IDLE};
        return CONTROL_WAKE;
    }

    if ((switches.pressed & POWER) && switches.held == POWER) {
        input.power_since = now;
    }
    if (switches.held != POWER || (switches.pressed & (FRONT | SIDE))) {
        input.power_since = 0;
    }
    if (playing && input.power_since &&
        now - input.power_since >= SETTINGS_HOLD_US) {
        controls_wait_release();
        return CONTROL_SETTINGS;
    }

    uint8_t used = layouts[controls->layout].used;
    if (used == ALL_BUTTONS) {
        return three_button_input(controls, switches, playing);
    }
    uint8_t down = switches.held & used;
    uint8_t pressed = switches.pressed & used;
    if (input.phase == INPUT_IDLE && (pressed || down)) {
        input.phase = INPUT_PRESSING;
        input.switches = down ? down : pressed;
    }
    if ((down | pressed) == used) {
        input.switches = used;
    }
    if (down || input.phase == INPUT_IDLE) {
        return 0;
    }
    uint8_t result = logical(controls, input.switches);
    input = (Input){0};
    return result;
}
