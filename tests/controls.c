#include "controls.h"
#include "pokewalker_host.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *label(uint8_t button)
{
    switch (button) {
    case LEFT: return "Left";
    case CENTER: return "Center";
    case RIGHT: return "Right";
    default: assert(0);
    }
}

int main(void)
{
    const uint8_t gestures[][3] = {
        {POWER, FRONT, POWER | FRONT}, {POWER, FRONT, SIDE},
        {FRONT, SIDE, FRONT | SIDE}, {POWER, SIDE, POWER | SIDE},
    };
    for (unsigned layout = 0; layout < CONTROL_LAYOUTS; ++layout) {
        Controls map = {.layout = layout};
        uint64_t combinations = 0;
        for (unsigned permutation = 0; permutation < 6; ++permutation) {
            map.mappings[layout] = permutation;
            assert(controls_valid(&map));
            unsigned seen = 0, order = 0;
            for (unsigned i = 0; i < 3; ++i) {
                uint8_t mask = gestures[layout][i];
                Switches press = {.held = mask, .pressed = mask};
                Switches release = {.released = mask};
                uint8_t down = controls_read(&map, press, 10, true, false);
                uint8_t up = controls_read(&map, release, 20, true, false);
                assert((down != 0) != (up != 0));
                assert(!strcmp(controls_action(&map, i), label(down | up)));
                seen |= down | up;
                order = order * 3 + ((down | up) == LEFT ? 0 : (down | up) == CENTER ? 1 : 2);
                Controls next = map;
                controls_cycle(&next, i);
                assert(controls_valid(&next));
                assert(strcmp(controls_action(&next, i), controls_action(&map, i)));
            }
            assert(seen == (LEFT | CENTER | RIGHT));
            assert(!(combinations & (1ULL << order)));
            combinations |= 1ULL << order;
        }
        map.mappings[layout] = 6;
        assert(!controls_valid(&map));
    }

    Controls map = {.layout = 1};
    Switches press = {.pressed = POWER, .held = POWER};
    Switches held = {.held = POWER};
    Switches release = {.released = POWER};
    assert(controls_read(&map, press, 1, true, true) == CONTROL_WAKE);
    assert(!controls_read(&map, held, 2000000, true, false));
    assert(!controls_read(&map, release, 2100000, true, false));
    assert(!controls_read(&map, press, 3000000, true, false));
    assert(!controls_read(&map, held, 4499999, true, false));
    assert(controls_read(&map, held, 4500000, true, false) == CONTROL_SETTINGS);
    assert(!controls_read(&map, release, 4600000, false, false));
    puts("Checked 24 button mappings, wake and Settings hold");
}
