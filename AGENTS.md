# Agent rules

How to change Stickwalker without repeating mistakes already made here. Read [CONTRIBUTING.md](CONTRIBUTING.md) and, for the receiver, [docs/infrared-receiver.md](docs/infrared-receiver.md) and [TASKS.md](TASKS.md).

## Rules and what enforces them

| Rule | Enforced by |
| --- | --- |
| A measurement runs on binaries built from the code under test. What builds each binary is listed once, in `e2e/sources.txt`. | `ir_verify` exits 2 before running if it, or `build/firmware` for its CPU and lockstep sections, is older than its sources (`e2e/src/freshness.rs`); `journeys.py` refuses stale firmware (`e2e/freshness.py`). Tests: `cargo test -p stickwalker-e2e freshness`, `python3 e2e/harness_test.py`. |
| Each decoder variant replays through its own binary. | `e2e/ir_replay.py`'s `build()` names a binary by a hash of its sources and flags, so two variants cannot share one. Test: `python3 e2e/harness_test.py`. |
| Debug on draws that do not judge the change. | `ir_verify` refuses `IR_DUMP` / `FAR_DUMP` for the seeds and streams in `e2e/heldout.txt`. To debug one, move it out of that file in the same change, say why, and add a fresh draw. Test: `cargo test -p stickwalker-e2e heldout`. |
| Judge a receiver change on held-out draws, the journeys and `ir_verify`'s host sections (real captures, bootstrap, quiet line), not on the replay corpus: it misses those gates, and every draw in it was fixed one at a time. | Judgment; nothing fails. |
| Every receiver rule names its physical cause. A constant or branch whose scope comes from which draws pass means the model under it is wrong: find that model instead of adding a case. | Judgment; nothing fails. |
| Tell a logic change from timing luck by replaying the same logged readings through both decoders. Journey pass/fail moves with code layout and simulator scheduling. | Judgment; nothing fails. |

`STICK_ALLOW_STALE=1` runs on stale binaries anyway. Use it only when the staleness is known not to matter, and say so in the change.

## When corrected

Fix the mistake and add its rule above. If the rule was already here and nothing enforces it, the mistake is a repeat: enforce it in the same change, as high as it goes (one way to do it, then a check that fails, then a test, then words). Drop a rule once its mistake cannot happen.
