#pragma once
#include <stdbool.h>
#include <stdint.h>

// Own GPIO5 only for the foreground exchange. Called on PRO_CPU at 240 MHz.
bool receiver_open(void);
void receiver_close(void);
void receiver_prepare(void);
int receiver_read(uint8_t *wire, unsigned timeout_us);
