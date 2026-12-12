# Infrared

Make the Pokéwalker's infrared communication work on a StickS3 with a single
BPV10NF photodiode between G5 and GND. Use the onboard emitter on G46.
The peers are HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers.

We have the [original game and protocol](pokewalker/upstream/src/support/ir.c).
Our job is to discover how to give them the capabilities of the original
infrared hardware. Preserve the game's behavior wherever possible and
explain each adaptation the port needs.

**[Step 6](#6-discover-the-receiver) is exploring how to choose a measurement on each Stick.**
Selecting Connect currently returns the player to the home screen.
Release builds stay blocked through qualification.

## How we work

Let the original peers establish what the product needs to accomplish.
Let the physics establish what our hardware is capable of accomplishing.

**Be extravagant in what we investigate. Be ruthless in what we ship.**

Start over with everything we've learned. Give promising ideas a chance
to work together. Follow discoveries beyond this plan. When exceptions
start piling up, reconsider what we're measuring and how we're interpreting
it. Find out how simple the production design can be once we understand
what simplification costs.

Develop and qualify the port through source analysis, component documentation,
mathematics and simulation. Physical tests, bench measurements and capture
collection are out of scope. Don't defer decisions to them. Neither historical
replay nor comparison with `main` defines success.

Use the [research guide](docs/infrared-research.md) to evaluate a receiver.
Keep derivations, assumptions and reproducible experiments with the
claims they support. Cite the [sources](SOURCES.md) and explain what
would change the conclusion.

## What we have established

- **Steps 1–2.6.** The [native port](pokewalker/README.md) verifies the
  original files byte for byte. The [K150 simulator](sim/README.md#simulator-boundary)
  runs compiled firmware. Its independent checks and the
  [application trial](sim/held-out.md) answer different questions.
- **Step 3.** [Timed peer exchanges](docs/protocol.md) show that both
  walkers can accept incorrect data and that a lost final reply can leave
  only one reward, even after a retry. The HGSS experiment covers discovery
  and a registration refusal. Complete DS save behavior remains open.
- **Step 4.** The [physical link experiments](infrared/README.md) follow
  discovery through both optical paths. Cartridge write spacing and
  walker clock phase together decide whether two writes merge. At G5
  the timing of a recharge can preserve or erase the bit we need.
  The Stick's emitted intensity and the peers' response to its spectrum
  remain independent variables.
- **Step 4.5.** [Independent peers](infrared/peers.md) can collide, retry
  and finish trades through light. Use [KOI-6002A(E) and KOI-6713BT](docs/hardware/peers.md#what-is-u5)
  as the leading walker and cartridge models. Which replies survive
  depends on recovery of sensitivity, packet preparation and buffering.
- **Step 5.** The [comparison standard](infrared/standard.md) fixes
  ordinary placements, timing and outcomes for each original pair.
  Carry disagreements at the margins into the comparison. Check data
  integrity even where both originals fail.

## 6. Discover the receiver

Use the [receiver design notes](infrared/design.md) for the current
engineering judgment and what would change it. The [experiment
index](infrared/README.md) links the evidence and reproduction commands.

The [desktop reader](infrared/joint.md) uses repeated flashes to
interpret quiet readings. The [compiled loop](infrared/placement.md)
can [place the read window](infrared/headroom.md) using two quiet
transitions. Hold recharge duration fixed during this search.

[Timing both edges](infrared/edges.md) favors a faster measurement
with fewer reads per release. Even three hits can give a wrong byte
if a later pulse is too weak to register. In darkness a brief weak
pull-up between pull-downs distinguishes units that look identical
under the ordinary probe. Can the Stick use that information to
choose a simple receive setting with room for both quiet and light?

[Background can drive the measurement](infrared/illumination.md).
A pair of readings roughly half a bit apart can recover quiet during
traffic if electrical memory is short enough. Aiming can change the
background enough to lose a stronger signal.

[Watching G46 while sampling G5](infrared/turnaround.md) dates our
own actions. The gaps can expose lingering effects before a reply.
Quiet can look unchanged while sensitivity moves. Can we check both
sides of an old boundary during a turn without interrupting reception
or depending on reflected light? Find out which evidence survives
changing the load and servicing the transmitter.

Keep electrical reserve separate from evidence about the sender. No
experimental decoder is ready for a real save.

## 7. Engineer the port

Start with a bounded acquisition experiment on G5. Can the Stick
recognize a usable quiet interval, check its old boundary and start
receiving without assuming a clean prelude? Preserve crossing
counts, local timing and explicit gaps. Establish what a producer and
consumer can sustain through interrupts and competing bus traffic. Keep
the sampler replaceable. Check how soon the first usable observation
arrives after transmission and whether calibration leaves enough margin
between adjacent read times across different units. Revisit the electrical
schedule if the observed records cannot support the desktop decisions.

Run the original communication task on the Stick where practical. Work
out [where the H8 and Stick differ](docs/architecture.md#connect-during-development).
Fit acquisition, decoding, transmission and turnaround to the actual
peripheral, memory and timing budgets. Simplify against the desktop result
using the same evidence and deadlines.

Run compiled firmware with the circuit responding to its actions. Trace
misses to the first divergence. Challenge the design with fresh simulated units,
alternative physical models and competing board activity. Extend
[esp32sim independently](sim/README.md#working-on-esp32sim) where needed.

## 8. Qualify the whole exchange

Exercise pairing, sending, returning, gift collection and walker interactions
through the game. Compare matched original pairs and Stick substitutions,
including unlike Sticks and both roles. Measure acquisition time, first-attempt
completion, elapsed time and retries. Report misses and every incorrect
acceptance. Explain differences by peer, direction and condition.

Interrupt around commits, retry, restart and resume play. Check identities,
progress, rewards and history on both sides. Establish what the Stick can
[know and protect locally](docs/protocol.md#what-a-timeout-can-tell-us).
Check what the player sees at discovery, during transfer, on cancellation
and on return to play. Give truthful feedback when the remote outcome is
uncertain.

Lift the release block only when ordinary exchanges, local save protection
and the player experience are supported by reproducible results. Publish
the conditions and limits of those claims. Keep routine checks fast and
retain the experiments that explain important decisions.
