# Connect

Make Connect work with HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers. The user supplies a StickS3 and a BPV10NF between G5
and GND. They should be able to point the two devices at each other, complete
the exchange and walk away with the right data on both sides.

Use the original software, the electrical constraints and the experience of
using the two devices to decide what belongs here. Consult Git history for
specific unanswered questions. There is no comparison against `main`, migration
target for its tests or requirement to reproduce its internals.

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
when Connect returns. Leave sampler and decoder choices open.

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

**Keep the two projects independent through Step 2.5I.** Work in the esp32sim
repository. Choose questions from the K150 schematic, chip and component
specifications and the interfaces available to arbitrary firmware. Write
down predictions, assumptions and alternatives before running each probe.
Use standalone diagnostics, generated workloads and unrelated programs for
both correctness and acceleration checks.

We ran Stickwalker during 2.5D and 2.5E. Both revisions have already
been exposed to the application. Leave the [application pin](sim/Cargo.toml)
at 2.5D. Keep Stickwalker out of further simulator experiments, including
routine regression runs, workload selection and decisions between plausible
models. An unresolved hardware question can stay unresolved.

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

- [ ] Use small LX7 programs to separate instruction throughput, branches,
  exceptions, interrupt masking and entry, and memory stalls. Compare IRAM,
  flash and PSRAM. Check cache line boundaries, cold and warm paths, cache
  disable, both cores and transfers competing for the same resource.
- [ ] Track DMA reads, writes, ownership, FIFO occupancy, overrun and IRQ
  visibility as transfers progress. Interrupt a transfer and change a buffer
  mid-flight. Check arbitration and clock changes under concurrent load.
- [ ] Source parameters and bounds independently. Vary unresolved costs
  and event order where they can change an observation. Keep synthetic
  stress cases separate from claims about real devices.

### G. Complete the K150 interfaces and device variation

- [ ] Finish the [board behavior](docs/hardware/sticks3.md) in the fork.
  Trace PM1 commands, L2 shutdown and restart, reset and retention, IRQ
  routes, wake, component startup and power loss. Exercise display, audio,
  motion, USB and the IR output under load, including their shared buses.
- [ ] Map the exposed pin paths, pulls, thresholds, leakage, capacitance,
  routing, sampling and buffering. Survey GPIO, timers, PCNT, RMT, ADC,
  touch and CPU sampling before choosing what needs deeper modeling.
  Require comparable evidence when eliminating candidates. An unimplemented
  simulator feature tells us nothing about a hardware limit. Keep the external
  BPV10NF on G5, illumination and peers in Stickwalker.
- [ ] Describe coherent individual boards from component evidence.
  Keep each unit's characteristics through a run and across resets.
  Vary clocks, supply, startup and electrical parameters together where
  linked. Vary diode characteristics separately from distance, alignment
  and illumination in Step 4. Preserve the cost of I/O even if the visible
  output is simplified. Leave acoustics, battery chemistry, radio propagation
  and unrelated accessories outside the scope.

### H. Challenge the board without Stickwalker

- [ ] Keep independent diagnostics fast. Sweep event phases, fill buffers,
  collide interrupts, change clock locks and run both cores. Minimize each
  counterexample into a reproducible case. Then combine display DMA, audio,
  motion, flash writes, clock switching and timed pin changes in one
  independently built workload. Measure missed events and lost data.
- [ ] Verify sources, licenses and revisions before choosing unmodified
  programs. Candidates include M5Stack power-off and timer restart,
  microphone and speaker examples, `mongonta0716/M5StickS3_Demo` and
  `martinciu/sticky`. Check specific observable effects and concurrent
  activity. Record unsupported operations even when a program boots.
- [ ] Run in the fork with this repository absent. Challenge the tests with
  broken firmware and broken models. Time full boots separately.

### I. Decide which predictions are defensible

- [ ] For each decision, record its observable, evidence, limits and
  sensitivity to plausible boards and unresolved behavior. If a conclusion
  changes, narrow the uncertainty or leave the question open.
- [ ] Compare fast execution against a finer reference over the relevant
  workloads, including failures and boundary cases. Report differences in
  ordering, missed events and timing as well as runtime. Agreement checks
  the optimization. Independent evidence checks the underlying model.
- [ ] Freeze a specific fork revision together with its independent checks,
  supported predictions and unresolved assumptions. Reproduce the results
  without this checkout or any Stickwalker artifacts.

**Done when** the virtual board can expose limitations and unexpected
capabilities without knowing our intended design. Carry unresolved limits
into Steps 3 and 4. A successful boot alone cannot establish a timing bound.

## 2.6. Test Stickwalker against the frozen board

- [ ] Revisit what each existing scenario asserts. Derive expectations from
  the product requirements and original software. Retire assumptions that
  merely preserve today's behavior. Record the firmware revision, inputs
  and expected observations before the first run against the frozen model.
