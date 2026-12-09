#include "infrared_timing.h"
#include "infrared_capture.h"

    .equ GPIO5_MUX_REGISTER, 0x60009018
    .equ GPIO_ENABLE_REG, 0x60004020
    .equ GPIO_OUTPUT_ENABLE_SET, 0x60004024
    .equ GPIO_OUTPUT_ENABLE_CLEAR, 0x60004028
    .equ GPIO_PULL_DOWN, 128

    .section .iram1,"ax"
    .literal_position
    .align 4
    .global infrared_capture_batch
    .type infrared_capture_batch,@function

infrared_capture_batch:
    entry a1, 48
    /* [a1]: the slot at a12 holds a reading still taking trips. */
    movi a4, 0
    s32i a4, a1, 0
    mov a12, a2
    mov a11, a3
    movi a13, INFRARED_CAPTURE_BATCH
    l32i a2, a11, CAPTURE_FLOATING_MUX_OFFSET
    l32i a15, a11, CAPTURE_PULLED_READS_OFFSET
    l32i a8, a11, CAPTURE_PREVIOUS_RELEASE_OFFSET
    /* GPIO5 is driven high between calls. Set the pull for the first measurement
     * (pull-down only in direct pulled mode) and read it back so it has landed. */
    l32i a14, a11, CAPTURE_FLOATING_READS_OFFSET
    movi a6, GPIO5_MUX_REGISTER
    addi a3, a2, GPIO_PULL_DOWN
    movnez a3, a2, a14
    s32i a3, a6, 0
    l32i a7, a6, 0
    memw

    /* a14 holds this measurement's floating-read count; a6 holds the mux address. */
.Lnext_measurement:
    addi a3, a2, GPIO_PULL_DOWN - 1
    addi a4, a14, -1
    addi a5, a15, -1
    beqz a8, .Lprepare_node
.Lminimum_period:
    rsr.ccount a6
    sub a6, a6, a8
    movi a7, INFRARED_MIN_SAMPLE_CYCLES
    bltu a6, a7, .Lminimum_period
    movi a6, GPIO5_MUX_REGISTER
.Lprepare_node:
    movi a9, GPIO_OUTPUT_ENABLE_CLEAR
    movi a10, 32
    rsr.ccount a7
    s32i a10, a9, 0
    memw
    rsr.ccount a8
    /* Path-timing marks for the lockstep (ir_verify LOCKSTEP_PATHS): code-free. */
infrared_sampler_released:
    beqz a14, .Lpulled_poll_aligned

    j .Lfloat_poll_aligned
    .p2align 4
.Lfloat_poll_aligned:
    ee.get_gpio_in a10
    bbci a10, 0, .Lfirst_floating_crossing
    rsr.ccount a7
    loop a4, .Lfloating_end
.Lfloating:
    bbci a10, 0, .Lfloating_crossing
    ee.get_gpio_in a10
.Lfloating_end:
    bbci a10, 0, .Lfloating_crossing_last
    j .Lfinal_float_read

.Lfirst_floating_crossing:
    rsr.ccount a9
    movi a14, 0
    sub a10, a9, a7
    addi a10, a10, -4
    j .Lminimum_gap

.Lfloating_crossing_last:
    rsr.ccount a9
    /* Post-loop trailing bbci sees LCOUNT==0 (same as final in-loop iter) but
     * runs 2 cycles later; advance a7 by 2 so a9 - a7 matches the 2-cyc step. */
    addi a7, a7, 2
    j .Lfloating_crossing_have_ccount
.Lfloating_crossing:
    rsr.ccount a9
.Lfloating_crossing_have_ccount:
    rsr.lcount a10
    sub a10, a14, a10
    sub a4, a9, a7
    bnei a10, 3, .Lfloating_gap_normal
    /* First in-loop read (READ #2) follows pre-loop READ #1 across loop setup
     * (bbci + rsr.ccount + loop + redundant bbci): exact span is a9 - a7 - 2. */
    addi a4, a4, 3
.Lfloating_gap_normal:
    slli a10, a10, 1
    sub a10, a4, a10
    addi a10, a10, 1
    movi a14, 0
    j .Lminimum_gap

.Lfinal_float_read:
    addi a3, a3, 1
    ee.get_gpio_in a10
    bbci a10, 0, .Ltransition_crossing
    rsr.ccount a7
    /* Read the pin as soon as the pull-down is on. A pulse often moves the
     * crossing to just around this switch, so every cycle without a read here
     * widens the crossing's uncertainty. a14 is stamped after a memw like the
     * release, so the floating time is exact whatever the write latency. */
    s32i a3, a6, 0
    memw
    ee.get_gpio_in a10
    rsr.ccount a9
    sub a14, a9, a8
    /* A first pulled-loop crossing measures its gap from this read. */
    mov a7, a9
    bbsi a10, 0, .Lpulled_poll_aligned
    /* Crossed between the last floating read (a7 - 2) and this one (a9 - 1). */
    sub a10, a9, a7
    addi a10, a10, 1
    j .Lminimum_gap
    .p2align 4
