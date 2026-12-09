#!/usr/bin/env python3
"""Gate on the IR verifier across several independent noise streams.

A single noise realization makes the Tier 1 contract a draw from a distribution:
the same decoder passes on one stream and misses a byte on another. So every
Tier 1 failure is named and counted across a fixed set of streams, and compared
with e2e/ir_baseline.json, which lists the known weak cases and on how many of
those streams each may fail. Anything new, anything failing more often, or any
failure that cannot be named fails the gate. The streams are fixed, so results
only change when the code does; after an intended change, re-record with
--record and review the baseline diff.

    python3 e2e/infrared.py --quick           # CI gate
    python3 e2e/infrared.py --quick --record  # accept the current results
"""
from concurrent.futures import ThreadPoolExecutor
import json
from pathlib import Path
import re
import subprocess
import sys

root = Path(__file__).resolve().parent.parent
BASELINE = root / "e2e/ir_baseline.json"
STREAMS = range(4)

NAMED = [
    re.compile(r"^\s+TIER1 FAIL (?P<name>.+?) \(cliff="),
    re.compile(r"^\s+(?P<kind>STRUCTURAL|SWEEP|LOCKSTEP|HEADROOM) FAIL \[(?P<name>.+?)\]"),
    re.compile(r"^\s+(?P<name>[^:]+?): (?:FAIL|DIVERGED)\b"),
]
TIER1 = re.compile(r"^TIER 1 CONTRACT .*fails=(?P<fails>\d+)")


def failures(output: str) -> tuple[set[str], int]:
    """Named Tier 1 failures in one run, and how many failures went unnamed."""
    names, total = set(), None
    for line in output.splitlines():
        if line.lstrip().startswith(("HOLDOUT FAIL", "FAR FAIL")):
            continue  # Tier 2 telemetry, reported but not gated
        if match := TIER1.match(line):
            total = int(match["fails"])
            continue
        for pattern in NAMED:
            if match := pattern.match(line):
                kind = match.groupdict().get("kind")
                names.add(f"{kind.lower()}: {match['name']}" if kind else match["name"])
                break
    if total is None:
        raise SystemExit("ir_verify did not report a Tier 1 result:\n" + output[-2000:])
    return names, max(0, total - len(names))


def main() -> int:
    args = [a for a in sys.argv[1:] if a != "--record"]
    record = "--record" in sys.argv[1:]
    if not (root / "build/esp32sim/.git").exists():
        subprocess.run([str(root / "e2e/run"), "--prepare-only"], cwd=root, check=True)
    subprocess.run(["cargo", "build", "--quiet", "--release", "--locked", "--manifest-path",
                    str(root / "e2e/Cargo.toml"), "--bin", "ir_verify"], cwd=root, check=True)
    binary = root / "e2e/target/release/ir_verify"
    # The lockstep section runs build/firmware's sampler.
    if (root / "build/firmware/stickwalker.elf").exists():
        sys.path.insert(0, str(root / "e2e"))
        from freshness import require_fresh_firmware
        require_fresh_firmware(root / "build/firmware", root)

    def run(stream: int) -> str:
        result = subprocess.run([str(binary), *args, "--stream", str(stream), "--baseline"],
                                cwd=root, capture_output=True, text=True)
        if result.returncode != 0:
            raise SystemExit(f"ir_verify --stream {stream} crashed:\n{result.stdout[-2000:]}{result.stderr[-2000:]}")
        return result.stdout

    with ThreadPoolExecutor(max_workers=len(STREAMS)) as pool:
        outputs = list(pool.map(run, STREAMS))
    counts: dict[str, int] = {}
    for stream, output in zip(STREAMS, outputs):
        names, unnamed = failures(output)
        if unnamed:
            names.add("unnamed Tier 1 failure")
        for name in names:
            counts[name] = counts.get(name, 0) + 1
        summary = next(l for l in output.splitlines() if TIER1.match(l))
        print(f"stream {stream}: {summary.split(': ', 1)[1]}")
        for name in sorted(names):
            print(f"  {name}")

    if record:
        known = dict(sorted(counts.items()))
        BASELINE.write_text(json.dumps({"streams": len(STREAMS), "known": known}, indent=2) + "\n")
        print(f"Recorded {len(known)} known case(s) in {BASELINE.relative_to(root)}")
        return 0

    baseline = json.loads(BASELINE.read_text()) if BASELINE.is_file() else {"streams": len(STREAMS), "known": {}}
    if baseline.get("streams") != len(STREAMS):
        raise SystemExit(f"{BASELINE.name} was recorded over {baseline.get('streams')} streams, not {len(STREAMS)}")
    known = baseline["known"]
    worse = {n: c for n, c in counts.items() if c > known.get(n, 0)}
    better = {n: c for n, c in known.items() if counts.get(n, 0) < c}
    for name, count in sorted(better.items()):
        print(f"IMPROVED {name}: {counts.get(name, 0)}/{len(STREAMS)} streams (baseline {count}); re-record to lock it in")
    for name, count in sorted(worse.items()):
        print(f"REGRESSED {name}: {count}/{len(STREAMS)} streams (baseline {known.get(name, 0)})")
    print(f"IR gate: {'FAIL' if worse else 'PASS'} ({len(counts)} failing case(s) across {len(STREAMS)} streams, "
          f"{len(known)} known)")
    return 1 if worse else 0


if __name__ == "__main__":
    raise SystemExit(main())
