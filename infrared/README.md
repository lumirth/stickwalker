# From a flash to a trade

A walker sends a zero with a flash and a one with darkness. Our detector
is a bare photodiode plugged into a digital pin. What would let us say
with confidence that a slot was dark?

At 5 cm a 3.6 mW/sr walker puts 144 µW/cm² on axis. On a diode producing
55 nA per µW/cm², a 1.7 µs flash can remove 13.46 pC. Lose fifteen
sixteenths of the light and we still have 0.84 pC. On 10 pF that's
84 mV. With a 4 µA discharge it's 210 ns. The ESP32-S3 has time to
execute **50 clock cycles** in that difference alone.

We can choose the load, the instant to read the pin and how long to
keep listening before committing to a byte. The other player decides
when we need an answer.

## The engineering

Start with [Listening with one pin](design.md) for the receiver we build.
Follow a question back to the physics or forward into a game.

| Question | Chapter |
| --- | --- |
| When can a simulation skip circuit work? | [Comparing whole trajectories](node.md#when-do-we-need-the-voltage) |
| Where should a player be able to aim? | [The reach of a pair](standard.md) |
| When will the other device answer? | [The clocks inside a conversation](peers.md) |
| What physical state carries information? | [The charge on G5](node.md) |
| Can the player tell when the diode is in backwards? | [Finding the diode](node.md#finding-the-diode) |
| When does the background help? | [Illumination and quiet references](illumination.md) |
| Can two calibrated Sticks disagree on every flash? | [Where to spend a read](measurement.md) |
| What can the gaps in our own light reveal? | [Turnaround](turnaround.md) |
| When is a missing flash evidence? | [Inference and margin](inference.md) |
| How else could we ask? | [Alternative instruments and readers](alternatives.md) |
| What survives instruction timing and storage? | [The compiled sampler](g5.md) |
| What does a whole conversation teach a desktop reader? | [A continuous conversation](conversation.md) |
| Does the running game match the originals? | [Qualification](qualification.md) |

See [parts and wiring](../docs/hardware/infrared.md),
[identifying the peers](../docs/hardware/peers.md),
[the games](../docs/protocol.md) and [the source archive](../SOURCES.md)
for the evidence behind the models.

## Follow one exchange

Run these from the repository root with Python 3, Git and a C11 compiler
with address and undefined-behavior sanitizers. Give several study names
together, or add `--sanitize` to instrument a longer C study. Study
names go to stderr.

Each run gets a private directory and fresh games. The lab reuses only
[compiled binaries](artifacts.py), keyed by source contents, build scripts,
compiler and options. Change a circuit and it rebuilds the bench. Vary
a clock or assembly number and it goes straight to the experiment.
Remove `build/infrared/` to force a rebuild after a system header change.
A qualification recomputes every trial by default. After an interruption,
repeat the same command with `--resume`. The [lab](qualify/evidence.py)
checks the binaries, arguments and file contents for each completed study
and scores the observations again. Use `infrared/run review DIR …` to
apply the observer to one or more complete runs without compiling or
simulating. [Read the results](qualification.md) for examples.

```sh
infrared/run
infrared/run field --first 61001 --count 12 --noise-mv 2 > /tmp/pairs.csv
infrared/run route
```

The first command checks the observer, circuits, sampling, peers, socket
and game. In the second, read a CSV row as two attempts in the same
surroundings. First give the player an original device and score both
ends. Then give them a Stick. `g5` and `partner` are the peak irradiances
reaching the two receivers after substitution in µW/cm². `wrong` counts
raw reader publications that disagree with the sender, before the game
checks the packet. A walker visit should finish with records on both
devices. A second registration should end in a refusal.

The last command starts with an empty game. Follow the save through
pairing and sending, a visit, gift collection, return and the next walk.
To see the same sequence with real instruction and bus costs,
[boot the packaged firmware](../sim/README.md) with `sim/run journey`.
Use the [ARM comparison](../docs/protocol.md#checking-the-cartridge-on-arm)
to check the Game Card worker against the two pinned source files.
The lab supplies its own game data. The PDFs and spectra are needed
only for source extraction.

## Build a different receiver

Keep the time and information boundaries. The circuit uses µs, µA, pC,
µS, pF and volts. The Stick counts CPU cycles. The walker has its own
integer time grid. A stronger decoder can spend more time, learn a
clock from the light or exploit a guaranteed quiet interval. It still
has to answer the other device on time.

1. [Physics](physics/light.h) turns a sender and a path into timed
   irradiance. Change the [circuit law](physics/voltage.h) here. Test
   limiting cases in [isolation](checks/circuit.c).
2. [Peers](peers/peer.h) turn light into RXD and serial events. The
   [walker](peers/walker.c) runs verified game code. The [cartridge](peers/hgss.c)
   has its own controller and console timing. [The port](bench/port.c)
   lets the participant act on a pin and emit light while the peer runs.
3. [The production game](../pokewalker/port/connect.c) asks to send and
   listen. The [native adapter](qualify/play.c) connects it to the
   [firmware](../main/infrared/) and [timed sampler](qualify/sampler.c).
   Try a new decoder against those same observations. To change what the
   Stick observes, replace the acquisition behind the send and listen
   calls. A bank of reads is one possible interface.
4. [Score both participants](qualify/play.c) from their independent
   game images, transfers and timing. Keep sender bytes, signal
   strength, electrical settings of the specimen and the end of
   a packet on the scoring side. [Two Sticks](qualify/visit.c) run
   separate games in the same room.
5. The [desktop instrument](instrument/bank.c), [reader](reader/listen.h)
   and [session](bench/session.c) give an idea more freedom. Try it with
   a perfect timer, unlimited lookahead or an event-driven schedule.
   Use [constructed records](bench/listener.c) to separate effects in
   the reader from effects at the pin. [LX7](lx7/) replaces an assumed
   schedule with assembled instructions executing on the simulated chip.

Hold the **cause** still. For a new reader keep the measurements and
change the interpretation. For a new sampler let subsequent actions move
in time. Move a player and recompute both rays, shadow and return. Try
that on a success too. The [same byte at a new phase](conversation.md#what-one-success-can-hide)
can teach more than a much harder test.

## Choose a question

For the complete comparison use `infrared/run qualify --full`. To
revisit one [assembly](qualify/assembly.c) and [placement](qualify/field.c)
pass `--first N --count 1` to a field study. Vary `--timing` or use
`--lumped` to compare constant capacitance. `--noise-mv 2` applies
a new threshold displacement up to 2 mV each recharge. Combine it with
`--edge-fc 50 --step-mv 4` for a [switching load](node.md#a-neighbour-with-its-own-clock)
with its own phase, period and duty. The compiled
studies use Cargo and the [Xtensa toolchain](../docs/building.md#firmware).

Try a moving pair. The first command starts two Sticks together.
The second gives the original peer a 450 ms head start. Aim begins
to change 500 ms after the first device starts searching.

```sh
infrared/run visits --first 3912873 --count 1 --stagger-ms 0
infrared/run field --first 3912875 --count 1 --stagger-ms -450 --turn-ms 500 \
    --noise-mv 2 --edge-fc 50 --step-mv 4
```

In `field`, positive stagger starts the partner later. In `visits`
it starts the right Stick later. Omitting the option draws a start
separation for the ordinary first-probe comparison. An explicit
zero asks how [one selection](qualification.md#finding-each-other) goes
when both devices start together.

To isolate [the diode's shadow](../docs/hardware/infrared.md#aiming-by-hand),
change how far the tip projects from the socket. Compare the `g5`
and `partner` columns in µW/cm². The second run seats the rim and
keeps both players, their grip and the distance between windows.

```sh
infrared/run dome --first 64489106 --count 1 --noise-mv 2
infrared/run dome --first 64489106 --count 1 --noise-mv 2 --tip-mm 8.6
```

| Studies under `infrared/run` | Question |
| --- | --- |
| `standard`, `turns` | Which originals can talk? Where does each speaker spend the time? |
| `match`, `twins`, `cards` | What changes after substitution at the reference positions? |
| `field`, `trips`, `visits` | What happens when both instruments, timing and room vary together? |
| `distance`, `bearing`, `dome`, `tilt`, `fringe` | How do reach and aiming interact with the protruding diode? |
| `weak`, `glare`, `shade` | What if a walker emits much less, a bright lamp flickers or a shadow moves? |
| `diversity`, `socket` | How far can the components vary while preserving a packet or the diagnosis? |
| `conversation`, `life`, `envelope`, `frontier` | Where does inference lose information retained in the circuit? |
| `compiled`, `assembly`, `placement`, `ambient`, `turn` | What can the S3 do in a flash, between flashes and after sending? |
| `headroom`, `edges`, `joint` | How much charge, visibility or confidence does a reading buy? |
| `cadence`, `map`, `feedback`, `oscillator`, `shape`, `sweep` | Could changing the schedule or the load give a better measurement? |
