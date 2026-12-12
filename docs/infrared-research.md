# How to evaluate an infrared receiver

[Receiver design](../infrared/design.md) · [Port plan](../TASKS.md) · [Source guide](../SOURCES.md) · [Peer experiments](protocol.md) · [Comparison standard](../infrared/standard.md)

Suppose the Stick misses a Pokéwalker probe. Did the light reach the diode?
Could the circuit distinguish it from silence? Did the chosen measurement
preserve that distinction? Could firmware know in time to answer? A failed
exchange alone tells us none of these things.

Develop and qualify the infrared port with source analysis, mathematical
models and simulation. We do not depend on bench measurements, captures
or historical replay. Where the evidence admits several explanations,
work out which conclusions hold across them and which depend on a choice.

## What counts as evidence?

| Question | Evidence | Limit |
| --- | --- | --- |
| What does a walker send? | [Original software and H8 clock derivation](hardware/peers.md#a-byte-we-can-follow-on-both-sides) | Nominal serial timing leaves optical pulse shape and turnaround open. |
| Which transceiver receives it? | [Package geometry and wiring](hardware/peers.md#what-is-u5) | Several parts fit. Keep the walker and cartridge choices independent. |
| Which receiver conclusions survive changes of model? | [Independent optical and serial tests](../infrared/peers.md) | An input specification can constrain several responses with very different behavior in between. |
| How much of a pulse can G5 measure? | [Differential timing and competing byte sequences](../infrared/receiver.md) | A stable difference between two crossing times can still leave a GPIO read dangerously close to the dark crossing. |
| What if quiet light discharges G5? | [Spectrum, electrical slope and quiet references](../infrared/illumination.md) | A quiet measurement can track the room while the sender is active. |
| How much light does G5 need? | [Diode and pad specifications](hardware/infrared.md#peer-to-stick) | A current at a specified bias and wavelength cannot by itself predict a GPIO transition. |
| What can firmware observe? | [S3 timing experiments](hardware/esp32s3.md#which-events-can-firmware-see) | An edge, a peripheral event and a result available to code can occur at different times. |
| Did both sides succeed? | [Timed exchanges and saved records](protocol.md#two-walkers) | A valid checksum, a local completion and matching durable outcomes are separate claims. |

Keep each consequential result with the calculation or experiment that
supports it. Give the source revision and conditions, make the assumptions
visible and link a way to reproduce the result. Explain what changes if
a disputed input changes. A reader should be able to replace one assumption
and find the decisions that depend on it.

When a value is missing, solve first for what would change the answer.
For example the [return path](../infrared/standard.md#what-must-the-stick-send)
needs one product, the [write gap](../infrared/peers.md) needs two
phase limits and the [quiet crossing](../infrared/placement.md) can
be observed directly. Test either side of a consequential boundary.
Keep a question open only for the decision that still depends on it.

## One pulse can separate two explanations

The [walker probe](hardware/peers.md#walker-clocks) is `0x56` on the wire.
Compare it with `0x57`. In 8N1, least significant bit first, they differ only
in the first data bit. The transmitter requests a pulse for a serial zero.

```text
Slot            0   1   2   3   4   5   6   7   8   9
Meaning       start b0  b1  b2  b3  b4  b5  b6  b7 stop
0x56 pulses     *   *   .   .   *   .   *   .   *   .
0x57 pulses     *   .   .   .   *   .   *   .   *   .
```

A receiver expecting a probe has a strong reason to guess `0x56`. What
observation could prove that guess wrong?

Consider an ideal floating pad discharged by light. Let positive current
remove charge. Release the pad at voltage $V_0$ at time zero. Given the
differential node capacitance $C(V)$ and falling threshold $V_T$, compare
the charge needed to reach the threshold with the charge removed by time $t$.

$$
Q_T = \int_{V_T}^{V_0} C(V)\,dV
\qquad
Q(t) = \int_0^t I_{\mathrm{net}}(u)\,du
$$

For monotone discharge and an ideal comparator, a high read at $a$ and a
low read at $b$ imply $Q(a) < Q_T \le Q(b)$. A high read at $b$ still gives
an upper bound. A missing read supplies neither bound. The real threshold,
loading, hysteresis and read timing require their own evidence. The
[guaranteed logic regions](hardware/infrared.md#peer-to-stick) do not
specify $V_T$.

In a limiting case, hold the pad at a fixed voltage throughout slot 1,
release it afterwards and observe only voltage. If the drive erases all
charge differences, the diode has no residual response and everything
else is identical, both transmissions leave exactly the same state.
Unlimited computation cannot recover the missing bit from later voltage
samples in this case. A different release time, a measurable recovery tail
or an observation of drive current would change the argument. Whether the
Stick can obtain such evidence is a separate question.

The [release timing experiment](../infrared/README.md#where-did-the-bit-go)
follows this pair through ideal drive and release. It gives two different
reasons for identical reads. Check both against finite drive, recovery
and the observations actually available to each peripheral.

## Give each design the evidence it could have

The simulated world owns the transmitted bytes, true clock, lighting and
device parameters. The receiver gets only observations its hardware could
supply, at the times they become available. The observer can inspect both
sides to locate an error. If we give a decoder ideal light or node voltage
for diagnosis, say so explicitly.

For a fixed measurement schedule, give the desktop and bounded decoders
identical observations. Let the desktop search competing sequences, clock
phases, backgrounds and strengths without a compute budget. Compare what
it infers immediately, by the [last useful reply time](protocol.md#walker-time)
and with more lookahead. Change the future while holding the prefix fixed.
A decision already due must stay the same.

For an adaptive schedule, repeat the **physical input** and solve the
circuit again for each policy. A new recharge time changes the state that
future samples observe. Include time to compute and apply the action.
A schedule chosen with the true pulse times can reveal an opportunity.
A realizable schedule has to find it from past observations, starting
without lock and recovering from a bad prediction or its own transmission.

| Observation | What to investigate |
| --- | --- |
| Different inputs become indistinguishable | Where was the first distinction lost? Could a different bias, timing or peripheral preserve it? |
| Only future evidence resolves a byte | Can the decision wait? What happens if we decline to answer? |
| Desktop inference succeeds by the deadline and the bounded version fails | Which approximation discarded evidence? |
| Both succeed offline and firmware misses | Compare actual pad actions, buffering, contention and delivery times. |
| The Stick transmits but the peer stays silent | Follow emitted light, peer sensitivity, recovery and software acceptance in that direction. |
| Every attempted decoder fails | Keep the question open unless the argument covers all allowed observations and actions. |

With noise, compare overlapping observation distributions over repeated
trials. Test fresh device parameters and physical models the decoder
didn't assume. Challenge any gain from protocol knowledge with unexpected
legal messages, altered bytes, truncation and silence. A decoder that
predicts the usual exchange can appear excellent while ignoring its input.

## Decide what the result means for a player

Use [matched conditions](hardware/infrared.md#what-a-comparison-must-preserve)
for an original pair and each substitution. Report where both complete,
only the originals complete, only the substitution completes or both fail.
If an uncertain part changes which pair wins, show both outcomes. A sweep
shows how the result changes with the inputs. It cannot establish how
common those inputs are or a success rate among players.

Check received bytes, the peers' decisions and both resulting saves
independently. In particular, [silence after a commit](protocol.md#what-a-timeout-can-tell-us)
can leave the sender uncertain even when the observer knows what happened.
No advantage in range or acquisition time excuses an incorrect acceptance.
