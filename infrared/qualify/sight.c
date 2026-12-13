#include "sight.h"
#include <math.h>
#include <stdio.h>

// Random access to the same draw even when the run is subdivided. Mix
// the high dimensions separately. A radical inverse with a large prime
// can otherwise turn all the knobs together for a hundred trials.
double draw_unit(unsigned id, unsigned column) {
    uint32_t x = id + 0x9e3779b9u * column;
    x ^= x >> 16;
    x *= 0x85ebca6bu;
    x ^= x >> 13;
    x *= 0xc2b2ae35u;
    x ^= x >> 16;
    return x / 4294967296.;
}

Trial draw_position(unsigned i, bool fringe) {
    Trial t = facing;
    // Cover the facing reference, half/double distance, a lens pitch of
    // offset and the main lobe. The surrounding run crosses the beam edge.
    t.mount = trimmed;
    t.cm = 2.5 + (fringe ? 17.5 : 7.5) * draw_unit(i, 59);
    t.lateral = (fringe ? 3. : 1.02) * (draw_unit(i, 61) - .5);
    t.height = .68 * (draw_unit(i, 67) - .5);
    t.yaw = (fringe ? 50 : 20) * (draw_unit(i, 71) - .5);
    t.roll = draw_unit(i, 73) < .5 ? 180 : 0;
    t.mount.window = (fringe ? .50 : .80) + (fringe ? .5 : .20) * draw_unit(i, 79);
    t.mount.tip[0] = .86 + .33 * draw_unit(i, 83);
    t.mount.tip[1] = .86 + .33 * draw_unit(i, 89);
    return t;
}

// Sweep the roll of the right-hand device and turn its pointing error
// around the full circle. Keep the angle between its axis and the
// nominal sight line. This costs the same angular error as the yaw trial.
void tilt(Trial *t, unsigned i) {
    const double degree = acos(-1.) / 180;
    double theta = t->yaw * degree;
    double around = 360 * degree * draw_unit(i, 227);
    t->pitch = asin(sin(theta) * sin(around)) / degree;
    t->yaw = atan2(sin(theta) * cos(around), cos(theta)) / degree;
    t->roll = 360 * draw_unit(i, 229);
}

typedef struct {
    unsigned both, original, replacement, neither, rx_low, tx_low, dimmer;
    double receive, transmit;
} Budget;

// Keep this comparison about the light arriving at each port. Use
// the same irradiance reference in both directions, before choosing
// any circuit, sampler or algorithm for the Stick.
static void compare(Budget *b, Trial t, unsigned side, unsigned mask, double incoming,
                    double outgoing, double replaced) {
    double ref = 9;
    double a = irradiance(optical_path(t, 1 - side, 0), replaced);
    double c = irradiance(optical_path(t, side, 0), 3.6);
    double rx = irradiance(optical_path(t, 1 - side, mask), incoming);
    double tx = irradiance(optical_path(t, side, mask), outgoing);
    bool paired = rx >= ref && tx >= ref;
    if (a >= ref && c >= ref) {
        b->both += paired;
        b->original += !paired;
        b->rx_low += rx < ref;
        b->tx_low += tx < ref;
        b->dimmer += rx < a;
        if (b->both + b->original == 1 || rx < b->receive)
            b->receive = rx;
        if (b->both + b->original == 1 || tx < b->transmit)
            b->transmit = tx;
    } else {
        b->replacement += paired;
        b->neither += !paired;
    }
}

static void sweep(unsigned first, unsigned count, bool tilted, bool seated) {
    const char *const mark[] = {[DIODES] = "diode", [GAP] = "gap", [CASES] = "case"};
    const char *const pair[] = {"mixed", "sticks", "weak"};
    Budget result[3][CASES + 1] = {0};
    for (unsigned i = first; i < first + count; i++) {
        Trial t = draw_position(i, false);
        unsigned side = draw_unit(i, 173) < .5;
        if (tilted)
            tilt(&t, i);
        if (seated)
            t.mount.tip[0] = t.mount.tip[1] = .86;
        for (unsigned m = DIODES; m <= CASES; m++) {
            t.mount.sight = m;
            compare(&result[0][m], t, side, 1u << side, 3.6, 8, 3.6);
            compare(&result[1][m], t, side, 3, 16, 16, 3.6);
            Trial weak = t;
            weak.cm = 5;
            compare(&result[2][m], weak, side, 1u << side, .9, 8, .9);
        }
    }
    for (unsigned p = 0; p < 3; p++)
        for (unsigned m = DIODES; m <= CASES; m++) {
            Budget s = result[p][m];
            printf("%s,%s,%s,%s,%u,%u,%u,%u,%u,%u,%u,%.3f,%.3f\n", tilted ? "tilt" : "yaw",
                   seated ? "seated" : "varied", pair[p], mark[m], s.both, s.original,
                   s.replacement, s.neither, s.rx_low, s.tx_low, s.dimmer, s.receive, s.transmit);
        }
}

void sights(unsigned first, unsigned count) {
    puts("rotation,tip,pair,sight,both,original_only,stick_only,neither,rx_below,tx_below,"
         "rx_dimmer,min_rx,min_tx");
    for (int k = 0; k < 2; k++) {
        sweep(first, count, k, false);
        sweep(first, count, k, true);
    }
}
