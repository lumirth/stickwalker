#!/usr/bin/env python3
"""Check that the optimized IR decoder decides exactly like the reference decoder.

The decoder source builds two ways: normally, and with IR_DECODER_REFERENCE, which
turns off every optimization this check covers. Both builds of ir_verify run the
same Tier 1 cases on the same noise streams. For every case the decoded bytes and a
hash of all decision-making decoder state after every batch must match.

    python3 e2e/ir_equivalence.py                 # all Tier 1 cases, streams 0-3
    python3 e2e/ir_equivalence.py --streams 8 --only "corner|shift"
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
E2E = ROOT / "e2e"


def build(reference: bool) -> Path:
    args = ["cargo", "build", "--quiet", "--release", "--locked", "--bin", "ir_verify"]
    if reference:
        args += ["--features", "reference-decoder"]
    subprocess.run(args, cwd=E2E, check=True)
    return E2E / "target" / "release" / "ir_verify"


def run(binary: Path, stream: int, only: str, out: Path) -> dict[str, str]:
    """Runs one build on one stream; returns each dump file's case label."""
    out.mkdir(parents=True, exist_ok=True)
    env = os.environ | {"IR_ONLY": only, "IR_DUMP": f"{out}/"}
    result = subprocess.run([binary, "--stream", str(stream)], env=env, check=False,
                            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    labels = {}
    for line in result.stdout.splitlines():
        if line.startswith("IR_DUMP "):
            _, job, label = line.split(" ", 2)
            labels[f"{job}.txt"] = label
    return labels


def records(path: Path) -> list[str]:
    return [line for line in path.read_text().splitlines() if line[:2] in ("B ", "D ")]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--streams", type=int, default=4)
    parser.add_argument("--only", default="", help="IR_ONLY filter; empty runs every Tier 1 case")
    parser.add_argument("--keep", type=Path, help="keep the dumps in this directory")
    args = parser.parse_args()
    only = args.only  # an empty filter matches every Tier 1 label

    with tempfile.TemporaryDirectory(prefix="ir-equivalence-") as tmp:
        tmp = args.keep or Path(tmp)
        tmp.mkdir(parents=True, exist_ok=True)
        reference = tmp / "ir_verify_reference"
        shutil.copy2(build(reference=True), reference)
        optimized = tmp / "ir_verify"
        shutil.copy2(build(reference=False), optimized)

        jobs = [(binary, stream, tmp / f"{name}-{stream}")
                for stream in range(args.streams)
                for name, binary in (("reference", reference), ("optimized", optimized))]
        with ThreadPoolExecutor(max_workers=2) as pool:
            labels = {}
            for found in pool.map(lambda job: run(job[0], job[1], only, job[2]), jobs):
                labels |= found

        runs = differing = 0
        for stream in range(args.streams):
            ref_dir, opt_dir = tmp / f"reference-{stream}", tmp / f"optimized-{stream}"
            for case in sorted(os.listdir(ref_dir)):
                runs += 1
                a = records(ref_dir / case)
                other = opt_dir / case
                b = records(other) if other.exists() else []
                if a != b:
                    differing += 1
                    first = next((k for k, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                    print(f"DIFFERENT stream {stream} {labels.get(case, case)} ({case}): first difference at record {first} "
                          f"({a[first] if first < len(a) else '-'} vs {b[first] if first < len(b) else '-'})")
        print(f"IR decoder equivalence: {runs} runs, {differing} differing")
        return 1 if differing or not runs else 0


if __name__ == "__main__":
    sys.exit(main())
