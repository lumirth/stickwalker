// Standalone IRAM sampler. ESP-IDF v5.5.1 S3 gpio_reg.h and io_mux_reg.h.
// a0 = GPIO5 mask, a1 = destination SRAM, a2 = GPIO base, a3 = IO_MUX_GPIO5,
// a4 = input, a5 = input with WPD. Output matrix set by fixture.
// No scheduling from the signal. Store all ten GPIO_IN words for each gate.
.text
// Same-sized images for delay=0..63. Move NOPs across the pull write.
// The fixture loads exactly one image into IRAM for an entire run.
.set delay, 0
.rept 64
    s32i a4, a3, 0
    s32i a0, a2, 0x08
    s32i a0, a2, 0x24
    memw
    .rept 18
    nop.n
    .endr
1:
    rsr.ccount a15
    s32i a15, a1, 40
    s32i a0, a2, 0x28
    memw
    // Under the nine-cycle MMIO scenario the dedicated loop costs
    // 132 cycles plus padding. Vary only the floating interval.
    .rept 63-delay+padding
    nop.n
    .endr
    s32i a5, a3, 0
    memw
    .rept delay
    nop.n
    .endr
    .irp reg,6,7,8,9,10,11,12,13,14,15
    .if dedicated
    ee.get_gpio_in a\reg
    .else
    l32i a\reg, a2, 0x3c
    .endif
    .endr
    s32i a4, a3, 0
    s32i a0, a2, 0x24
    memw
    .irp reg,6,7,8,9,10,11,12,13,14,15
    s32i a\reg, a1, (\reg-6)*4
    .endr
    rsr.ccount a15
    s32i a15, a1, 44
    addi a1, a1, 48
    .rept 4
    nop.n
    .endr
    j 1b
    .set delay, delay+1
.endr
