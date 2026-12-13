# Contributing

Report bugs and propose changes in [Issues](https://github.com/lumirth/stickwalker/issues). For a device problem, include the firmware version and the steps that reproduce it.

Run the [build checks](docs/building.md#checks) for the code you change. Describe which behavior you exercised and what remains unverified. For save changes, include a recovery case that checks the resulting EEPROM.

For a Connect issue, export the [Desktop report](docs/reports.md)
before the next attempt and describe the result on both screens.
For infrared changes, start with the [operating standard](infrared/standard.md)
and [research guide](infrared/README.md). Develop and qualify with
calculations, generated light and matched simulated exchanges.

For game changes, follow the [native port guide](pokewalker/README.md). Keep ROMs, retail artwork, and personal saves out of commits.

Contributions use the [MIT license](LICENSE). Retain [third-party notices](NOTICE.md).

## Reviewing a change

- Which states can occur, and who owns the resource in each one?
- Which transition releases it on failure, disconnection, or cancellation?
- Where is external data bounded and decoded before anything is overwritten?
- After a dialog or USB reset, how do we know the same device can still accept the command?
- Which test exercises the failure path? Which assumptions could change the result?
