# Changing the receiver

No check catches these; each has been missed here more than once.

- **Judge a change on draws nobody debugged it on.** Score on the held-out seeds and streams in `e2e/heldout.txt`, the journeys, and `e2e/ir_tools/gate.sh` (real captures, bootstrap, the quiet line). The replay corpus is for tracing one case. Every draw in it was fixed one at a time, so passing it says little. Failure seen: a decoder led on the replay corpus (98 failing against 138) and failed real captures, bootstrap and the quiet line that the other passed.
- **Every rule names its physical cause.** A constant or branch whose scope comes from which draws pass means the model under it is wrong. Find that model instead of adding a case. Failure seen: two rescorings of a start in doubt each fixed one draw and broke another, because the doubt came from a floor that flicker had inflated, not from the start.
- **Separate logic from timing by replaying the same readings.** Journey pass/fail moves with code layout and simulator scheduling. Log the run (`STICK_OBS_LOG`) and replay it through both decoders with `e2e/ir_tools/obs_replay.py`; identical output means the difference was timing. Failure seen: one firmware failed a slow-pad journey on 5 of 24 seeds with one simulator build and 1 of 24 with another.
