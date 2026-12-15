# From a flash to a trade

Press Connect on a Pokéwalker. One of the first things it does is
send the byte `FC`. The transmitter flips every other bit, so the
byte on the wire is `56`. Include a start bit and a stop bit and it
takes just under 87 microseconds to say hello.

```text
                 least significant bit first
              ┌───────────────────────────────┐
       start   0   1   2   3   4   5   6   7   stop
bit      0     0   1   1   0   1   0   1   0     1
light    ▌     ▌           ▌       ▌       ▌
```

Each zero is a short infrared flash. The other player has to see
five flashes and recognize the dark spaces between them. An original
walker has an optical receiver that does most of this work. The
Stick has a bare photodiode plugged into a digital input. How can
software tell that a slot was dark?

At 5 cm a source of 3.6 mW per steradian puts 144 µW/cm² on axis.
Take a diode producing 55 nA per µW/cm². In the 1.7 µs of a flash it
can remove 13.46 picocoulombs of charge. Even if we lose fifteen
sixteenths of the light, we still have 0.84 pC. On a 10 pF input
that's 84 mV. A digital pin might read high the whole time.

Now arrange for a steady 4 µA to discharge the pin. Removing that
same 0.84 pC brings the instant it goes low forward by **210 ns**.
The Stick's processor has time for **50 clock cycles** in that
difference alone. We can turn a tiny change in light into quite a
large change in time.

## How it works

1. [Turning light into time](node.md) starts at the socket. Follow
   the charge through a flash, a change of load and a recharge. Learn
   why the voltage threshold sometimes drops out of the answer, and
   how the Stick recognizes a backwards diode.
2. [The light in the room](illumination.md) adds a lamp, a moving
   hand and the Stick's own transmitter. A walker that comes closer
   can actually make the diode draw *less* current.
3. [Measuring a flash](design.md) builds a receiver out of eight
   digital reads. Different Sticks can give identical quiet readings
   and disagree on a flash. Calibration can tell those Sticks apart.
4. [Reading the bytes](inference.md) returns to the five flashes
   above. Work out which slot each belongs to, how to recognize a
   weak flash split over two measurements, and how much an empty
   slot tells us.
5. [The clocks inside a conversation](peers.md) follows the other
   player. The time to read a byte from a walker's EEPROM is exactly
   the time to send one infrared bit. It matters where the game
   spends that time.
6. [The reach of a pair](standard.md) works out what to expect from
   the original devices. [Qualification](qualification.md) repeats
   those exchanges after substituting one or two Sticks, including
   what happens as the players turn to face each other.

### A few units to keep in mind

A **read** is one bit from the digital pin. A **bank** is one
charge and release of that pin, including eight reads. The Stick
keeps one count and one time per bank. A flash can affect more than
one bank.

A **slot** lasts one serial bit time, about 8.68 µs. Ten slots
make a **character**, carrying one byte. When the sender transmits
several characters in succession we call that a **train**. This is
what the instrument hears. The game decides where the packets are.
For example, the cartridge can append a separate eight-byte Close
to an earlier command before the Stick stops listening.

On the Stick the ESP32-S3 processor runs at 240 MHz during Connect.
One CPU cycle is about 4.17 ns. The peripheral bus runs at 80 MHz,
so one bus cycle is three CPU cycles. A character takes about
20,833 CPU cycles. Getting a bank right can depend on a single one.

The [schematic and component data](../docs/hardware/infrared.md),
[identification of the original parts](../docs/hardware/peers.md),
[game protocol](../docs/protocol.md) and [source index](../SOURCES.md)
give the evidence behind the examples.

## Try an exchange

From the repository root, with Python 3, Git and a C11 compiler, run

```sh
infrared/run route
infrared/run field --first 3912873 --count 4
```

`route` follows the same save through pairing and sending a Pokémon,
a visit, gift collection, return and another walk. To follow it all
the way from the S3 boot ROM through the game screens, run
[`sim/run journey`](../sim/README.md) with the firmware toolchain.

Each row of `field` describes a pair in the same surroundings twice.
First both players have originals. Then one has a Stick. Read `g5` and
`partner` as the peak irradiances in µW/cm² at the two receiving
windows after substitution. A large number on one side can go with a
small one on the other. The `wrong` column counts bytes published
incorrectly by the reader before the game gets a chance to reject
the packet. Check the screens and saves too. A correctly refused
second registration is an example of successful communication.

Keep the assembly number and change one thing. In the first example,
a player starts 450 ms before the Stick. They begin to turn into view
500 ms after the first device starts searching. In the second, compare
a protruding diode with one seated against the socket. Watch the
*other player's* signal.

```sh
infrared/run field --first 3912875 --count 1 --stagger-ms -450 --turn-ms 500
infrared/run dome --first 64489106 --count 1
infrared/run dome --first 64489106 --count 1 --tip-mm 8.6
```

Run `infrared/run --help` for the individual experiments and
[reproduce the comparisons](qualification.md#reproduce-the-comparisons)
for the full set. A clean run reuses [compiled binaries](artifacts.py)
and starts fresh games. `--resume` on a qualification verifies the
inputs and outputs of completed studies and scores them again.
Delete `build/infrared/` to rebuild after a system header change.

## Where to try a different idea

A useful way to read this directory is to ask **who knows what**.

| Participant | What it knows | Where to look |
| --- | --- | --- |
| Physical model | Irradiance, charge, voltage, switch positions and comparator state | [Light](physics/light.h), [circuit](physics/voltage.h), [pad](physics/pad.c) |
| Original peer | Its own clock, serial input, game and storage | [Walker](peers/walker.c), [Game Card](peers/hgss.c), [receiver](peers/peer.c) |
| Optical bench | Where both players are, what each emits and when the next physical event occurs | [Path](bench/path.c), [session](bench/session.c), [port](bench/port.h) |
| Stick | The actions it commanded, digital reads and elapsed time | [Firmware](../main/infrared/), [native adapter](qualify/play.c), [timed sampler](qualify/sampler.c) |
| Observer | What each player sent, received, displayed and kept | [Transfers](bench/observer.c), [outcomes](bench/outcome.c), [comparisons](qualify/assess.py), [board cases](../sim/src/cases/) |

For a different decoder keep the same [records](../main/infrared/radio.h)
and replace `ir_decode`. For a different instrument go one level
lower. `port_step` advances the physical world to a tick and exchanges
a pin action for a digital reading. `port_sample` is a shortcut when
all the actions in a group are known in advance. A design that branches
on the first answer can stop the group there. The [integration
guide](physics/README.md) explains when the simulator can safely skip
work and how to compare every read against the full calculation.

Keep the clocks separate. The Stick spends CPU cycles. The walker
counts oscillator ticks. Light travels between instruments on a
common timeline in microseconds. The observer can look back over
the entire exchange. A participant has to decide in time for the
other device to hear the answer.
