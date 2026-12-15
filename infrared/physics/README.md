# Computing a circuit only as far as the CPU can see

The [pin](../node.md) has a voltage, a latched logic level and a
photocurrent that takes time to follow incident light. A simulator must
produce the right bit at every read. It also has to leave the circuit
in the right state for the next question, even if that question changes.

The fast path in [program.c](program.c) is useful because the CPU
decides what to do *after* a group of eight reads. The firmware sets
all the loads and times for one group in advance. No answer can change
a later question in the group. A sampler that branches on its first
read would have to end its program there.

## Independent calculations

| Calculation | Representation | Where it helps |
| --- | --- | --- |
| [Charge](node.c) | Piecewise linear capacitance, exact floating dose, fourth-order Runge–Kutta under load | Independent check through pulls, charge sharing and drive saturation |
| [Voltage](voltage.c) | Small midpoint steps in volts for the reference, adaptive integration with analytic carrier response for whole exchanges | Diode curve, smooth alternative, nonlinear pulls, forward storage and hysteresis |
| [Linear](linear.c) | 5 pF junction plus wiring, linear conductance, analytic solution per ramp | Isolate sensitivity to the circuit model with `--lumped` |
| [Crossing time](../checks/optics/integrators.c) | Quadrature of $C(V)/I(V)$ over voltage | Predict a quiet or illuminated crossing without stepping through time |

The [pad](pad.c) owns the load, changing background and comparator.
The [optical bench](../bench/port.c) advances the peer to the time of
the next physical event. This separation lets the session keep its
history whether the CPU is simulated instruction by instruction or
supplies a whole program.

## When does a recharge erase history?