.Lpulled_poll_aligned:
    ee.get_gpio_in a10
    bbci a10, 0, .Lfirst_pulled_crossing
    rsr.ccount a4
    loop a5, .Lpulled_end
.Lpulled:
    bbci a10, 0, .Lpulled_crossing
    ee.get_gpio_in a10
.Lpulled_end:
    bbci a10, 0, .Lpulled_crossing_last
    nop.n
    nop.n
    rsr.ccount a9
    movi a10, 4
    slli a10, a10, 16
    j .Lrecharge_packed

.Lfirst_pulled_crossing:
    rsr.ccount a9
    /* a14 is the floating-read count in direct pulled mode (zero) and the
     * floating cycles after a floating phase (never zero). */
    beqz a14, .Lfirst_direct_crossing
    sub a10, a9, a7
    addi a10, a10, -2
    j .Lminimum_gap
.Lfirst_direct_crossing:
    /* Direct-pulled release timestamp is a8 (post-memw); bound gap to
     * duration - 4 = a9 - a8 - 4 so gap never exceeds duration. */
    sub a10, a9, a8
    addi a10, a10, -4
    j .Lminimum_gap

/* A two-instruction polling loop is a lower bound, not a fixed elapsed time.
 * Count completed iterations and retain any extra elapsed cycles in the
 * crossing interval instead of interpreting instruction stalls as darkness. */
.Lpulled_crossing_last:
    rsr.ccount a9
    /* Post-loop trailing bbci sees LCOUNT==0 (same as final in-loop iter) but
     * runs 2 cycles later; advance a4 by 2 so a9 - a4 matches the 2-cyc step. */
    addi a4, a4, 2
    j .Lpulled_crossing_have_ccount
.Lpulled_crossing:
    rsr.ccount a9
.Lpulled_crossing_have_ccount:
    rsr.lcount a10
    sub a10, a15, a10
    sub a4, a9, a4
    bnei a10, 3, .Lpulled_gap_normal
    /* First in-loop read (READ #2) follows pre-loop READ #1 across loop setup:
     * exact inter-read span is (a9 - 4) - (a4 - 2) = a9 - a4 - 2. */
    addi a4, a4, 3
.Lpulled_gap_normal:
    slli a10, a10, 1
    sub a10, a4, a10
    addi a10, a10, 1
.Lminimum_gap:
    movi a4, 2
    bge a10, a4, .Lbounded_gap
    mov a10, a4
.Lbounded_gap:
    movi a4, 255
    bge a4, a10, .Lrecharge
    movi a10, 4
    slli a10, a10, 16
    j .Lrecharge_packed

.Ltransition_crossing:
    rsr.ccount a9
    slli a4, a14, 1
    sub a10, a9, a7
    sub a10, a10, a4
    addi a10, a10, 1
    movi a14, 0
    j .Lminimum_gap

.Lrecharge:
    slli a10, a10, 24
    /* From the crossing to the next release the pad is blind: light that arrives
     * now is lost. So recharge at once, and set the next measurement's pull in the
     * same breath, then store the observation while the pad charges. The two
     * writes are posted in order. Wait for the pin to read high: that checks the
     * charge itself, and polling the pin costs a cycle where an APB read-back
     * costs 24. */
.Lrecharge_packed:
    l32i a7, a11, CAPTURE_FLOATING_READS_OFFSET
    movi a6, GPIO5_MUX_REGISTER
    addi a3, a2, GPIO_PULL_DOWN
    movnez a3, a2, a7
    s32i a3, a6, 0
    movi a4, GPIO_ENABLE_REG
    movi a5, 32
    s32i a5, a4, (GPIO_OUTPUT_ENABLE_SET - GPIO_ENABLE_REG)
    /* a3: this trip's duration, kept for the merge decision. */
    sub a3, a9, a8
    l32i a4, a1, 0
infrared_sampler_crossed:
    bnez a4, .Lmerge_into
.Lstore_plain:
    s32i a9, a12, 0
    extui a9, a3, 0, 16
    or a9, a9, a10
    s32i a9, a12, 4
/* Pack in-band floating_blocks (low 16) and floating_cycles (high 16) at offset 8. */
    l32i a9, a11, CAPTURE_FLOATING_BLOCKS_OFFSET
    extui a9, a9, 0, 16
    slli a5, a14, 16
    or a9, a9, a5
    s32i a9, a12, 8
