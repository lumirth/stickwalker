#ifndef STICKWALKER_INFRARED_TIMING_H
#define STICKWALKER_INFRARED_TIMING_H

#define INFRARED_CPU_HZ 240000000
#define INFRARED_CAPTURE_BATCH 8
#define INFRARED_CAPTURE_RING_BITS 13
#define INFRARED_CAPTURE_RING_CAPACITY (1 << INFRARED_CAPTURE_RING_BITS)
#define INFRARED_BIT_CYCLES 2083
#define INFRARED_MIN_PULSE_CYCLES 338
#define INFRARED_MAX_PULSE_CYCLES 768
#define INFRARED_PULSE_JITTER_CYCLES 64
#define INFRARED_MIN_SAMPLE_CYCLES 224
/* The sampler merges trips into one reading while a next trip, as long as the
 * last, ends within this many cycles of the reading's first release (0: one
 * trip per reading). From the merge decision to the release: */
#ifndef INFRARED_MERGE_WINDOW_CYCLES
#define INFRARED_MERGE_WINDOW_CYCLES 320
#endif
#define INFRARED_MERGE_LEAD_CYCLES 16
#define INFRARED_MAX_OBSERVATION_CYCLES 1840
// 432 cycles integrates a minimum-width flash; calibration reduces this
// window when the physical dark crossing exceeds the 800-cycle target, or
// steps it up (up to 20 blocks = 720 cycles) to escape the pull-down switch gap.
#define INFRARED_INITIAL_FLOAT_BLOCKS 12
#define INFRARED_MAX_FLOAT_BLOCKS 20
#define INFRARED_MEASUREMENT_BLOCKS 48
#define INFRARED_POLL_BLOCK_CYCLES 36
#define INFRARED_POLL_PAIR_CYCLES 2
#define INFRARED_DARK_TARGET_CYCLES 800
#define INFRARED_RECHARGE_CYCLES 24

#define INFRARED_RELEASE_LEAD_CYCLES 2
#define INFRARED_INPUT_JITTER_CYCLES 2

#endif
