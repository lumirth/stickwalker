# The charge on G5

A BPV10NF between G5 and ground gives us a capacitor, a light-controlled
current sink and an accessible switch. Drive high to reverse bias it.
Disconnect the driver to collect light. Ask how long a known load takes
to carry the voltage through the digital threshold. One clock and one
pin now measure charge.

## What the node stores

The state is time and stored charge in pC. Advance it to the next action
with a specified load, retaining the position within the incident light.
For voltage in V, capacitance in pF, conductance in µS and time in µs,

$$
Q(V)=\int_0^V [C_{fixed}+s C_{junction}(v)]\,dv,
\qquad
\frac{dQ}{dt}=G(V_{bias}-V)-I_{background}-k E(t).
$$

Use µW/cm² for irradiance $E$ and µA per µW/cm² for gain $k$.
[The data sheet](../docs/hardware/infrared.md#peer-to-stick) gives
0.055 at 870 nm and 0.060 at 940 nm, both at 5 V. The 870 nm
short-circuit figure is 0.050. A useful bias-dependent comparison
between those points is $k=0.050+0.001V$. Include leakage in the
signed background. The pull is a conductance and drive can also
limit source current.

The plotted capacitance is **differential**. With 2 pF fixed and
the [coarse curve](physics/node.c), discharging 3.3 V to the 0.825 V
guaranteed low takes 18.25 pC. A fixed 13 pF from the zero-bias value
would predict 32.18 pC. Each extra pF of board, connector and leads
adds 2.475 pC. By comparison, an A(E) pulse at 5 cm and 144 µW/cm²
removes 13.46 pC at the nominal gain. A single pulse can be immensely
useful even when it cannot cross the full guaranteed swing.

[Specimens](physics/specimen.c) are coordinates for reasoning about
differences between units. A and B below name Stick circuits. **6002A**
names a walker part.

| Unit | Fixed pF | Pull-down kΩ | Falling V | Gain for peer light | What to learn |
| --- | ---: | ---: | ---: | ---: | --- |
| A | 2 | 45 | 1.65 | 0.055 | Pad-only load and typical pull |
| B | 4 | 37 | 1.403 | 0.045 | More wiring, less signal, faster pull |
| C | 5 | 52 | 1.32 | bias curve | Curved pull, 35 ns flux lag |
| D | 3 | 40 | 1.80 | 0.030 | Low response comparison |

A 35 ns first-order lag has a 10–90% rise of 77 ns, close to the
diode's 80 ns at 10 V. The swing, series load and bias differ here.
Keep a unit together through a conversation. Vary one coordinate to
understand a mechanism. Use a different unit at the other end of a
Stick pair. Use 45 kΩ for the weak pull-up in each case, then
[vary it independently](measurement.md#what-a-quiet-word-buys).
These examples span physical axes. The counts in a sweep describe
its grid, with no population weights attached.

## Finding the diode

The player can diagnose an installation before the first flash. G4 and
G6 follow G5 from adjacent PICO-1 pins through the board connectors to
[the same header](../docs/hardware/sticks3.md). On a Stick with only a
BPV10NF those two contacts are empty. They give us something more
valuable than an estimated pad capacitance. They tell us what *this*
Stick looks like with an empty socket.

Reverse a weak pull after letting it settle for 4 µs. With constant
capacitance, equal pulls, no illumination and one threshold at $x$ of
the supply, the sum of falling and rising times is

$$
S=RC \log \frac{1}{x(1-x)}.
$$

The first derivative with respect to $x$ vanishes at half supply.
Moving from 50% to 40% changes the sum by only 2.9%. Adding 5 pF
to a 45 kΩ pad adds about **312 ns**. Each side of that sum carries
useful information even when we know very little about the individual
resistors. Use both. Measure each contact the same way so most of
the write-to-read delay also cancels.

In light the upper equilibrium moves down by $I R_{up}$. The pin
can start a fall so close to the threshold that the diode appears
small. Open both pulls after charging. Even 50 nA of pad leakage
removes only 0.6 pC in 12 µs. Dropping a bare 2 pF pad by 0.75 V
takes 1.5 pC. A 2 µA photocurrent removes **24 pC** in that same
time. The light that spoiled the first measurement can answer the
question directly.

[The firmware](../main/infrared/diode.c) takes one of three paths.

1. If the weak pull-up fails, try the lowest active drive. Sustained
   low means a forward-biased diode or touching leads. A successful
   active charge means the background overcame the weak pull.
2. If a weak charge drains during the open interval, the diode is present.
3. Otherwise compare the sum of the two crossings with the mean $E$
   on G4 and G6. Require an excess of $100$ ns $+ E/5$ to infer a
   seated diode. The fixed term allows about 1.6 pF of difference at
   nominal pull. The second term allows proportional variation in the
   switches and thresholds. Both terms are engineering allowances.

Only a clamp confirmed during Connect prevents driving the receiver.
The inspection runs between conversations, with the neighboring pins
always inputs. Its result selects an icon. It supplies no prior to the
[optical calibration](../main/infrared/aim.c).

### How alike do the contacts need to be?

[Integrate each crossing](qualify/socket.c) as $\int C(V)/I(V)\,dV$.
Vary fixed capacitance from 2 to 6 pF, the two pulls independently from
32 to 58 kΩ, supply from 3.1 to 3.5 V, junction scale by ±15%, and
threshold, hysteresis, leakage and curve shape with the assembly.
Now vary the three contacts *within* the same unit. As a scale for
board layout, a 50 Ω line with propagation speed 170 mm/ns has about
0.12 pF/mm from $C'=1/(Z_0 v)$. A 3 mm difference is worth about
0.35 pF. We can double and triple that mismatch together with the
electrical differences and see where the distinction breaks down.

```sh
infrared/run socket --first 52088100 --count 65536
```

Each row uses both three- and six-cycle read spacing. Each fitted
assembly sees 0, 0.75, 3, 12, 22, 30 and 45 µA. Counts describe
those comparisons. The first column gives the deviations allowed
on each contact from the unit's common values.

| Contact spread in pF, pull, falling threshold | Empty recognized / 131,072 | False warnings / 917,504 | False warnings if we skip the open interval |
| --- | ---: | ---: | ---: |
| ±0.375, ±5%, ±35 mV | 131,072 | 0 | 343 |
| ±0.750, ±10%, ±70 mV | 130,987 | 0 | 918 |
| ±1.125, ±15%, ±105 mV | 128,928 | 126 | 2,759 |

At the first spread the longest excess for a bare contact was
21 cycles. The shortest for a diode that held its charge was 48.
At the second spread those extremes overlap at 42 and 39 cycles.
This is a good reason to let a player try Connect even when the
measurement looks like an empty socket. [Simulated play](../sim/README.md)
checks the assembled measurement loop, palette and orientation.

## A difference that survives a change of diode model

Start two identical nodes at 3.3 V. Float one through an isolated light
pulse that removes charge $q$. Now pull both down with the same net
discharge current $I(V)>0$. If the falling threshold is below both
starting voltages and the current depends only on voltage, the two
trajectories take exactly the same time through the lower voltage range.
Subtracting the crossing times cancels that entire segment.

$$
t_{dark}-t_{lit}=\int_{Q_0-q}^{Q_0}\frac{dQ}{I(V(Q))}
\approx \frac{q}{I(V_0)}.
$$

The approximation holds for small changes in current. Threshold cancels
exactly under these conditions. Capacitance still affects the upper segment.
Pull strength and steady background still enter the denominator.

Take 36 µW/cm² for 1.7 µs with the [870 nm proxy](../docs/hardware/infrared.md#peer-to-stick),
giving 3.366 pC. Use 2 pF fixed, a 45 kΩ pull-down, zero background
and a 1.65 V threshold. The small-signal estimate is 45.9 ns.
[Integrating the full curves](studies/verification.c) gives the
following modeled times in ns. Extra digits expose numerical differences.

| BPV10NF capacitance | Dark | Lit | Difference | Dark margin at 212.5 ns |
| --- | ---: | ---: | ---: | ---: |
| [Visual readings](physics/node.c) | 218.864 | 168.970 | 49.894 | 6.364 |
| [Digitized figure 5](physics/fig5.inc) | 213.108 | 163.079 | 50.029 | 0.608 |

Overlap half the pulse with the pull and the paths now have different
currents over part of the shared descent. The advance becomes 31.31 ns
at 1.65 V and 37.89 ns at 1.20 V. This is why I like measuring the
quiet crossing on each Stick. A small error in the curve can move the
last quiet read almost onto the threshold while leaving the **difference**
accurate to a fraction of a nanosecond.

## Recharge separates two questions

How much previous signal survives? How far below the rail do we settle?
Only the first measures electrical memory.

The [LX7 experiment](lx7/main.rs) writes 0x1200 to G5 IO_MUX at
0x60009018. Bits 11:10 select drive **zero**, about 5 mA in the
[S3 TRM](../SOURCES.md#processor-and-tools) register 6.36. PICO-1 table 3-4 gives
40 mA at 0.66 V drop for drive three. Scale that drop to the selected
strength. Use the smaller of 5 mA and $(3.3-V)/132$ A during recharge.
This estimates the knee from the other strength class. It also gives
a scale against which we can test very different drivers.

For B, integrating [figure 5](physics/fig5.inc) from zero to 3.3 V gives
32.981 pC. Replacing that in 30 cycles at 240 MHz takes **0.264 mA**
on average. Even with the current limit the first 2 ns supply 9.956 pC
net at 22.05 µA. Near the rail the time constant is only 1.09 ns.

| Driver for 125 ns | Droop at 0.30 µA | At 22.05 µA | At 45 µA | Difference due to starting voltage at 45 µA |
| --- | ---: | ---: | ---: | ---: |
| Code-zero estimate | 0.040 mV | 2.911 mV | 5.940 mV | <0.001 mV |
| 2 kΩ | 1.739 mV | 45.232 mV | 91.124 mV | 1.173 mV |
| 4 kΩ | 50.658 mV | 136.109 mV | 226.223 mV | 50.463 mV |

Start at 1.403 V and compare with a start at 3.3 V. In the first row
even starting at −410 mV converges to the same loaded rail. The shortfall
is $I R$. Carry the load through reset. Favor a fixed, generous recharge
and spend calibration on the next crossing. Relying on the previous
gate's residual to calibrate in darkness would make the technique work
best with an exceptionally weak driver.

### Which history can a simulator discard?

The light and the circuit have separate memories. Give the diode a
40 ns carrier lifetime and the pin a constant 10 pF. Apply the same
ramp of light to two charged pins. Start one with a residual optical
response equivalent to 2,000 µW/cm², the other with none. With
55 nA per µW/cm² the first has an extra 110 µA decaying exponentially.
Even after **120 ns** of driving, this still costs about **0.75 mV**.
The extra drop is the convolution of the carrier tail with the
electrical response. For driver resistance $R$, capacitance $C$,
initial excess current $I$ and carrier time constant $T$,

$$
\Delta V(t) = RI\frac{T}{T-RC}
              \left(e^{-t/T} - e^{-t/(RC)}\right).
$$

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

[The session solver](physics/voltage.c) advances the carrier state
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
preserves the area on either side of each knot. [The circuit checks](checks/circuit.c)
move a clock edge across a known discharge with the comparator 100 nV on
either side. They also compare a triangular pulse with the integral of
its carrier response, a driven ramp with the two-pole solution and whole
sequences of changing loads with a separate 20 ps calculation in volts.

## When do we need the voltage?

Eight reads can carry eight bits. They cost eight **questions** about
a trajectory, often just one calculation. The [native bench](physics/program.c)
can see the pin settings and times through the last of those reads because
the CPU uses the answer only afterwards. The [peer](bench/session.c) has
its own events. A read of G5 leaves the other device's light, filter,
UART and clock alone.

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

### A neighbour with its own clock

Consider two traces sharing 0.1 mm² across 0.15 mm of dielectric
with relative permittivity four. A parallel plate estimate gives
24 fF. A 3.3 V swing moves about 78 fC. With 10 pF on G5 that is
7.8 mV. For scale, 100 fC is the entire signal from 1.36 µW/cm²
over 1.63 µs at a gain of 0.045 µA per µW/cm². Even a small fraction
of a flash matters when our last few reads are millivolts apart.

There are two ways for this to show up in the readings.

- **Charge on the node.** The first edge adds charge and the trailing
  edge subtracts it. [Invert the integral of C(V)](physics/voltage.c)
  across the segments between the two voltages. If we recharge in
  between, only the second kick survives. If the first edge tripped
  the input, its hysteresis can remember that crossing even after an
  exactly equal return of charge.
- **A displaced reference.** A load change of 10 mA for 10 µs costs
  10 mV on 10 µF before regulation responds. A comparable change of
  reference can move the trip point for several banks, including ones
  wholly inside the pulse. A recharge restores G5 while that shift
  persists.

Those dimensions and loads set scales for experiments. The K150
[schematic](../docs/hardware/sticks3.md) gives us one particularly useful
piece of control. Hold the backlight switch steady during communication.
For other activity, [schedule edges](physics/pad.c) in wall time across
drives, reads and turns. On an edge update the charge, reference and
Schmitt state together. Take the full circuit path whenever an edge
intervenes. Between edges a constant change in reference can use the
same trajectory as any other trip point. The [circuit checks](checks/circuit.c)
separate these effects on a linear capacitor, then carry both through
the curved junction and compare all eight individual observations.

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

Run `infrared/run --check-reads field --first 3912873 --count 4 --timing grid --noise-mv 2`
to carry a second circuit through every write and read. It checks all
eight bits individually, the latch, time, load, switching state, voltage
and remaining light. The [circuit checks](checks/circuit.c) include a
pulse starting between programs and two trips 100 nV to either side of
an interior read. The compiled board drives each physical operation
directly.

## When a whole bit disappears

Consider the one pulse distinguishing wire bytes 56 and 57 (hex).
At a facing 5 cm, take 4 mW/sr, unit transmission, a 1.6 µs pulse with
0.4 µs ramps and a constant 0.055 µA per µW/cm². This gives 160 µW/cm²
at the diode and 14.08 pC per pulse. Start at 3.3 V, float through the
common start pulse, drive high at 4 µs and vary when we release G5. Read
at 15 µs, before the next common pulse. Assume ideal drive, no residual
response, no background, no leakage and the coarse capacitance curve above.

| Release relative to the first data pulse | Extra discharge for 56 | What survives |
| --- | ---: | --- |
| At or before onset | 14.08 pC | 1.32 V versus 3.3 V. A 1.65 V comparator separates them. A 1 V comparator reads both high. |
| 1 µs into the pulse | 7.04 pC | Half the charge difference remains. |
| At or after 2 µs | 0 pC | Identical subsequent voltage for identical future actions and light. |

Releasing early leaves a physical distinction that a late digital
decision may discard. Releasing after the pulse loses it at the node.
With a finite 132 Ω driver, 8.8 µA would give 1.16 mV of steady droop
during drive, which decays again when the flash ends.

A very bright start bit can also consume all the reverse bias. Try
576 µW/cm² for 1.7 µs on A. A hard zero clamp predicts a return through
1.65 V in 12.7 ns under the slow 2 kΩ control. A [forward diode](physics/voltage.c)
with 40 pF extra storage takes 24.3 ns. For this comparison set the
exponential voltage scale to 51.4 mV and set 410 mV of forward bias
to balance 50 µA, using Vishay's open-circuit and photocurrent examples.
The recovery difference is real within those two models. Both still
leave room inside 125 ns.

## Three useful calculations

- [Charge](physics/node.c) integrates a piecewise linear C(V), inverts
  each quadratic and conserves charge when another capacitor connects.
  It integrates floating ramps exactly and uses RK4 for finite loads.
- [Voltage](physics/voltage.c) splits at light and action boundaries.
  The reference uses midpoint integration with a step of at most one
  eighth of the rail RC and at most 1 ns. The whole-session solver uses
  adaptive RK4 with exact carrier response on each linear ramp.
  Run `python3 tools/bpv10nf.py` to check the digitized curve.
- [Linear](physics/linear.c) uses 5 pF of junction capacitance, the same
  fixed load, an uncapped resistor and an analytic solution per ramp.
  This makes whole trades cheap. Check its successes and misses against
  the curved circuit before using them to choose a gate.

`infrared/run check` compares charge and voltage through the drive
knee and through a pulse, pull and reset. [The checks](studies/verification.c)
also change the curve itself. Agreement on a shared curve checks the
numerics. Agreement across curves tells us which ideas travel well.