.Lstored:
    /* While the pad recharges, decide whether the next trip merges into this
     * reading: when this one crossed floating and unflagged, in a floating
     * window, the batch has a slot after this one, the reading holds fewer
     * than eight trips, and a next trip as long as this one still ends inside
     * the merge window. The pad is then released at once: the minimum period
     * is for readings, not trips. Either way the period runs from the
     * reading's first release, its end less its span: the window already
     * bounds the reading rate, and a merged reading outlasts the period. */
    movi a4, 0
    bnez a14, .Ldecided
    movi a6, INFRARED_MERGE_WINDOW_CYCLES - INFRARED_MERGE_LEAD_CYCLES
    bltu a6, a3, .Ldecided
    l32i a5, a12, 4
    l32i a6, a12, 0
    extui a9, a5, 0, 16
    sub a8, a6, a9
    beqz a7, .Ldecided
    movi a6, 1
    bgeu a6, a13, .Ldecided
    extui a6, a5, 16, 3
    bnez a6, .Ldecided
    extui a6, a5, 19, 3
    movi a9, 7
    bgeu a6, a9, .Ldecided
    rsr.ccount a9
    add a9, a9, a3
    addi a9, a9, INFRARED_MERGE_LEAD_CYCLES
    sub a9, a9, a8
    movi a6, INFRARED_MERGE_WINDOW_CYCLES
    bltu a6, a9, .Ldecided
    movi a4, 1
.Ldecided:
infrared_sampler_decided:
    s32i a4, a1, 0
    mov a14, a7
    /* A pin already high says nothing of the recharge write: the pad never
     * fell (a timed-out reading), so fence. A pin that rises proves the write
     * landed, and the release write below then meets an empty queue. A stuck
     * pin ends the wait after 64 cycles, and fences too. */
    ee.get_gpio_in a10
    bbsi a10, 0, .Lcharge_fence
    movi a5, 32
    loop a5, .Lcharge_wait_end
    ee.get_gpio_in a10
    bbsi a10, 0, .Lcharged
.Lcharge_wait_end:
.Lcharge_fence:
    memw
.Lcharged:
    movi a6, GPIO5_MUX_REGISTER
    beqz a4, .Lno_merge
    addi a3, a2, GPIO_PULL_DOWN - 1
    addi a4, a14, -1
    addi a5, a15, -1
    j .Lprepare_node
.Lno_merge:
    addi a12, a12, 12
    addi a13, a13, -1
    bnez a13, .Lnext_measurement

    l32i a3, a11, CAPTURE_STREAM_OFFSET
    beqz a3, .Lreturn
    l32i a4, a3, STREAM_WRITE_COUNT_OFFSET
    l32i a5, a4, 0
    addi a5, a5, INFRARED_CAPTURE_BATCH
    memw
    s32i a5, a4, 0

    l32i a4, a3, STREAM_REQUESTED_MODE_OFFSET
    l32i a9, a4, 0
    bnei a9, INFRARED_CAPTURE_LISTEN_MODE, .Lreturn
    l32i a4, a3, STREAM_READ_COUNT_OFFSET
    l32i a9, a4, 0
    memw
    sub a9, a5, a9
    movi a4, INFRARED_CAPTURE_RING_CAPACITY - INFRARED_CAPTURE_BATCH
    bltu a4, a9, .Lreturn

    extui a4, a5, 0, INFRARED_CAPTURE_RING_BITS
    slli a9, a4, 1
    add a4, a4, a9
    slli a4, a4, 2
    l32i a12, a3, STREAM_OBSERVATIONS_OFFSET
    add a12, a12, a4
    movi a13, INFRARED_CAPTURE_BATCH
    j .Lnext_measurement

.Lreturn:
    s32i a8, a11, CAPTURE_PREVIOUS_RELEASE_OFFSET
    retw

/* A trip after the open reading's: merged when it too crossed floating and
 * unflagged. The reading then spans from its first release to this crossing,
 * counts one more trip, sums the poll gaps, and its floating time becomes the
 * time the pad was released. Otherwise the open reading closes and this trip
 * is stored in the next slot. */
.Lmerge_into:
    bnez a14, .Lmerge_break
    extui a4, a10, 16, 8
    bnez a4, .Lmerge_break
    l32i a4, a12, 0
    l32i a5, a12, 4
    extui a6, a5, 0, 16
    sub a4, a4, a6
    s32i a9, a12, 0
    sub a9, a9, a4
    extui a9, a9, 0, 16
    extui a6, a5, 16, 8
    l32i a4, a12, 8
    bnez a6, .Lmerge_released
    extui a4, a5, 0, 16
    j .Lmerge_released_have
.Lmerge_released:
    extui a4, a4, 16, 16
.Lmerge_released_have:
    add a4, a4, a3
    extui a14, a10, 24, 8
    extui a10, a5, 24, 8
    add a10, a10, a14
    movi a14, 255
    minu a10, a10, a14
    addi a6, a6, 8
    slli a6, a6, 16
    slli a10, a10, 24
    or a9, a9, a6
    or a9, a9, a10
    s32i a9, a12, 4
    l32i a9, a11, CAPTURE_FLOATING_BLOCKS_OFFSET
    extui a9, a9, 0, 16
    slli a4, a4, 16
    or a9, a9, a4
    s32i a9, a12, 8
    movi a14, 0
    j .Lstored
.Lmerge_break:
    movi a4, 0
    s32i a4, a1, 0
    addi a12, a12, 12
    addi a13, a13, -1
    j .Lstore_plain

    .size infrared_capture_batch, .-infrared_capture_batch
