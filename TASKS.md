# Shipping Connect

Someone fits a trimmed BPV10NF to an ordinary StickS3 and points it
at a Pokéwalker, a HeartGold or SoulSilver Game Card, or a friend's
Stick. They choose Connect and get the original game experience on
the first try. The Stick takes care of differences between assemblies.

The [game](pokewalker/README.md), [radio](infrared/design.md),
[save journal](main/save.c) and [Desktop report](crates/sw-host/src/report.rs)
are connected. The release build stays gated while qualification runs.

## How to judge the result

Start with [the reach of an original pair](infrared/standard.md).
Substitute one Stick, then two. Keep the other participant and the
world they share fixed. Count extra discovery attempts, late or wrong
bytes and changes in what either participant keeps. A convincing
comparison also shows where each pair starts to struggle outside
ordinary use.

- **Reception.** Give the sampler the toughest useful question first.
  Can it resolve a dim, short walker pulse at every point in its cycle,
  across the projected range of components and background light?
  Vary the clock and the lamp through the entire conversation. Compare
  physical margin with what the [reader](main/infrared/read.c) can infer.
- **Transmission.** Price G46, the Game Card and walker windows and the
  940 nm response independently. Check both beams when the player
  [aims between the lenses](docs/hardware/infrared.md).
- **Time.** Measure the compiled loop and whole turns on the
  [simulated K150](sim/README.md). Keep the faster
  [pair experiments](infrared/qualify) honest about work outside the
  measurement loop. Test with competing activity, flash latency, bus
  phase, realistic execution costs and a slower alternative.
- **The game.** Follow a player through pairing, sending, a meeting,
  gifts, return and subsequent play. Check both identities, contents,
  rewards and history across reboots. Interrupt before and after the
  points where either party commits. Preserve the original
  [protocol and its limits](docs/protocol.md#what-a-timeout-can-tell-us).
- **Help with a failed connection.** Check the wiring illustration,
  the message a player sees and the report they can export after a
  failure. Reproduce the recorded decision through the same reader.
  Develop and qualify with generated light and independent scoring.

## Before release

Run the fast checks, the [full comparison](infrared/qualify/assess.py)
and compiled firmware scenarios against the same implementation.
Challenge the result with fresh assembly numbers. Publish the measured
coverage, behavior at the edges and reproduction commands. Lift the
release block on that evidence and verify local packaging.
