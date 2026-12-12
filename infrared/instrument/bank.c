#include "bank.h"
#include <assert.h>

typedef struct {
    ReferenceNode *node;
    Board board;
    const Light *input;
    double hz;
} Bank;

static void step(const Bank *p, Load l, int t) {
    double end = t / p->hz;
    if (p->board.physics.step)
        evolve(p->node, p->board, p->input, l, end);
    else
        linear(p->node, p->board, p->input, l, end);
}
int observe_bank(ReferenceNode *node, Board b, const Light *input, Setting s, double hz,
                 double voltage[9]) {
    const Bank *p = &(Bank){node, b, input, hz};
    double bias = p->board.background;
    Load floating = {bias, 0, 0, 0}, down = {bias, 0, 1000. / p->board.pull_kohm, 0};
    p->node->time = 0;
    p->node->span = 0;
    p->node->below_zero = false;
    if (s.early) {
        step(p, floating, 12);
        step(p, down, 12 + s.early);
    }
    if (s.pull)
        step(p, floating, s.pull);
    Load sense = s.pull ? down : floating;
    if (s.up) {
        step(p, floating, s.up);
        sense = (Load){bias, b.diode.supply, 1000. / b.pull_up_kohm, 0};
    }
    int code = 0;
    for (int i = 0; i < 9; i++) {
        step(p, sense, s.read + i + (i - 4) * s.extra);
        voltage[i] = p->node->volts;
        if (p->node->high) {
            assert(code == i && "Retain raw bits if the node rises again");
            code++;
        }
    }
    step(p, sense, s.period - 39);
    step(p, floating, s.period - 30);
    step(p, drive_high(bias, b.diode.supply, p->board.drive_conductance), s.period);

    return code;
}
