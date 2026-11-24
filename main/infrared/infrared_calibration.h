#ifndef STICKWALKER_INFRARED_CALIBRATION_H
#define STICKWALKER_INFRARED_CALIBRATION_H

#include <stdbool.h>
#include <stdint.h>

#include "infrared_timing.h"

typedef struct {
    uint32_t floating_blocks;
    unsigned settled_batches;
    unsigned dark_streak;
    unsigned dark_longest;
    unsigned bright_streak;
    unsigned bright_longest;
    unsigned deadzone_streak;
    bool ready;
} InfraredCalibration;

static inline __attribute__((always_inline)) void
infrared_calibration_observe(InfraredCalibration *calibration, uint32_t longest,
                             bool first_pulled_deadzone)
{
    if (calibration->ready) return;
    if (longest > INFRARED_DARK_TARGET_CYCLES && calibration->floating_blocks) {
        uint32_t excess = longest - INFRARED_DARK_TARGET_CYCLES;
        uint32_t blocks = (excess + INFRARED_POLL_BLOCK_CYCLES - 1u) /
                          INFRARED_POLL_BLOCK_CYCLES;
        calibration->floating_blocks = blocks < calibration->floating_blocks
            ? calibration->floating_blocks - blocks : 0;
        calibration->settled_batches = 0;
    } else if (first_pulled_deadzone) {
        /* Quiet crossings landed inside the APB pull-down switch blind gap
         * (gap >= 20 cycles). Prefer stepping floating_blocks up by 2 to cross
         * cleanly in floating mode; if that would exceed the dark target, step
         * down by 2 to cross cleanly in pulled mode with 3-cycle resolution. */
        if (longest + 2u * INFRARED_POLL_BLOCK_CYCLES <= INFRARED_DARK_TARGET_CYCLES &&
            calibration->floating_blocks < INFRARED_MAX_FLOAT_BLOCKS) {
            uint32_t next = calibration->floating_blocks + 2u;
            if (next > INFRARED_MAX_FLOAT_BLOCKS) next = INFRARED_MAX_FLOAT_BLOCKS;
            calibration->floating_blocks = next;
            calibration->settled_batches = 0;
        } else if (calibration->floating_blocks >= 2u) {
            calibration->floating_blocks -= 2u;
            calibration->settled_batches = 0;
        } else {
            calibration->ready = ++calibration->settled_batches >= 2u;
        }
    } else {
        /* A peer pulse may shorten the first batch. Keep observing through a
         * second batch before handing the sampler to its uninterrupted loop. */
        calibration->ready = ++calibration->settled_batches >= 2u;
    }
}

typedef enum {
    INFRARED_ADAPT_NONE = 0,
    INFRARED_ADAPT_NOW = 1,
    INFRARED_ADAPT_DEFER = 2,
} InfraredAdaptAction;

/* Continuously adapt floating_blocks during idle listening (e.g., when a user
 * presses Connect under a bright lamp and then aims at a dark DS cartridge, or
 * lifts the Stick from a dark palm into a lit room). Wide hysteresis (620..960
 * cycles) prevents chatter, and active packet reception suppresses upward steps. */
static inline __attribute__((always_inline)) InfraredAdaptAction
infrared_calibration_adapt(InfraredCalibration *calibration, uint32_t duration,
                           uint32_t floating_cycles, bool timed_out, bool idle)
{
    if (!calibration->ready) {
        return INFRARED_ADAPT_NONE;
    }
    if (timed_out || (idle && duration > INFRARED_DARK_TARGET_CYCLES + 160u)) {
        calibration->bright_streak = 0;
        calibration->bright_longest = 0;
        calibration->deadzone_streak = 0;
        if (duration > calibration->dark_longest) {
            calibration->dark_longest = duration;
        }
        unsigned needed = timed_out ? 4u : 8u;
        if (++calibration->dark_streak >= needed && calibration->floating_blocks > 0) {
            uint32_t excess = calibration->dark_longest > INFRARED_DARK_TARGET_CYCLES
                ? calibration->dark_longest - INFRARED_DARK_TARGET_CYCLES
                : INFRARED_POLL_BLOCK_CYCLES;
            uint32_t step = (excess + INFRARED_POLL_BLOCK_CYCLES - 1u) /
                            INFRARED_POLL_BLOCK_CYCLES;
            if (!step) step = 1u;
            calibration->floating_blocks = step < calibration->floating_blocks
                ? calibration->floating_blocks - step : 0;
            calibration->dark_streak = 0;
            calibration->dark_longest = 0;
            return INFRARED_ADAPT_NOW;
        }
        return INFRARED_ADAPT_NONE;
    }
    calibration->dark_streak = 0;
    calibration->dark_longest = 0;
    bool in_deadzone = floating_cycles > 0 && duration <= floating_cycles + 10u;
    if (idle && in_deadzone) {
        if (++calibration->deadzone_streak >= 64u) {
            uint32_t next = calibration->floating_blocks;
            if (duration + 2u * INFRARED_POLL_BLOCK_CYCLES <= INFRARED_DARK_TARGET_CYCLES &&
                calibration->floating_blocks < INFRARED_MAX_FLOAT_BLOCKS) {
                next = calibration->floating_blocks + 2u;
                if (next > INFRARED_MAX_FLOAT_BLOCKS) next = INFRARED_MAX_FLOAT_BLOCKS;
            } else if (calibration->floating_blocks >= 2u) {
                next = calibration->floating_blocks - 2u;
            }
            calibration->deadzone_streak = 0;
            calibration->bright_streak = 0;
            calibration->bright_longest = 0;
            if (next != calibration->floating_blocks) {
                calibration->floating_blocks = next;
                return INFRARED_ADAPT_DEFER;
            }
        }
    } else {
        calibration->deadzone_streak = 0;
    }
    if (idle && calibration->floating_blocks < INFRARED_INITIAL_FLOAT_BLOCKS &&
        duration < INFRARED_DARK_TARGET_CYCLES - 180u) {
        if (duration > calibration->bright_longest) {
            calibration->bright_longest = duration;
        }
        if (++calibration->bright_streak >= 32u) {
            uint32_t room = INFRARED_DARK_TARGET_CYCLES - 40u > calibration->bright_longest
                ? INFRARED_DARK_TARGET_CYCLES - 40u - calibration->bright_longest : 0;
            uint32_t step = room / (INFRARED_POLL_BLOCK_CYCLES + 12u);
            if (!step) step = 1u;
            uint32_t next = calibration->floating_blocks + step;
            if (next > INFRARED_INITIAL_FLOAT_BLOCKS) {
                next = INFRARED_INITIAL_FLOAT_BLOCKS;
            }
            calibration->bright_streak = 0;
            calibration->bright_longest = 0;
            if (next != calibration->floating_blocks) {
                calibration->floating_blocks = next;
                return INFRARED_ADAPT_NOW;
            }
        }
    } else {
        calibration->bright_streak = 0;
        calibration->bright_longest = 0;
    }
    return INFRARED_ADAPT_NONE;
}

#endif
