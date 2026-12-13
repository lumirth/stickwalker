#pragma once
#include "radio.h"
#include "diode.h"

// The foreground owns both the recorder and the USB service. The last
// completed attempt stays available in RAM until the next one or reboot.
typedef enum {
    IR_READY,
    IR_CLOCK,
    IR_SUPPLY,
    IR_TRANSMITTER,
    IR_INPUT,
    IR_AIM,
    IR_QUEUE,
    IR_WAIT,
    IR_STORAGE,
    IR_CLAMPED,
} IrFault;

void ir_report_diode(uint64_t now, DiodeReading reading);
void ir_report_begin(uint64_t now, unsigned mv, bool external);
void ir_report_fault(IrFault fault);
void ir_report_probe(Exposure gate, const uint16_t words[IR_CAL]);
void ir_report_aim(const Receiver *rx);
void ir_report_resume_discovery(void);
void ir_report_send(uint64_t start, uint64_t stop, const uint8_t *wire, unsigned count,
                    unsigned pulses, IrFault fault, IrCheck check);
void ir_report_listen(uint64_t start, uint64_t stop, const uint8_t *wire, int count,
                      const Receiver *rx, unsigned after, unsigned first, unsigned end,
                      const uint16_t ring[IR_RING]);
void ir_report_end(uint64_t now, uint8_t result, PwIrOutcome outcome, unsigned heap, unsigned stack);

unsigned ir_report_status(uint8_t *out);
unsigned ir_report_read(uint64_t start, uint32_t offset, uint8_t *out, unsigned limit);
