#pragma once
#include <stdbool.h>
#include <stdint.h>

// G5 input and G46 output on an independently clocked optical bench.
// The guest controls the pull and the driver. The bench supplies one digital
// input and consumes actual high and low intervals, in 240 MHz ticks.
typedef struct Port Port;
Port *port_new(double pf, double pull, double falling, double rising, double current, unsigned mode,
               double cm, double strength);
void port_free(Port *p);
bool port_step(Port *p, uint64_t ticks, unsigned pin);
void port_send(Port *p, uint64_t ticks, const uint32_t *words, unsigned count);
unsigned port_result(Port *p);
unsigned port_sent(Port *p);
unsigned port_received(Port *p);
