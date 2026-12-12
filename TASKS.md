# Connect

With a StickS3 and a BPV10NF between G5 and GND, a player should be able
to point at a HeartGold or SoulSilver cartridge, an original Pokéwalker or
another Stickwalker and exchange data without hunting for a sweet spot
or holding perfectly still. The player should know when the exchange is
complete, when to try again and whether it's safe to walk away. Both
devices must end up with the right data.

Judge Connect by how readily it finds each peer, how much care it takes to
keep the link, how long the exchange takes and how it handles interruption.
Report every incorrect acceptance even if every other exchange succeeds.
Use the original software, component evidence and matched exchanges between
original devices to set expectations. Consult Git history for specific open
questions. There is no comparison against `main`, migration target for its
tests or requirement to reproduce its internals.

## 1. Cleanup complete

- [x] Remove the receiver, transmit policy, port-specific protocol, trace export,
  simulator, journey orchestration and scoring. Git retains the original evidence.
- [x] Return to the home screen when Connect is selected. Block release builds.
- [x] Keep upstream intact, consolidate boot recovery in the game port, and test
  blank and paired EEPROM recovery independently of the flash journal.
- [x] Keep storage and migration tests, reset diagnostics and USB compatibility.
  Run [build checks](docs/building.md#checks) from clean firmware outputs.

## 1.5. Native port and firmware cleanup complete

- [x] Keep one explicit [native source list](pokewalker/game.txt) and an
  [editing workflow](pokewalker/README.md) that verifies every original file.
- [x] Separate board drivers, controls, settings, screens and USB commands.
- [x] Stop on flash read errors, stage imports on demand and test interrupted
  writes and abandoned uploads independently of the game and infrared.

## 2. Boot and play without infrared complete

- [x] Pin esp32sim. Limit the emulator patch to sleep handoff, RTC interrupt
  clearing and observing SPI writes. Check sleep batching against a run that
  advances one RTC tick at a time.
- [x] Boot the compiled firmware with erased and synthetic paired storage.
  Exercise the physical controls, settings, unavailable Connect, motion,
  sleep, button wake, USB recovery and cold restarts.
- [x] Interrupt USB uploads and reboot at flash erase and program boundaries
  on both sides of bank and journal publication.

[Run the nine scenarios](sim/README.md) independently with no optical setup,
private firmware symbols or previous outputs. Keep these checks independent
of the optical link. Leave sampler and decoder choices open.

## 2.25. Source inventory complete

- [x] Inventory firmware, SDK, emulator experiments, hardware documents and
  original peer software. [Fetch and verify the references](SOURCES.md#local-copies)
  separately from building or running the project.
- [x] Trace the [board](docs/hardware/sticks3.md), [two optical paths](docs/hardware/infrared.md)
  and [peer evidence](docs/hardware/peers.md). Record conflicting evidence,
  operating conditions and open questions.
- [x] Identify [where timing assumptions enter Step 2](docs/hardware/esp32s3.md)
  and choose independent checks for Step 2.5.

## 2.5. Build a reusable StickS3 simulator

The [frozen K150 model and independent checks](https://github.com/lumirth/esp32sim/commit/e7dad98be13aad8c53db1b19e9c1c317e45575c5)
and [decision guide](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-freeze.md)
are the basis for application testing. Earlier revisions through 2.5E saw
Stickwalker. The [application pin](sim/Cargo.toml) stayed at 2.5D during
the independent work that followed, through the end of 2.5I.

Keep simulator experiments independent. Select questions from the K150
schematic, component specifications and interfaces available to arbitrary
firmware. Record predictions, assumptions and alternatives before running
each probe. Use standalone diagnostics, generated workloads and unrelated
programs for correctness and acceleration checks. Keep Stickwalker out of
model selection, routine simulator regression tests and calibration.

### A. Fork esp32sim

- [x] Fork [esp32sim](https://github.com/lumirth/esp32sim) with upstream
  history and license. Review each Step 2 patch change against the source,
  move the necessary behavior into the fork and test it there.
- [x] Pin [Cargo dependencies](sim/Cargo.toml) to a reachable commit and
  document an explicit [local override](sim/README.md#working-on-esp32sim).
  Remove extraction, patching and generated tree checks. Verify both clean
  checkout and local development workflows.

### B. Check individual clock domains and execution costs

- [x] Check [RTC sources, calibration and wake counts](docs/hardware/esp32s3.md#a-clock-discrepancy-that-survives-the-sleep-test).
  Exercise CPU and APB clock switches with LX7 code and an independent
  ESP-IDF lock probe. Check timers, IRQ routing, GPIO levels, watchdogs
  and elapsed time across light sleep.
- [x] Exercise both cores and vary instruction cost, cache fill cost, bus
  contention and DMA delay. Record [which conclusions change](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/docs/k150.md#what-changes-when-execution-costs-change).
  These are sensitivity points. A hard timing guarantee needs evidence
  for the actual path and its worst case.
- [x] Check SPI3 busy, DMA writeback and interrupt order against SCLK.
  Check flash busy, polling, interrupted operations and power-up.
  Check USB frame latching, suspend, disconnect and reset. Enumeration
  is modeled at the level of completed host requests.

### C. Establish the K150 board in esp32sim

- [x] Use one [K150 constructor](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/esp32s3/src/board/k150/mod.rs)
  for independent programs and Stickwalker. Check package, straps,
  normal and download boot, buses, buttons and supply routing.
- [x] Check power-save timing, alternative BMI270 upload sizes, polling,
  corruption, sensor clock and FIFO. Exercise the PM1 key latch, wake
  retry and missed feed, LCD reset and rotation, shared rail loss,
  wrong routes, codec clock and amplifier mode selection.

### D. Earlier application checks

- [x] Move simulated hardware and sleep internals to the fork. Keep user
  actions, the compiled application and outcome checks here.
- [x] [Run the nine cases and three disposable firmware faults](sim/README.md#challenge-the-checks).
  Check the cause of each failure and time application runs separately
  from the component probes. Preserve the [limits of the model](sim/README.md#simulator-boundary).

### E. Put execution, events and sleep on one timeline

B checked costs and clock switching separately. The [timeline probes](https://github.com/lumirth/esp32sim/blob/9eb283dfb9de9e0d4302e1033d50dcbfe05cf3c9/esp32s3/tests/timeline.rs)
exercise their interaction. A host pause exposed a different shared-memory
result, and a sleeping pulse counter replayed an edge on wake. Both now
have regression tests.

- [x] Use one clocked S3 scheduler for LX7 snippets and independent ROM boots.
  Carry outstanding CPU work across host stops, frequency changes and sleep.
  Track elapsed time independently of each core's next instruction.
- [x] Schedule pin transitions in elapsed time. Check closely spaced edges,
  interrupt delivery, waiting cores, simultaneous events and sleep entry
  and wake. Distinguish an edge reaching the pin from code seeing it.
- [x] Compare single steps, split runs and accelerated runs where they
  promise the same observations. [Boot Hello World and the dual-core IDF probe](https://github.com/lumirth/esp32sim/blob/9eb283dfb9de9e0d4302e1033d50dcbfe05cf3c9/esp32s3/tests/k150.rs).
  Report sensitivity separately from timing accuracy.
- [x] Rebuild from an export of the fork with an empty target directory
  and offline Cargo. The 45 clock, timeline, serial, sleep and K150 checks
  passed with the S3 ROM, Hello World images and prebuilt IDF lock probe.
  This verifies that the tests run independently of Stickwalker. It cannot
  undo the earlier exposure to the application.

### F. Establish credible execution and memory costs

- [x] Use small LX7 programs to separate instruction throughput, branches,
  exceptions, interrupt masking and entry, and memory stalls. Compare IRAM,
  flash and PSRAM. Check cache line boundaries, cold and warm paths, cache
  disable, both cores and transfers competing for the same resource.
- [x] Track DMA reads, writes, ownership, FIFO occupancy, overrun and IRQ
  visibility as transfers progress. Interrupt a transfer and change a buffer
  mid-flight. Check arbitration and clock changes under concurrent load.
- [x] Source parameters and bounds independently. Vary unresolved costs
  and event order where they can change an observation. Keep synthetic
  stress cases separate from claims about real devices.

The fork's [execution and DMA experiments](https://github.com/lumirth/esp32sim/blob/1a7efd6414ae60af06f4cd32a0933a8c209e9370/docs/s3-service.md)
found that port contention could change a transmitted byte and event order
could decide an overrun. The optional profile covers SPI3 and memory copies.
It leaves exact pipeline timing and cache coherence open. Check each new
peripheral path on its own merits.

### G. Complete the K150 interfaces and device variation

- [x] Check the [modeled board paths](docs/hardware/sticks3.md) in the fork.
  Trace PM1 commands, L2 shutdown and restart, reset and retention, IRQ
  routes, wake, component startup and power loss. Exercise display, audio,
  motion, USB and the IR output under load, including their shared buses.
- [x] Map the exposed pin paths, pulls, thresholds, leakage, capacitance,
  routing, sampling and buffering. Survey GPIO, timers, PCNT, RMT, ADC,
  touch and CPU sampling before choosing what needs deeper modeling.
  Require comparable evidence when eliminating candidates. An unimplemented
  simulator feature tells us nothing about a hardware limit. Keep the external
  BPV10NF on G5, illumination and peers in Stickwalker.
- [x] Describe coherent individual boards from component evidence.
  Keep each unit's characteristics through a run and across resets.
  Vary clocks, supply, startup and electrical parameters together where
  linked. Vary diode characteristics separately from distance, alignment
  and illumination in Step 4. Preserve the cost of I/O even if the visible
  output is simplified. Leave acoustics, battery chemistry, radio propagation
  and unrelated accessories outside the scope.

The [rail and reset tests](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-power.md)
and [input experiments](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-inputs.md)
scope the results. G5 pad and PCNT tests cover selected paths. Capture,
ADC, touch and dedicated GPIO need independent work before ranking them.
PM1 scan phase, leakage and thresholds are sensitivity inputs.

### H. Challenge the board without Stickwalker

- [x] Keep independent diagnostics fast. Sweep event phases, fill buffers,
  collide interrupts, change clock locks and run both cores. Minimize each
  counterexample into a reproducible case. Then combine display DMA, audio,
  motion, flash writes, clock switching and timed pin changes in one
  independently built workload. Measure missed events and lost data.
- [x] Verify sources, licenses and revisions before choosing unmodified
  programs. Candidates include M5Stack power-off and timer restart,
  microphone and speaker examples, `mongonta0716/M5StickS3_Demo` and
  `martinciu/sticky`. Check specific observable effects and concurrent
  activity. Record unsupported operations even when a program boots.
- [x] Run in the fork with this repository absent. Challenge the tests with
  broken firmware and broken models. Time full boots separately.

The [mixed workload and program controls](https://github.com/lumirth/esp32sim/blob/b97347db/docs/k150-challenge.md)
include IDF GPIO and two unmodified sticky examples. Microphone receive
remains unsupported. Speaker traffic alone cannot establish audio quality.

### I. Decide which predictions are defensible

- [x] For each decision, record its observable, evidence, limits and
  sensitivity to plausible boards and unresolved behavior. If a conclusion
  changes, narrow the uncertainty or leave the question open.
- [x] Compare fast execution against a finer reference over the relevant
  workloads, including failures and boundary cases. Report differences in
  ordering, missed events and timing as well as runtime. Agreement checks
  the optimization. Independent evidence checks the underlying model.
- [x] Freeze a specific fork revision together with its independent checks,
  supported predictions and unresolved assumptions. Reproduce the results
  without this checkout or any Stickwalker artifacts.

**Done when** the virtual board can expose limitations and unexpected
capabilities without knowing our intended design. Carry unresolved limits
into Steps 3 and 4. A successful boot alone cannot establish a timing bound.

## 2.6. Test Stickwalker against the frozen board

- [x] Revisit what each existing scenario asserts. Derive expectations from
  the product requirements and original software. Retire assumptions that
  merely preserve today's behavior. Record the firmware revision, inputs
  and expected observations before the first run against the frozen model.
- [x] Update the adapter and Cargo pin together. Run the application as a
  held-out workload and report surprises, including broken firmware and
  unsupported behavior. Passing a scenario cannot validate the simulator.
- [x] If a result is disputed, reproduce the hardware question with a
  minimal standalone probe and independent evidence. Keep firmware,
  simulator and test defects separate. If the evidence cannot distinguish
  them, preserve the uncertainty and the original result.

[The first trial](sim/held-out.md) records the original expectations,
two failures and the follow-up tests. A sleep check overlooked a minute
counter in the original game. Desktop could time out while the last page
of a recovery import was still publishing. The corrections are in the
application harness and Desktop. The firmware and frozen model are unchanged.

## 3. Peer requirements and first timed exchanges complete

- [x] Read the original walker protocol in `pokewalker/upstream/src/support/ir.c`
  and follow the HGSS game code and cartridge interface separately. Document
  who starts each exchange, framing, deadlines, retries, persistence and
  what each side can observe. Mark gaps in the evidence.
- [x] Start with one timed byte exchange between independent endpoints.
  Run original code where practical. Label any stand-in and limit its claims
  to the behavior it implements. Check both endpoints' final state.
- [x] Deliver a wrong byte, lose a reply, delay a turn and disconnect around
  commit. Let the endpoint decide what to accept. Verify timeout, retry and
  save behavior, including a lost acknowledgement after one side commits.

[Peer evidence and experiments](docs/protocol.md) · `python3 tests/peers.py`

Two native instances of the walker task finish a trade in 53 bursts from
the heard probe. Cancelling bit errors can persist in history despite success.
Losing the last reply leaves only one reward, and reconnecting does not
repair it. Compare each save independently of the endpoints' acceptance
decisions. Keep intended bytes outside the receiver.

The US HGSS stand-in covers discovery and a registration refusal. Joining
two consecutive writes changes the result. Carry both spacing hypotheses
into Step 4. Full DS transactions and persistent DS saves remain outside
this experiment.

## 4. Understand the physical channel in both directions

Steps 4–7 are one investigation. A decoding ambiguity can send us back to
the circuit. A better measurement can make a simpler decoder possible.
Keep the questions open until we can explain the tradeoffs. The techniques
below are candidates. Record why we pursue or set aside each promising one.

- [ ] Trace [both optical paths](docs/hardware/infrared.md) from the
  [source guide](SOURCES.md) and Step 3 timing. Separate specifications,
  estimates and unknowns. Keep plausible alternatives for the
  [peer transceivers](docs/hardware/peers.md) and their buffering.
- [ ] Model a shared scene with separate emitters, windows, receivers and
  clocks. Vary distance, aim, motion and background. Keep unit properties
  consistent across a run. Vary the external diode independently of the
  board and scene. Reproduce the same scene with different endpoints.
- [ ] Follow incident light through photocurrent and stored charge at G5.
  Account for bias, capacitance, pulls, leakage and loading by the Stick.
  Carry the node state across drive, release and measurement. Check charge
  conservation in the ideal limit, then examine saturation, recovery,
  pulses split across windows and pulses hidden during active drive.
- [ ] Follow G46 through the switched supply, driver and emitter to the
  peer. Bound drive, pulse timing, spectrum, beam and turnaround. Investigate
  peer response at the Stick's wavelength and recovery from our own light.
  Keep uncertain optical sensitivity explicit in each direction.

**Done when** we can follow a timed transmission to each receiving node,
explain where two inputs could already look alike and name the assumptions
that could change that conclusion. Keep several ways of measuring G5 open.

## 5. Find out what we can measure

- [ ] Compare feasible ways to operate the same diode and pad. Investigate
  charge integration, discharge timing, threshold crossings and sampled
  voltage. Map each to possible S3 implementations using the pin survey
  from 2.5G. Include CPU-driven sequences and peripheral combinations.
- [ ] Describe what each observation tells us mathematically. For example,
  what range of charge is consistent with a threshold crossing between two
  reads? What does no crossing tell us? Account for the acquisition window,
  timing uncertainty, quantization, clipping, rearm and lost observations.
  Preserve the distinction between seeing darkness and being blind.
- [ ] Track when a measurement changes the circuit, when the result becomes
  available to code and what it costs to move and buffer it. Sweep the
  phase of the shortest useful pulse through the entire measurement cycle.
  Try weak and strong light, changing background and adjacent pulses.
- [ ] Compare access to ideal incident light, the electrical trajectory and
  each feasible observation stream on the same inputs. Use ideal values
  only in explicitly labeled diagnostic experiments. Keep the decoder
  interface open to different representations and sampling decisions.

**Done when** each viable method has a concrete measurement schedule,
a description of its uncertainty and blind intervals, and examples that
distinguish its capabilities from the others. Carry unresolved options
forward where the evidence cannot separate them.

## 6. Discover what information is recoverable

- [ ] Build a computationally unconstrained desktop decoder. Spend as much
  computation as useful on small questions. Explore sequence estimation
  that keeps competing explanations of clock, phase, background, strength,
  bit values and byte alignment until later evidence distinguishes them.
  Compare with a simple baseline on the same observations.
- [ ] Separate computation time from available evidence. Give the desktop
  decoder only observations available by each decision time, including
  the last safe reply time from Step 3. Repeat with more lookahead and
  with the whole transmission. Track how long it takes to distinguish a
  byte, how accurately we can place it in time and when to decline a guess.
  Check that changing the future cannot change a decision already due.
- [ ] Search for different transmissions or plausible conditions that
  yield indistinguishable observations through the deadline. Start with
  the [walker's wire byte](docs/hardware/peers.md) `0x56` and an altered
  byte `0x57`. Sweep the one differing pulse across blind intervals. Extend
  to silence, isolated pulses, uneven bit patterns, neighboring bytes,
  clock drift and false alignments.
  For noisy measurements, examine overlap across repeated trials.
- [ ] Compare decoding with and without protocol knowledge. Try unexpected
  legal messages, near matches, truncated frames, corruption and silence
  where a reply is expected. Measure wrong accepts separately from misses.
  Check decoded values and arrival times against the independent sender.
  Keep sent data, true timing and hidden scene parameters out of the receiver.
- [ ] Challenge the decoder with plausible electrical, optical and noise
  models that differ from the ones it assumes. Hold some alternatives
  and fresh units aside during development. Record changes in conclusions.

**Done when** we can show what is recoverable for each promising measurement
strategy, how that changes with decision time and which ambiguities remain.
A successful reconstruction demonstrates a possibility under the stated
conditions. A failed search leaves the question open. A claim of impossibility
needs an argument that covers the allowed observations and decisions.

## 7. Design the measurement and decoder together

- [ ] Begin with no lock on phase or clock. Compare a fixed schedule with
  one that uses earlier observations to choose the next action. Investigate
  synchronous charge sampling, background measurements between likely
  pulses and scheduling recharge where it costs the least information.
- [ ] Take an ambiguity from Step 6. Find a measurement that would separate
  the competing explanations. Could the Stick know to take it in time?
  Include the delay to decide, change the pad state and acquire a result.
  Rerun the circuit for each policy because each action changes later
  observations. Keep future evidence out of every sampling decision.
- [ ] Exercise acquisition, tracking, loss of lock, abrupt changes in
  strength, wrong initial hypotheses and reacquisition after transmitting.
  Check whether following a mistaken prediction hides evidence of the error.
  Compare with the fixed schedule under the same scenes and deadlines.
- [ ] Revisit Steps 4–6 when a different bias, schedule or representation
  could resolve a consequential miss. Stop refining a model when further
  detail cannot change the choice. Keep the smallest distinguishing cases.

**Done when** we can justify which receiver designs to implement on the S3
and explain what each buys in acquisition, reliability, false accepts and
turnaround. A fixed sampler and a small decoder can win on this evidence.

## 8. Fit the design to the Stick

- [ ] Derive time and memory budgets from peer deadlines, peripheral limits
  and concurrent board work. Include the cost of deciding the next sample,
  servicing buffers, switching to transmit and preparing the reply.
- [ ] Simplify the promising desktop approaches. Try bounded history,
  fewer competing interpretations, cheaper arithmetic or hardware assistance
  where useful. Remove one source of complexity at a time and measure what
  is lost. Keep the simplest design that preserves the needed behavior.
- [ ] Compare the bounded algorithm with the desktop result on identical
  observations up to the same deadline. Then run compiled code with the
  circuit responding to its actual actions. Vary clock, interrupt, cache,
  DMA and scheduling assumptions under realistic concurrent work.
- [ ] Implement transmission and turnaround within the supported electrical
  limits. Check emitted timing, the peer's observations and the first
  usable receive window after our own transmission.

Use the first divergence to choose the next experiment.

| Observation | Next question |
| --- | --- |
| Different inputs look alike by the deadline | Could another measurement or earlier action separate them? |
| Only later evidence resolves the ambiguity | Can we decide later, change acquisition or safely retry? |
| Only the desktop decoder succeeds with evidence available by the deadline | Which simplification discarded useful evidence? |
| Both succeed offline and compiled code misses | When did execution, sampling, buffering or delivery first diverge? |
| All attempted decoders miss | What remains untested in the channel, measurements or inference? |

**Done when** the compiled design meets the justified budgets and we can
explain the remaining losses. Take a missed budget back to the relevant
research step. Document any assumption that changes the design choice.

## 9. Qualify the link against its peers

- [ ] Before judging the Stick, define ordinary use for each pairing from
  the intended player experience and the evidence for both original peers.
  Record expected outcomes and which uncertainties could change them.
  Keep scenes where originals succeed even if the Stick struggles.
- [ ] Run complete exchanges through independent senders, emitted light,
  receiving hardware and production code. Check both directions with HGSS
  cartridges, original walkers and other Sticks. Include unlike Sticks
  and reverse roles where supported. Check bytes, arrival and decision
  times, replies, rejection of ambiguity and recovery.
- [ ] Begin around 5 cm with ordinary alignment. Explore closer and farther,
  approach, wobble, brief loss of aim and changing background. Find where
  each direction starts to fail. Use matched original pairs and Stick
  substitutions. Report both succeeding, either succeeding alone and both
  failing. Investigate implausible original behavior before drawing conclusions.
- [ ] For every miss where originals succeed, identify the first failing
  direction and use Step 8 to investigate it. Keep weak-signal misses visible.
  Check absolute protocol and save correctness even when originals fail.
- [ ] Report first-attempt completion, time to acquire, total elapsed time,
  retries, missed exchanges and incorrect accepts separately by peer and
  condition. Separate plausible use from synthetic stress. Show which
  findings survive alternative models. Simulation cannot establish a
  real-world success rate.

**Done when** ordinary exchanges complete in both directions for each peer
type and we can explain the practical differences in aim, range, movement
and waiting time across the modeled conditions. Flag unresolved gaps in
peer behavior or model support that could change a release decision.

## 10. Make Connect easy to use and safe to interrupt

- [ ] Follow the player's experience from selecting Connect to resuming play.
  Make progress, completion, cancellation and the next useful action clear.
  Base feedback on what the device actually knows. Check what the player
  sees when the other device is absent, moves away or stops replying.
- [ ] Run compiled firmware through HGSS pairing, send and return, original
  walker interaction and Stick-to-Stick exchanges. Verify identities,
  rewards and save contents on both sides wherever observable. Interrupt
  around each commit, lose the final acknowledgement, retry and restart.
  Check that a player can recover without duplicate rewards or lost progress.
- [ ] Keep routine protocol, signal and storage checks fast. Time them.
  Reserve expensive desktop searches for consequential ambiguities and
  full firmware runs for interactions across components. Demonstrate that
  deliberate faults fail the relevant checks before relying on them.
- [ ] Publish the tested conditions, unresolved assumptions and commands.
  Use source analysis and simulation throughout. No hardware runs, new
  captures or historical replay scores are required.

**Done when** a player can complete ordinary exchanges, understand the
outcome and recover safely from interruptions with each supported peer.
Replace the temporary release block only when the link evidence and
product checks support those claims.