- [ ] Update the adapter and Cargo pin together. Run the application as a
  held-out workload and report surprises, including broken firmware and
  unsupported behavior. Passing a scenario cannot validate the simulator.
- [ ] If a result is disputed, reproduce the hardware question with a
  minimal standalone probe and independent evidence. Keep firmware,
  simulator and test defects separate. If the evidence cannot distinguish
  them, preserve the uncertainty and the original result.

## 3. Establish what the peers actually require

- [ ] Read the original walker protocol in `pokewalker/upstream/src/support/ir.c`
  and follow the HGSS game code and cartridge interface separately. Document
  who starts each exchange, framing, deadlines, retries, persistence and
  what each side can observe. Mark gaps in the evidence.
- [ ] Start with one timed byte exchange between independent endpoints.
  Run original code where practical. Label any stand-in and limit its claims
  to the behavior it implements. Check both endpoints' final state.
- [ ] Deliver a wrong byte, lose a reply, delay a turn and disconnect around
  commit. Let the endpoint decide what to accept. Verify timeout, retry and
  save behavior, including a lost acknowledgement after one side commits.

**Done when** we can explain a successful exchange and its failure paths
before introducing light. A peer never gets to inspect the intended bytes
to decide whether to accept what it received.

## 4. Find out what the Stick can observe and emit

- [ ] Trace both directions from schematics, component data, ESP32-S3
  documentation and original software in the [source guide](SOURCES.md).
  Separate specified limits, estimates and unknowns. Keep alternative peer
  transceivers plausible where the part identification is uncertain.
- [ ] Work from the shortest useful pulse and tightest turnaround. Compare
  feasible ways to sense the diode on G5, including hardware peripherals
  and CPU sampling. Account for pin routing, capacitance, thresholds, time
  spent blind, clock error, contention and the cost of moving observations.
  Derive transmit timing, beam, drive limits and recovery after our own light.
- [ ] Build the smallest experiment that distinguishes the viable designs.
  Show what reaches the code under weak light, strong light and changing
  background. Identify where different input pulses become indistinguishable.

**Done when** we can justify a receive and transmit design, explain which
information it loses and show it fits the available time and memory.

## 5. Build one working link, then widen the evidence

- [ ] Start with the simplest decoder that can recover a byte from those
  observations. Derive timing from the wire format. Sweep the start phase
  and clock offset. Try silence, isolated pulses, uneven bit patterns and
  adjacent bytes. Check byte values **and arrival times** against an
  independent sender. Distinguish information lost at the pin from a
  decision the decoder got wrong before adding complexity.
- [ ] Carry a complete exchange through emitted pulses, the receiving
  hardware model and production code in both directions. Give the decoder
  only observations the Stick could obtain. Keep the sent data outside the
  receiver for independent checking. Reject ambiguity safely and reacquire.
- [ ] Vary distance, aim, motion and ambient light together in a shared
  scene. Give each device its own clock, electrical characteristics and
  optical path. Keep each unit consistent across an exchange. Try different
  units, including unlike Sticks, and reverse roles where supported.
- [ ] Use an aligned exchange around 5 cm as an ordinary use case. Explore
  closer and farther, approach and wobble. Compare original pairs and Stick
  substitutions in matched conditions. Report both succeeding, either one
  failing and both failing. Investigate implausible original behavior before
  using it to judge the Stick. Keep absolute protocol and save checks.
- [ ] Add model detail only when it could change an engineering decision.
  Vary uncertain assumptions and report when the conclusion changes.
  Keep speculative interference experiments separate from release criteria.
  Fresh cases probe generalization within a model. They cannot validate its
  assumptions or establish a real-world success rate.

**Done when** ordinary exchanges work in both directions for each peer type.
Report completion, elapsed time, retries and incorrect accepts separately.
For a missed exchange that works between originals, identify the first
failing direction and whether the result depends on an uncertain assumption.
Keep those misses visible even when the model predicts a weak signal.

## 6. Restore Connect and qualify the product

- [ ] Run compiled firmware through HGSS pairing, send and return, original
  walker interaction and Stick-to-Stick interaction. Include cancellation,
  interrupted transfers, retry, restart and resuming play. Verify identities,
  rewards and save contents on both sides wherever observable.
- [ ] Keep routine checks fast with focused protocol, signal and storage
  tests. Time them. Reserve full firmware runs for interactions across
  components and broader sweeps for consequential uncertainties. Demonstrate
  that deliberate faults fail the relevant checks before relying on them.
- [ ] Publish the tested conditions, unresolved assumptions and commands.
  Replace the temporary release block with the checks that demonstrate
  these product behaviors. Use source analysis and simulation throughout.
  No hardware runs, new captures or historical replay scores are required.
