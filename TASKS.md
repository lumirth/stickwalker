# Infrared

Make the Pokéwalker's infrared communication work on a StickS3 with a single
BPV10NF photodiode between G5 and GND. Use the onboard emitter on G46.
The peers are HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers.

We have the [original game and protocol](pokewalker/upstream/src/support/ir.c).
Our job is to discover how to give them the capabilities of the original
infrared hardware. Preserve the game's behavior wherever possible and
explain each adaptation the port needs.

**Next up is [Step 4](#4-simulate-the-physical-link).** Selecting Connect
currently returns the player to the home screen. Release builds stay blocked
through qualification.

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
  and a registration refusal. Cartridge buffering and complete DS save
  behavior remain open.

## 4. Simulate the physical link

What reaches each receiver, and what can that receiver observe? Follow a
timed transmission in both directions between [original peers](docs/hardware/peers.md)
and through the [Stick's two optical paths](docs/hardware/infrared.md).
Start with the walker's single-byte probe and its reply.

Model the diode and G5 as a circuit whose state changes when we operate
it. Investigate what the Stick can transmit and how the original receivers
respond at 940 nm. Keep plausible parts, pulse timing and cartridge
buffering alternatives alive where they change the outcome.

We should be able to change how we operate the pad without rewriting the
physics, and explain where different inputs can first become indistinguishable.

## 5. Establish the standard

What can the originals do, and how much care do they ask of the player?
Work this out alongside Step 4, before choosing a receiver. Start with
stationary, facing devices around 5 cm. Investigate how far the originals
can communicate and under which [lighting conditions](docs/hardware/infrared.md#operating-conditions).
Explore physical limits freely. Justify which conditions belong in
qualification for each pairing.

Use the original pairs to set expectations before seeing the Stick's
results. Identify which uncertainties could change those expectations.
Judge data integrity independently even where the originals fail.

## 6. Discover the receiver

How much information can we extract with this hardware? Design measurement
and inference together. Describe mathematically what each observation tells
us, when it becomes available and how taking it affects the next one.
Distinguish darkness from a blind interval. Compare ways to observe
[charge, crossing times and voltage](docs/hardware/infrared.md#peer-to-stick)
with the peripherals and CPU available to G5.

Build a computationally unconstrained desktop decoder. Give it only the
evidence available by the peer's deadline, then see what changes with
lookahead. Explore sequence estimation with competing explanations of
timing, background, signal strength and framing. Challenge protocol
predictions with silence, corruption and unexpected legal messages.
Keep the intended bytes and hidden model parameters out of the receiver.

Could an earlier observation tell us **how to measure next**? Compare a
fixed schedule with synchronous charge sampling and other ways to resolve
[an ambiguity](docs/infrared-research.md#one-pulse-can-separate-two-explanations)
in time. Check whether a mistaken prediction hides evidence of the mistake.
Revisit the physics as needed. A failed search leaves recoverability open.
Choose what to engineer once we can explain what each promising design
gains and loses by the deadline.

## 7. Engineer the port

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
