#include "voltage.h"
#include <assert.h>

// Fixed electrical coordinates for comparisons. The same pin and diode
// follow a unit for the whole conversation. The scene supplies ambient.
Board specimen(int unit) {
    assert(unit >= 0 && unit <= 3);
    Board b = {.diode = {3.3, 2, 1, .055},
               .threshold = 1.65,
               .pull_kohm = 45,
               .pull_up_kohm = 45,
               .physics = {.step = .001, .figure5 = true, .forward = true, .extra_forward_pf = 40}};
    if (unit == 1) {
        b.diode.fixed_pf = 4;
        b.diode.sensitivity = .045;
        b.pull_kohm = 37;
        b.threshold = 1.403;
    } else if (unit == 2) {
        b.diode.fixed_pf = 5;
        b.pull_kohm = 52;
        b.threshold = 1.32;
        b.physics.nonlinear_pull = true;
        b.physics.tail_us = .035;
        b.physics.bias_gain = true;
    } else if (unit == 3) {
        b.diode.fixed_pf = 3;
        b.diode.sensitivity = .03;
        b.pull_kohm = 40;
        b.threshold = 1.8;
    }
    b.physics.hysteresis = .58 * 3.3 - b.threshold;
    return b;
}

Load pad_load(Board b, unsigned pin) {
    Load l = (pin & 4) ? drive_high(b.background, b.diode.supply, b.drive_conductance)
                       : (Load){.background = b.background};
    double upper = (pin & 2 ? 1000 / b.pull_up_kohm : 0) + l.conductance;
    double lower = pin & 1 ? 1000 / b.pull_kohm : 0;
    l.conductance = upper + lower;
    if (l.conductance) l.bias = b.diode.supply * (upper / l.conductance);
    return l;
}
