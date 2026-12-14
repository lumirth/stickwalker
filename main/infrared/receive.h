#pragma once
#include "report.h"

// Own GPIO5 only for the foreground exchange. Called on PRO_CPU at 240 MHz.
IrFault receiver_open(void);
void receiver_close(void);
IrCheck receiver_prepare(IrDuty duty);
int receiver_read(uint8_t *wire, unsigned timeout_us);