The light and the circuit have separate memories. Give the diode a
40 ns carrier lifetime and the pin a constant 10 pF. Apply the same
ramp of light to two charged pins. Start one with a residual optical
response equivalent to 2,000 µW/cm², the other with none. With
55 nA per µW/cm² the first has an extra 110 µA decaying exponentially.
After **120 ns** with a [132 Ω driver](../node.md#resetting-the-pin),
the first pin still sits about **0.75 mV** below the second.
The extra drop is the convolution of the carrier tail with the
electrical response. For driver resistance $R$, capacitance $C$,
initial excess current $I$ and carrier time constant $T$,

$$
\Delta V(t) = RI\frac{T}{T-RC}
              \left(e^{-t/T} - e^{-t/(RC)}\right).
$$

At $T=RC$ take the limit $RI(t/T)e^{-t/T}$. Here $RC=1.32$ ns.
It takes only a few nanoseconds to replace charge on the capacitor.
The optical response continues to draw current for much longer.

Meanwhile two pins that see the **same** current and start at different
voltages converge very quickly. Below the driver's knee, bound the
charge to replace by integrating the largest capacitance, including
forward storage. Divide by the minimum charging current left after the
pull, leakage and brightest light. If this is positive, both pins will
be above the knee by that time and stay there.

Above the knee the driver's conductance is $G$. A charge difference
$\Delta Q$ implies at least $\Delta Q/C_{\max}$ of voltage difference.
The higher voltage gets at least $G \Delta Q/C_{\max}$ less charging
current. The other conductances help. After $24 C_{\max}/G$, the ratio
of final to initial charge difference is at most $e^{-24}$, about
$4 \times 10^{-11}$.

[The session solver](voltage.c) advances the carrier state
analytically to the start of these last 24 time constants. Both pins
must also have crossed the rising threshold. Even this last slice has
a useful shortcut. Write $w(V)$ for the current available from all the
electrical branches and $I(t)$ for the photocurrent. The circuit obeys

$$
C(V) V' = w(V) - I(t),\qquad
T(V)w' = I(t)-w,\qquad T(V)=C(V)/(-dw/dV).
$$

The supplied current itself follows a low-pass response. Bound $T$ by
the capacitance and the differential conductances over the reachable
voltage interval. Use the midpoint of that range to convolve the light
ramp and carrier tail. How much error can this introduce? Start the
constant-$T$ solution at $I(0)$. Its slope is a weighted average of input
slopes and zero. Subtract the two equations. The error follows the same
stable filter, driven by the slope of the midpoint solution times the
error in $T$. So its magnitude, apart from the decaying initial term, is
at most half the range of $T$ times the largest current slope. Use the
shortcut when that costs at most 2 µV. Integrate steep transitions and
short resets directly.

### A read close to the edge

A second change of variable helps after release. An open pin accumulates
charge. Integrate a ramp and its exponential tail exactly, then invert
$Q(V)$ to obtain the voltage. Every straight segment of the capacitance
plot contributes a quadratic in voltage. For the smooth junction law
take $y=\sqrt{1+V/0.7}-1$. For $F$ fixed pF and junction scale $S$ the
charge in pC is $y[0.7F(y+2)+15.4S]$. With a pad shunt only the small
leakage term still needs numerical integration.

This matters even in steady light. One open interval began at about
1.97745 V and came within 3 µV of a 1.68726254 V falling trip. Stepping
directly in voltage across the changes of slope in figure 5 shifted
the result by 8.7 µV when an unrelated clock edge divided the interval.
The two partitions gave opposite digital answers. Integrating charge
preserves the area on either side of each knot. [The circuit checks](../checks/optics/circuit.c)
move a clock edge across a known discharge with the comparator 100 nV on
either side. They also compare a triangular pulse with the integral of
its carrier response, a driven ramp with the two-pole solution and whole
sequences of changing loads with a separate 20 ps calculation in volts.

## A reusable answer for every threshold

Consider the first write on return from a long transmission. The
floating loop disconnects the pulls. If both were already disconnected,
the CPU still spends time on that store but the circuit sees no
change. We can take all the reflected light up to the next drive
as one history. The reset calculation then decides how much of it
matters. A short drive can force us to compute the entire trajectory.
Even with a complete recharge, carriers from the last flash can reach
past release.

Take a repeated sequence of loads with constant background. After a
sufficient recharge it has one trajectory, even when the trip point
changes on every drive. On each interval the circuit moves monotonically
toward equilibrium. Suppose the latch is high for falling trips $x<b$,
and hysteresis is $h$. At the next endpoint $V$,

$$
b_{\rm new}=\max(V-h,\min(b,V)).
$$

Above $V$ the comparator has fallen. Below $V-h$ it has risen. In between
it remembers. Starting with a high latch, apply this rule at each pin
change and read. The resulting eight boundaries answer the question for
**every** trip point. Keep them for this circuit, these timings and this
background. Draw the switching displacement afresh each time.

### A changing lamp

A passive load contracts differences in charge. If a lamp is brighter
than the one we used for the calculation by $\delta I$, that can only
move the boundary **down**, and at most $\delta I\,t/C_{\min}$ in
$t$ microseconds. A dimmer lamp gives the reverse inequality. This
lets one curve answer questions about a whole neighborhood of currents.
The latch update above never enlarges a voltage error.

Use the sine at the center of the bank to select a nearby constant
current from a table. Keep the sign of that discrepancy. For the
time-varying part, let $S$ be the largest slew in µA/µs. The integrated
departure from the midpoint is bounded by

$$
\int_0^t S\,|u-t/2|\,du = S\,t^2/4.
$$

Divide by $C_{\min}$ to allow for a floating pin the entire time.
For a 1.2 µs bank, 7 pF, and 1 µA of ripple at 120 Hz, the sine
contributes at most 39 µV. A 1 nA error in the chosen level can cost
171 µV, all on one side. Spacing the levels about 4 nA apart works
well. Coarser levels save table entries but force more direct solves
near the comparator.

### A flash in the aperture

A flash can guarantee eight lows without knowing its precise effect
on voltage. The carrier pole obeys $\tau\dot F=L-F$ where $L$ is the
incident light and $F$ the delayed response. Hence the fluence that
actually drives the diode in an interval is

$$
\int_a^b F\,dt=\int_a^b L\,dt+\tau(F(a)-F(b)).
$$

The last term can be either sign. A flash ending during recharge can
still supply carriers after release. A new flash may have delivered
only a fraction of its charge by the time of the first read.

Split at the first change of pull after release. Multiply each dose
by responsivity to get pC. Even if it all arrived at the beginning of
its interval, at least $\exp(-\sum G_{\max}\Delta t/C_{\min})$ of
the charge difference survives to the last read in reverse bias.
Later light escapes the first shunt entirely. Cap the bound at the
smallest dark charge above zero, attenuated from release. A forward
excursion must come back through zero to approach the comparator.

Compare directly in pC. With a dark voltage $V$ above trip $x$,
$C(x)(V-x)$ suffices to reach $x$ because capacitance decreases with
reverse bias. Show that the latch has fallen by the first read, then
use the higher trip and the larger of the two endpoint voltages to
exclude a rise anywhere in the eight reads. All additional light helps.
The code allows 0.1 mV for the moving background calculation and a
further 0.5 mV when comparing pulse responses.

Near a boundary, solve the circuit directly. A conclusive answer lets
us postpone computing the terminal voltage. Retain the exact stimulus,
pin schedule and carrier history. The next drive usually erases the
voltage by the recharge bound above. A short drive or an unrelated
operation requires the voltage, so finish the preceding calculation
first. The optical pole keeps evolving even when the voltage is forgotten.

## Check the shortcuts

Run the following from the repository root.

```sh
infrared/run optics
infrared/run --check-reads field --first 3912873 --count 4 --edge-fc 50 --step-mv 4
```

The second command carries a second circuit through the same operations.
It checks all eight bits individually, the latch, time, load, switching state, voltage
and remaining light. The [circuit checks](../checks/optics/circuit.c) include a
pulse starting between programs and two trips 100 nV to either side of
an interior read. In the [board simulator](../../sim/README.md) each
instruction drives its own operation. The [schedule test](../../sim/src/optical/schedule.rs)
compares the two sequences even when arbitrary digital inputs would
never occur on a typical optical path.
