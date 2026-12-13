# From a flash to a trade

A walker sends a zero with a flash and a one with darkness. Our detector
is a bare photodiode plugged into a digital pin. What would let us say
with confidence that a slot was dark?

At 5 cm a 3.6 mW/sr walker puts 144 µW/cm² on axis. A 1.7 µs flash
can remove 13.46 pC. Sixteen times less light still advances a charged
node by a useful fraction of a microsecond under the right load.
We get to choose that load, the instant to read the pin and how long
to keep listening before committing to a byte.

## Read the book

| Question | Chapter |
| --- | --- |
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
| Does it work together and in time? | [A continuous conversation](conversation.md) |
| What would we build? | [Engineering judgment](design.md) |

For the underlying evidence see [parts and wiring](../docs/hardware/infrared.md),
[identifying the peers](../docs/hardware/peers.md), [the games](../docs/protocol.md)
and the [source archive](../SOURCES.md). [TASKS](../TASKS.md) describes
the work between an experiment and a player using Connect.

## A different instrument on every run

`infrared/run field --first 61001 --count 120 --noise-mv 2` plays
the actual game against a cartridge or original walker. Read one CSV
row as two exchanges in the same surroundings. First give the player
an original and score both ends, then give them a Stick. `g5` and
`partner` are the peak irradiances reaching the two receivers after
substitution, in µW/cm². `wrong` counts raw reader publications that
disagree with the sender, before the game checks the packet.

Change `--timing` to `posted`, `long` or `busy` to reprice the same
operations. Use `--lumped` for the fast constant-capacitance comparison.
Use `fringe` in place of `field` to reduce the original's drive,
widen the beam search and explore weaker Stick transmitters. Pick an
index with `--first N --count 1` to reproduce that pair. [The placements](qualify/field.c)
and [assembly coordinates](qualify/assembly.c) are deterministic. Their
relative frequencies describe coverage of the chosen space.

## Run the lab

From the repository root, use Python 3, Git and a C11 compiler with
address and undefined-behavior sanitizers. The compiled studies also
use Cargo and the [Xtensa toolchain](../docs/building.md#firmware).
The cached PDFs and spectra are needed only to reproduce the source
extractions. [Check the DS worker on ARM](../docs/protocol.md#checking-the-cartridge-on-arm)
using the two pinned source files. No game ROM, save or device is needed.

```sh
infrared/run
infrared/run standard > /tmp/peers.csv
infrared/run conversation envelope
infrared/run compiled
```

Pass multiple names to share a build. The runner creates a temporary
tree and reports the study name on stderr. The default `check` runs
`optics`, `sampling` and `peers` under sanitizers. Longer studies use
optimized builds. Add `--sanitize` to instrument a longer C study.

| Study | Use it to |
| --- | --- |
| `standard`, `turns` | Generate original-pair CSV or inspect every change of speaker, bus cost and residual |
| `conversation`, `life` | Substitute the fast circuit across placements or integrate the curved circuit through selected full sessions |
| `envelope`, `frontier` | Bracket required output and sweep launch phase, or separate erasure, refusal and voltage reserve |
| `compiled`, `assembly` | Collect real guest words for the train reader or exercise packing, APB timing, contention and controls |
| `placement`, `ambient`, `turn` | Run longer compiled studies of reset, background and our own send |
| `headroom`, `edges`, `joint` | Investigate charge bounds, hidden slots and visibility during acquisition |
| `cadence`, `map` | Explore phase arithmetic or export split counts by phase and unit |
| `feedback`, `oscillator`, `shape` | Choose the next load from evidence, let crossings set the clock or move the pull |
| `sweep` | Run the wider desktop sampler comparisons including many of the isolated studies |

## Build a different receiver

Follow one flash across the boundaries. Times in the circuit are µs,
current µA, charge pC, conductance µS, capacitance pF and voltage V.
The reader uses CPU cycles. The walker has a separate integer time grid.

- [Physics](physics/light.h) turns a sender and a path into timed
  irradiance. Substitute a different law in [voltage](physics/voltage.h)
  or add an independent calculation. Check simple limits in
  [isolation](checks/circuit.c) before looking at any decoder.
- [Peers](peers/peer.h) turn light into RXD and serial events. The
  [walker](peers/walker.c) uses verified game code. The [cartridge](peers/hgss.c)
  implements one branch. Give a new peer its own clock and decisions.
- [Instrument](instrument/bank.c) applies a schedule to the node.
  [Placement](instrument/placement.c) chooses settings from answers.
  The [bench adapter](bench/instrument.c) joins these to live illumination.
  For an event-driven instrument schedule its own next event in
  [the session](bench/session.c). A bank of reads is only one possible interface.
- [Reader](reader/listen.h) gets counts, their timing and breaks. Feed
  the same words to competing readers. Test inference independently
  with [constructed records](bench/listener.c). Keep [sender truth](bench/observer.c)
  on the scoring side. A new receiver should get no hints about the
  peer's bytes, chosen gain, phase or the end of a packet.
- [Studies](studies/) isolate mechanisms with extra freedoms. The
  [sampling comparison](studies/sampling.h) gives its controller an
  ideal reset and a timer. These choices belong to that trial. [LX7](lx7/)
  replaces an assumed schedule with assembled instructions executing on
  the independently tested [simulator](../sim/README.md). [Bench](bench/pair.c)
  compares two live endpoints and the final game state.

A good investigation changes one cause while keeping its consequences
together. Move a device and recompute the rays, shadow and return.
Change an instruction and let subsequent actions move. To isolate what
the reader lost, freeze the acquisition and vary only the interpretation.
Try that on a success too. The [same byte at a new phase](conversation.md#what-one-success-can-hide)
can teach more than a much harder test.
