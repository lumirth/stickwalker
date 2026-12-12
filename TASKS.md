# Infrared

Make the Pokéwalker's infrared communication work on a StickS3 with a single
BPV10NF photodiode between G5 and GND. Use the onboard emitter on G46.
The peers are HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers.

We have the [original game and protocol](pokewalker/upstream/src/support/ir.c).
Our job is to discover how to give them the capabilities of the original
infrared hardware. Preserve the game's behavior wherever possible and
explain each adaptation the port needs.

**[Step 6](#6-discover-the-receiver) is underway.** Selecting Connect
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

The [first desktop experiments](infrared/receiver.md) found a useful
difference in discharge times and a case where one early pull makes
two wire bytes indistinguishable. No measurement design has been chosen.

The [standalone K150 sampler](infrared/g5.md) obtains repeated GPIO
reads and cycle counts through compiled LX7 instructions. Quiet calibration
recovers one combination of diode and pad changes. Three-cycle register
access still loses information. CPU timestamps expose a stall while the
same electrical shift can pass unnoticed. Long voltage measurements
retain distinctions lost by a binary decision.

**Next, find a way to preserve that information during sustained traffic.**

1. Test whether a timer or a sampled voltage can retain the differences
   lost to coarse CPU reads. Derive conversion, loading, clock, routing
   and buffer constraints for G5 first. Check each operation independently
   on K150. Keep one circuit in charge of the node, including pad and
   sampler load. Verify service during DMA, interrupts and other activity.
2. Use the magnitude of the measurement in desktop inference. Challenge
   clock and phase estimates, overload recovery, changes in background,
   spectrum, temperature, leakage and switching noise together. Separate
   observable delays from changes that leave no timestamp evidence.
   Check calibration with traffic already present. Establish limits on
   each disturbance wherever component data leave its likelihood open.
3. Compare surviving schedules on the [original pair cases](infrared/standard.md)
   with online acquisition, drift, gaps, competing light and real reply
   deadlines. Include Stick light. Report wrong bytes and false starts
   separately from abstentions. Keep the desktop search as a reference.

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
