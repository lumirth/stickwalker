# Infrared

Make the Pokéwalker's infrared communication work on a StickS3 with a single
BPV10NF photodiode between G5 and GND. Use the onboard emitter on G46.
The peers are HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers.

We have the [original game and protocol](pokewalker/upstream/src/support/ir.c).
Our job is to discover how to give them the capabilities of the original
infrared hardware. Preserve the game's behavior wherever possible and
explain each adaptation the port needs.

**[Step 6](#6-discover-the-receiver) has a receiver direction ready for review before production engineering.**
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

The [conversation study](infrared/conversation.md) brings the circuit,
calibration and inference through timed substitutions for both walkers
and the HGSS status exchange. It includes a compact equivalent of the
desktop clock calculation and a separate compiled K150 acquisition
experiment. The [research index](infrared/README.md) links the supporting
experiments and reproduction commands.

Review [what we'd build and why](infrared/design.md) before adopting a
production architecture. Favor a continuous timed measurement, electrical
settings chosen from quiet, and whole-train decisions. Keep both edges,
depth and explicit timing gaps. No experimental decoder is ready for a
real save. Compare [the effective output needed in each direction](infrared/standard.md#what-must-the-stick-send)
separately from G5. Challenge any proposed timing allowance against
[the weakest phase](infrared/standard.md#when-a-completed-trade-hides-a-weakness)
and the movement the instrument itself can cause.

## 7. Engineer the port

Start with a bounded live producer and consumer. Can we sustain a packed
G5 and G46 record and advance the clock bounds while servicing the board?
Measure search, switching, buffer and turnaround costs together. Check
whether a quiet setting survives the next turn. Compare nearby cadences
on short probes and long weak replies. Count extra attempts and time to
first request even when both peers finish. On changed timing or an
overrun, invalidate the train and reacquire. Distinguish those observable
failures from silent pad movement. Use the desktop result at the same
deadline to decide which simplifications are affordable.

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
