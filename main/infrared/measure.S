// PRO_CPU, register window ABI. See struct Gates in receive.c. The pad
// remains on one time base from the first quiet question until silence.
// a2 settings, a3 index, a4 GPIO, a5 G5, a6 four counts, a7 deadline.
// A record is the number of highs and 12 bits of CCOUNT (240 MHz).
.section .iram1,"ax"
.align 4
.macro bank name,padding,free=0
.align 4
.global \name
.type \name,@function
\name:
    entry a1, 32
    movi a3, -1
    l32i a4, a2, 0                 // GPIO
    movi a5, 32
    movi a6, 0
    l32i a7, a2, 32                // time for first light
    .if \free
    // Keep both pulls disconnected across recharges. An early crossing
    // in bright light leaves little room for redundant bus transactions.
    l32i a10, a2, 4
    l32i a11, a2, 8
    .endif
    movi a8, 0                     // dummy predecessor in last ring slot
    .if \free
    s32i a11, a10, 0
    memw
    .endif
    s32i a5, a4, 0x08              // drive high when enabled
    rsr.ccount a10
    s32i a10, a2, 48
    mov.n a9, a10
    s32i a5, a4, 0x24
    j .Lcharge\@

.align 4
    .if \free
    // The assembler aligns the first instruction in a hardware
    // loop. Leave those two bytes before the jump target.
    nop.n
    .endif
    // Pay the return jump and the delay load before the final
    // switch. In a bright scene the remaining fall can be very short.
.Ldelay\@:
    .if \free
    // The new delay is still in a13 from tracking.
    loop a13, 3f
    .else
    l32i a12, a2, 24
    l32i a13, a2, 16
    loop a12, 2f
    nop.n
2:
    l32i a12, a2, 28
    s32i a13, a10, 0               // final slope
    memw
    loop a12, 3f
    .endif
    nop.n
3:
    .irp reg,8,9,10,11,12,13,14,15
    ee.get_gpio_in a\reg
    .if \reg != 15
    .rept \padding
    nop.n
    .endr
    .endif
    .endr
    s32i a5, a4, 0x24              // start recharge
    .irp reg,8,9,10,11,12,13,14,15
    extui a\reg, a\reg, 0, 1
    .endr
    add.n a8, a8, a9
    add.n a10, a10, a11
    add.n a12, a12, a13
    add.n a14, a14, a15
    add.n a8, a8, a10
    add.n a12, a12, a14
    add.n a8, a8, a12
    rsr.ccount a9
.Lcharge\@:
    l32i a10, a4, 0x20             // read back output enable
    // Release at one phase of the 80 MHz bus, even if a register
    // transfer doesn't stall issue to a common edge. Absorb variation
    // while still charging. Time is relative to a rolling epoch.
    l32i a10, a2, 80
    l32i a11, a2, 84
    rsr.ccount a12
    sub a12, a12, a10
    mull a13, a12, a11             // high two bits of LOW word
    .if !\free
    l32i a10, a2, 4                // IO_MUX_GPIO5
    .endif
    extui a13, a13, 30, 2          // 0,2,1 at one cycle/NOP, 0,1,2 at two
    .if !\free
    l32i a11, a2, 8                // initial load
    .endif
    addi.n a13, a13, 1             // hardware loop needs a nonzero count
    loop a13, 4f
    nop.n
4:
    .if \free
    s32i a5, a4, 0x28              // release straight into integration
    .else
    s32i a11, a10, 0
    memw
    l32i a12, a2, 20
    l32i a13, a2, 12
    s32i a5, a4, 0x28              // release G5
    memw
    loop a12, 1f
    nop.n
1:
    s32i a13, a10, 0               // integrate
    .endif
    memw

    // Finish the preceding record while light accumulates. A fixed path
    // even on a hit, across wrap, and in calibration. First sample at 0.
    // Keep an independent instruction between each SRAM load and use.
    l32i a11, a2, 48
    slli a12, a8, 12
    sub a9, a9, a11
    extui a11, a9, 0, 12
    or a11, a11, a12
    l32i a12, a2, 44
    extui a13, a3, 0, 14
    addx2 a12, a13, a12
    s16i a11, a12, 0

    // A pulse falls and recovers. Slewing back from a saturated count
    // after our own transmission produces a fall alone. Look three gates
    // to either side. The ring retains the beginning of the pulse.
    extui a11, a6, 20, 4           // q[i-6]
    minu a11, a11, a8              // min(q[i-6], q[i])
    extui a13, a6, 8, 4            // q[i-3]
    l32i a12, a2, 40               // contrast less one, 8 inhibits
    slli a6, a6, 4
    or a6, a6, a8
    add.n a12, a12, a13
    l32i a13, a2, 36               // quiet interval
    sub a12, a12, a11
    l32i a14, a2, 52               // first hit index
    add.n a13, a13, a9
    movltz a7, a13, a12
    movgez a11, a14, a12
    movltz a11, a3, a12
    minu a14, a14, a11
    s32i a14, a2, 52
    sub a15, a3, a14

    // Follow changes in the background on either slope. One flash
    // reduces the count for fewer than four nominal banks. It can
    // never increase it. Calibration locks both limits to the same value.
    l32i a11, a2, 72               // mask 0xcccc (four counts < 4)
    l32i a14, a2, 76               // +1 falling, -1 rising
    l32i a12, a2, 28
    and a11, a11, a6
    sub a13, a12, a14
    movnez a13, a12, a11
    add.n a14, a12, a14
    addi a11, a8, -7
    movgez a13, a14, a11
    l32i a14, a2, 64
    addi a11, a3, -3
    movltz a13, a12, a11
    l32i a11, a2, 68
    maxu a13, a13, a14
    minu a13, a13, a11
    l32i a11, a2, 56               // post-trigger storage limit
    s32i a13, a2, 28
    beq a15, a11, .Ldone\@
    bgeu a9, a7, .Ldone\@
    l32i a11, a2, 60               // exact gate count in calibration
    addi.n a3, a3, 1
    beq a3, a11, .Lexit\@
    j .Ldelay\@
.Ldone\@:
    addi.n a3, a3, 1
.Lexit\@:
    mov.n a2, a3
    retw.n
.size \name, .-\name
.endm

bank ir_measure,0
bank ir_measure2,1
bank ir_measure3,2
bank ir_measure5,4
bank ir_float,0,1
