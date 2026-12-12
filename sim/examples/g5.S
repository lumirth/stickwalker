// Standalone IRAM sampler. ESP-IDF v5.5.1 S3 gpio_reg.h and io_mux_reg.h.
// a0 = GPIO5 mask, a1 = destination SRAM, a2 = GPIO base, a3 = IO_MUX_GPIO5,
// a4 and a5 select the two input bias settings. Output matrix set by fixture.
// No scheduling from the signal. Either raw words or exact G5 bits.
.text
// Emit one loop per cadence. The header identifies the movable NOP
// block, the pull instruction pair, and the end of the loop body.
// The host redistributes the NOPs. The assembled jump never moves.
.set space, slots
.rept variants
    .long 6f-0f, 2f-0f, 3f-0f, 4f-0f, 7f-0f, 5f-0f
0:
    s32i a4, a3, 0
    s32i a0, a2, 0x08
    s32i a0, a2, 0x24
    memw
    .rept 18
    nop.n
    .endr
1:
    .if packed
    rsr.ccount a14
    sub a13, a14, a15
    .else
    rsr.ccount a15
    s32i a15, a1, 40
    .endif
    s32i a0, a2, 0x28
    memw
    // Under the nine-cycle MMIO scenario the dedicated loop costs
    // 132 cycles plus padding. Vary only the floating interval.
    .if early
    // First discharge begins 12 cycles after release at IO=9.
    nop.n
    nop.n
    s32i a5, a3, 0
    memw
    .rept early-10
    nop.n
    .endr
7:
    s32i a4, a3, 0
    memw
    .endif
    .if packed
    // Finish the previous record while the current gate floats.
    // a11 holds samples 9..2. a15 is the previous end timestamp.
    extui a7, a7, 5, 1
    extui a6, a6, 5, 1
    addx2 a8, a11, a7
    addx2 a8, a8, a6
    l32i a9, a1, 0
    l32i a10, a1, 4
    sub a10, a15, a10
    // Bits 10..20 = gap, 21..31 = span. Zero span signals overflow.
    or a11, a9, a10
    srli a11, a11, 11
    slli a9, a9, 10
    slli a10, a10, 21
    or a9, a9, a10
    or a9, a9, a8
    movnez a9, a8, a11
    s32i a9, a1, 0
    addi a1, a1, 4
    // Two scratch words beyond the published records. Word zero is
    // pipeline fill. The simulator initializes scratch and a15 to zero.
    s32i a13, a1, 0
    s32i a14, a1, 4
    .endif
2:
    .rept space
    nop.n
    .endr
3:
    s32i a5, a3, 0
    memw
4:
    .irp reg,6,7,8,9,10,11,12,13,14,15
    .if dedicated
    ee.get_gpio_in a\reg
    .else
    l32i a\reg, a2, 0x3c
    .endif
    .endr
7:
    s32i a4, a3, 0
    s32i a0, a2, 0x24
    memw
    .if packed
    // Keep the timestamp in the same instruction slot as the raw loop.
    // Monitoring variant keeps G46 from the final read in bit nine.
    extui a15, a15, last_input, 1
    .irp reg,14,13,12,11
    extui a\reg, a\reg, 5, 1
    addx2 a15, a15, a\reg
    .endr
    mov.n a11, a15
    rsr.ccount a15
    .irp reg,10,9,8
    extui a\reg, a\reg, 5, 1
    addx2 a11, a11, a\reg
    .endr
    .else
    .irp reg,6,7,8,9,10,11,12,13,14,15
    s32i a\reg, a1, (\reg-6)*4
    .endr
    rsr.ccount a15
    s32i a15, a1, 44
    addi a1, a1, 48
    .rept 4
    nop.n
    .endr
    .endif
5:
    j 1b
6:
    .set space, space+3
.endr
