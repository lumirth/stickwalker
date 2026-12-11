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

### A. Fork esp32sim

- [x] Fork [esp32sim](https://github.com/lumirth/esp32sim) with upstream
  history and license. Review each Step 2 patch change against the source,
  move the necessary behavior into the fork and test it there.
- [x] Pin [Cargo dependencies](sim/Cargo.toml) to a reachable commit and
  document an explicit [local override](sim/README.md#working-on-esp32sim).
  Remove extraction, patching and generated tree checks. Verify both clean
  checkout and local development workflows.

### B. Establish time and execution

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

### C. Build the board in esp32sim

- [x] Use one [K150 constructor](https://github.com/lumirth/esp32sim/blob/316e036e3f6202b19f02af578d1471c00d74882c/esp32s3/src/board/k150/mod.rs)
  for independent programs and Stickwalker. Check package, straps,
  normal and download boot, buses, buttons and supply routing.
- [x] Check power-save timing, alternative BMI270 upload sizes, polling,
  corruption, sensor clock and FIFO. Exercise the PM1 key latch, wake
  retry and missed feed, LCD reset and rotation, shared rail loss,
  wrong routes, codec clock and amplifier mode selection.
- [ ] Complete the remaining [board behavior](docs/hardware/sticks3.md)
  as independently specified. PM1 system commands, L2 shutdown and
  restart, full IRQ and wake routing, and codec signal processing remain
  open. The IR model currently stops at the powered gate. The external
  diode, scene and peers belong here in Stickwalker.

### D. Challenge the product

- [x] Move simulated hardware and sleep internals to the fork. Keep user
  actions, the compiled application and outcome checks here.
- [x] [Run the nine cases and three disposable firmware faults](sim/README.md#challenge-the-checks).
  Check the cause of each failure and time application runs separately
  from the component probes. Preserve the [limits of the model](sim/README.md#simulator-boundary).

Before using the simulator to choose a receiver, check any conclusion
that depends on unbounded execution costs, progressive DMA reads, or an
unmodeled pin or rail transition. A successful boot cannot settle these.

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
