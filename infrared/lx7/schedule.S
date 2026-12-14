// Export the entry points of the production loops as offsets into IRAM.
.section .iram1,"ax"
0:
    .long ir_measure - 0b, ir_measure2 - 0b, ir_measure3 - 0b
    .long ir_measure5 - 0b, ir_float - 0b
.include "../main/infrared/measure.S"
