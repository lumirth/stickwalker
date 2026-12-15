# Contributing

Use [Issues](https://github.com/lumirth/stickwalker/issues) for bugs and
proposals. For a device problem, include the firmware version and what
you did. For a Connect problem, tell us what **both screens** showed.
Before trying again or restarting, [export the report](crates/sw-desktop/README.md#diagnostics)
from Desktop. The Stick keeps the latest attempt.

## Find the code and run a check

Start with [how the game runs](docs/architecture.md) and the
[build instructions](docs/building.md). From the repository root,
`tools/check` runs the everyday checks. Choose a group for a shorter
run while editing.

| Change | Where to start | First check |
| --- | --- | --- |
| Original game code | [Native port workflow](pokewalker/README.md) | `tools/check firmware` |
| Controls, motion, display or storage | [Main loop](main/main.c) and [drivers](main/board/) | `tools/check firmware` |
| Desktop or USB | [Device window](crates/sw-desktop/src/device_window.rs) and [host worker](crates/sw-host/src/worker.rs) | `tools/check desktop` |
| Infrared | [From a flash to a trade](infrared/README.md) | `tools/check infrared` |
| Simulated StickS3 | [Board scenarios](sim/README.md#finding-a-scenario) | `tools/check board` with the firmware SDK |
| Documentation and sources | [Source guide](SOURCES.md) | `tools/check docs` |

## Choose evidence for the change

A useful test lets another implementation solve the same problem.
For example, a player who confirms an install after switching devices
should be able to start over on the new Stick. Exercise the switch
while the dialog is open. Check which device, if any, gets a command.

For a save change, interrupt an operation and check the recovered
[EEPROM](docs/storage.md). A successful write alone tells us little
about the next boot. For a game change, try the [compiled firmware](sim/README.md)
from the screen a player would start on.

For infrared work, begin with a working pair of originals. Keep the
placement, lighting and timing as you substitute a Stick. Use the
[operating standard](infrared/standard.md) to choose conditions and
[qualification guide](infrared/qualification.md) to reproduce a
comparison. Keep the physical model independent of the receiver.
If a report suggests a new explanation, try to reproduce the effect
from the components and generated light.

Describe the behavior you changed, the evidence you checked and any
remaining tradeoff. Keep ROMs, retail artwork and personal saves out
of commits. Contributions use the [MIT license](LICENSE). Retain
[third-party notices](NOTICE.md).
