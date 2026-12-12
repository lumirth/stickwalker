# Infrared

Make the Pokéwalker's infrared communication work on a StickS3 with a single
BPV10NF photodiode between G5 and GND. Use the onboard emitter on G46.
The peers are HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers.

We have the [original game and protocol](pokewalker/upstream/src/support/ir.c).
Our job is to discover how to give them the capabilities of the original
infrared hardware. Preserve the game's behavior wherever possible and
explain each adaptation the port needs.

**[Step 6](#6-discover-the-receiver) has a candidate for bounded acquisition.** Selecting Connect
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

**Carry timing and magnitude forward.** The [diode](infrared/receiver.md)
stores charge. A reset can erase a pulse, divide it into two useful
observations or reveal an edge even when the readings saturate. The
[desktop experiments](infrared/discovery.md) show how equal exposures
can cancel unknown electrical properties and how repeated start bits
can constrain a clock without knowing the response curve.

The [dedicated GPIO probe](infrared/g5.md#keeping-the-bits) can keep
all ten G5 bits and both timestamps in four bytes per group within
its timing bounds. A slow voltage read can erase pulse order before
quantization. A rising-edge timer has
a different dependence on light and clock alignment. Keep exploring
other measurements when they offer information this one loses.

A [split flash](infrared/phase.md) can establish visibility across
arrival phases when equal exposures repeat. [Quiet levels](infrared/phase.md#learning-quiet-while-receiving)
can be learned during traffic even before framing. Find out which
electrical operations make weak flashes distinguishable across units,
which observations can be reinterpreted later and what evidence of
repeatability the receiver can obtain during an exchange.

Treat electrical actions and interpretation as one problem. The
[feedback experiment](infrared/interrogation.md) uses the remaining possible
messages to choose when to draw current. Its exact decisions are
fragile between tested arrival times. The [split pull](infrared/interrogation.md#move-the-load-while-the-light-arrives)
can give weak flashes more influence with two extra register writes.
The gain can vanish if both pull durations vary independently. Favor
the single pull while that timing remains unobserved. A [whole bus
tick](infrared/interrogation.md#can-a-reading-date-its-own-pull) can
hide a data flash even in the full record. Find out which changes in
pull timing the CPU can observe before adding a second timer.

A [self-timed reset](infrared/oscillator.md) can carry a flash forward
in the timing of later cycles. Even a group of all-low reads can help
establish a phase change. Look for ways to retain that information
without relying on a particular GPIO propagation delay.

The [online reader](infrared/stream.c) completes most [ordinary
substitutions](infrared/standard.md#substituting-the-stick) and accepts
wrong bytes when a pulse can disappear. The [desktop reader](infrared/joint.md)
uses the same flash in adjacent readings to establish when quiet means
blank. On intact records a simple timing rule extracts the same accepted
bytes. Keep magnitudes to challenge the underlying assumptions.

Take the single pull at 201 cycles forward as a working point. The
desktop reader works across the tested exchanges except for an outgoing
light limit. Nearby thresholds can still make a flash invisible after
calibration. Missing the start during local transmission can make a data
pulse indistinguishable from a start. No experimental decoder is ready
to deliver data to a real save.

## 7. Engineer the port

Start with a bounded acquisition experiment on G5. Preserve crossing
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
