#include "node.h"
#include <assert.h>
#include <math.h>

// Approximate BPV10NF differential capacitance, Vishay 81503 rev 2.3,
// zero-bias typical and visual picks from Fig. 5. Interpolate C, integrate Q.
static const double v[] = {0, .1, .2, .5, 1, 2, 3.3, 5, 10};
static const double pf[] = {11, 10.4, 9.5, 7.9, 6.5, 5.2, 4.45, 3.9, 3.1};
_Static_assert(sizeof(pf) == sizeof(v), "Provide a capacitance for each bias point");

static double cap(Circuit c, unsigned i) {
    return c.fixed_pf + c.junction_scale * pf[i];
}

double charge(Circuit c, double volts) {
    assert(c.fixed_pf > 0 && c.junction_scale >= 0 && c.supply > 0 && c.supply <= 10);
    assert(volts >= 0 && volts <= c.supply);
    double q = 0;
    for (unsigned i = 1; v[i - 1] < volts; i++) {
        double dv = fmin(volts, v[i]) - v[i - 1];
        double slope = (cap(c, i) - cap(c, i - 1)) / (v[i] - v[i - 1]);
        q += dv * (cap(c, i - 1) + .5 * slope * dv);
    }
    return q;
}

static double invert(Circuit c, double q, double full) {
    if (q <= 0)
        return 0;
    if (q >= full)
        return c.supply;
    for (unsigned i = 1; i < sizeof(v) / sizeof(*v); i++) {
        double a = cap(c, i - 1), b = cap(c, i);
        double dv = v[i] - v[i - 1];
        double area = .5 * (a + b) * dv;
        if (q <= area) {
            // Positive root of q = a*x + (b-a)*x²/(2*dv), stable near zero.
            return v[i - 1] + 2 * q / (a + sqrt(a * a + 2 * (b - a) * q / dv));
        }
        q -= area;
    }
    return c.supply;
}

double voltage(Circuit c, Node node) {
    return invert(c, node.charge, charge(c, c.supply));
}

// Instantaneous connection and removal of a sampling capacitor.
void share(Circuit c, Node *node, double sample_pf, double initial_volts) {
    assert(sample_pf >= 0 && initial_volts >= 0 && initial_volts <= c.supply);
    double total = node->charge + sample_pf * initial_volts;
    Circuit connected = c;
    connected.fixed_pf += sample_pf;
    node->charge = charge(c, voltage(connected, (Node){.charge = total}));
}

static void store(Node *node, double q, double full) {
    node->clipped |= q < 0 || q > full;
    node->charge = fmin(full, fmax(0, q));
}

static double supply(Circuit c, Load l, double v) {
    double total = l.conductance * (l.bias - v);
    if (!l.limit_ua)
        return total;
    // The Thevenin equivalent contains both passive and active paths.
    double driver = (c.supply - v) * l.limit_ua / DRIVER_KNEE;
    return total - fmax(0, driver - l.limit_ua);
}

// One linear segment of net discharge current. Split sign changes so a node
// that hits a rail can start moving again within the same segment.
static void integrate(Circuit c, Node *node, Load load, double dt, double a, double b) {
    if (dt <= 0)
        return;
    double g = load.conductance;
    if (isinf(g)) {
        node->charge = charge(c, load.bias);
        return;
    }
    double full = charge(c, c.supply);
    if (!g) {
        if (a * b < 0) {
            double first = dt * a / (a - b);
            store(node, node->charge - .5 * first * a, full);
            dt -= first;
            a = 0;
        }
        store(node, node->charge - .5 * dt * (a + b), full);
        return;
    }
    // RK4 in charge. Bound each step by 1/8 of the shortest possible RC.
    double steps = ceil(dt * 8 * g / c.fixed_pf);
    assert(steps >= 1 && steps < 0x1p53 && "Split the load interval or use an ideal clamp");
    double h = dt / steps;
    for (double i = 0; i < steps; i++) {
        double q = node->charge;
        double start = a + (b - a) * i / steps;
        double mid = start + .5 * (b - a) / steps;
        double end = start + (b - a) / steps;
        double k1 = supply(c, load, invert(c, q, full)) - start;
        double k2 = supply(c, load, invert(c, q + .5 * h * k1, full)) - mid;
        double k3 = supply(c, load, invert(c, q + .5 * h * k2, full)) - mid;
        double k4 = supply(c, load, invert(c, q + h * k3, full)) - end;
        store(node, q + h * (k1 + 2 * k2 + 2 * k3 + k4) / 6, full);
        if (a == b && node->charge == q)
            break; // Fixed point under constant illumination
    }
}

static double current(Span s, double at, Circuit c, Load load) {
    double f = (at - s.start) / (s.end - s.start);
    return load.background + c.sensitivity * (s.from + (s.to - s.from) * f);
}

void advance(Circuit c, Node *node, const Light *light, Load load, double until) {
    assert(until >= node->time && c.sensitivity >= 0 && load.conductance >= 0);
    assert(load.bias >= 0 && load.bias <= c.supply);
    while (node->time < until && node->next < light->count) {
        Span s = light->spans[node->next];
        if (s.start >= until)
            break;
        if (node->time < s.start) {
            integrate(c, node, load, s.start - node->time, load.background, load.background);
            node->time = s.start;
        }
        if (node->time < s.end) {
            double end = fmin(s.end, until);
            integrate(c, node, load, end - node->time, current(s, node->time, c, load),
                      current(s, end, c, load));
            node->time = end;
        }
        if (node->time >= s.end)
            node->next++;
    }
    integrate(c, node, load, until - node->time, load.background, load.background);
    node->time = until;
}
