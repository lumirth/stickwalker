#!/usr/bin/env python3
"""Gate on the receiver requirements (docs/infrared-requirements.md).

Every gate must pass on every stream: one noise stream is one draw, so a gate
that passes on one and fails on another fails.

    python3 e2e/infrared.py --quick   # CI: fewer joint draws, 1 s of quiet line, streams 0-3
    python3 e2e/infrared.py           # release: the full run on the held-out draws

The full run scores the held-out streams and joint seeds in e2e/heldout.txt,
which nobody debugs against, and runs the CPU gate when build/firmware is there.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import re
import subprocess
import sys

root = Path(__file__).resolve().parent.parent


def heldout() -> list[tuple[int, str]]:
    """Held-out (stream, joint seed) pairs."""
    section, seeds, streams = None, [], []
    for line in (root / "e2e/heldout.txt").read_text().splitlines():
        line = line.split("#", 1)[0].strip()
        if line.startswith("["):
            section = line
        elif line and section == "[joint_seeds]":
            seeds.append(line)
        elif line and section == "[streams]":
            streams += [int(s) for s in line.split()]
    return list(zip(streams, seeds))


def main() -> int:
    args = sys.argv[1:]
    quick = "--quick" in args
    if not (root / "build/esp32sim/.git").exists():
        subprocess.run([str(root / "e2e/run"), "--prepare-only"], cwd=root, check=True)
    subprocess.run(["cargo", "build", "--quiet", "--release", "--locked", "--manifest-path",
                    str(root / "e2e/Cargo.toml"), "--bin", "ir_verify"], cwd=root, check=True)
    binary = root / "e2e/target/release/ir_verify"
    if "--help" in args or "-h" in args:
        print(__doc__, flush=True)
        return subprocess.run([str(binary), "--help"], cwd=root).returncode
    # ir_verify refuses a stale build/firmware itself (e2e/src/freshness.rs).
    draws = [(s, None) for s in range(4)] if quick else heldout()

    def run(draw: tuple[int, str | None]) -> tuple[int, str]:
        stream, seed = draw
        env = dict(os.environ, **({"IR_JOINT_SEED": seed} if seed else {}))
        result = subprocess.run([str(binary), *args, "--stream", str(stream)], cwd=root,
                                capture_output=True, text=True, env=env)
        if result.returncode not in (0, 1):
            raise SystemExit(f"ir_verify --stream {stream} stopped:\n{result.stdout[-2000:]}{result.stderr[-2000:]}")
        return result.returncode, result.stdout

    with ThreadPoolExecutor(max_workers=len(draws)) as pool:
        results = list(pool.map(run, draws))
    failed = 0
    for (stream, seed), (code, output) in zip(draws, results):
        summary = next((l for l in output.splitlines() if l.startswith("TIER 1 CONTRACT")), "no Tier 1 result")
        print(f"stream {stream}{f' seed {seed}' if seed else ''}: {summary}")
        for line in output.splitlines():
            if re.search(r"\bFAIL\b|DIVERGED", line) and not line.lstrip().startswith(("HOLDOUT FAIL", "FAR FAIL")):
                print(f"  {line.strip()}")
        failed += code != 0
    print(f"IR gate: {'FAIL' if failed else 'PASS'} ({failed} of {len(draws)} streams failing)")
    return 1 if failed else 0


if __name__ == "__main__":
    raise SystemExit(main())
