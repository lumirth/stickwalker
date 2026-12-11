# Connect

Make Connect work with HeartGold and SoulSilver cartridges, original Pokéwalkers
and other Stickwalkers. The user supplies a StickS3 and a BPV10NF between G5
and GND. They should be able to point the two devices at each other, complete
the exchange and walk away with the right data on both sides.

Use the original software, the electrical constraints and the experience of
using the two devices to decide what belongs here. Consult Git history for
specific unanswered questions. There is no comparison against `main`, migration
target for its tests or requirement to reproduce its internals.

Make the cleanup independently reviewable. Leave the choice of sampler,
decoder and simulation architecture open until the later steps.

## 1. Clear out the implementation and its assumptions

- [ ] Confirm the pre-cleanup commit and tracked capture descriptions are
  recoverable. Protect local ROMs, personal saves and ignored inputs. Make
  changes to tracked files deliberately, especially under `e2e/`.
- [ ] Temporarily make Connect unavailable in development builds. Trying it
  must return safely to the game without opening the link, taking ownership
  of the EEPROM or changing pairing. Block firmware releases with a clear
  explanation until Connect is ready.
- [ ] Remove `main/infrared/` as a unit, including its local instructions,
  sampler, decoder, transmit policy, instrumentation and build options. Remove
  the link-specific scheduling in `main/main.c` and the port's bespoke IR
  implementation in `pokewalker/port/drivers/ir.c`. Update both
  `main/CMakeLists.txt` and `pokewalker/sources.cmake`. Keep the original
  `pokewalker/upstream/` intact. Preserve the game lifecycle, USB save
  transfers, flash journal and recovery. Check shared callers before cutting.
- [ ] Retire decoder snapshots and replay all the way through firmware,
  management USB, `sw-host` and Desktop. Preserve useful device diagnostics
  and compatibility with released devices. Check that an unavailable trace
  never leaves a broken button or prevents reading a save.
- [ ] Empty the tracked simulator and test harness except for independently
  useful storage tests, migration fixtures, their provenance and required
  notices. Remove the journey graph, peers, optical models, scoring,
  held-outs, captures, replay tools, emulator patch and receiver-specific
  tooling outside `e2e/`. Leave the historical evidence together in Git.
  Don't keep a second implementation behind a switch.
- [ ] Remove the superseded receiver requirements and update build scripts,
  CI, release jobs, contributor guidance and user docs in the same pass.
  Decouple `tools/lint_text.py` from the deleted seed list. Keep unrelated
  checks running and state which coverage is temporarily missing.

**Review point.** Build from clean outputs with `tools/build.sh build`. Run
`python3 e2e/storage.py`, `cargo test --locked --workspace`,
`cargo clippy --locked --workspace --all-targets -- -D warnings` and
`python3 tools/lint_text.py`. Verify the release block. The tree should build
without a receiver, its fixtures or a previously patched simulator. Record
what still needs a running firmware test in step 2.

## 2. Boot and play without infrared

- [ ] Start from pinned upstream esp32sim. Bring over only the board support
  and emulator changes required by a concrete behavior. Give timing changes
  an independent justification. Check that performance shortcuts preserve
  observable behavior and elapsed device time.
- [ ] Boot the compiled firmware from an empty device and from a known
  synthetic paired save. Exercise controls, motion, settings, sleep, button
  wake, USB recovery and restart. Check the screen, saved state and host
  responses. Try unavailable Connect and confirm the same game can resume.
- [ ] Interrupt writes at flash operations. Check recovery before and after
  publication. Keep an explicit test for USB import interrupted mid-transfer.

**Done when** each scenario runs on its own, with no optical setup, private
receiver symbols or dependency on another journey's output. Keep this true
when Connect returns.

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
  documentation and original software. Use the local hardware notes
  (`~/Desktop/stickwalker-hardware-notes/NOTES.md`) as leads.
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
