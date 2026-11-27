#!/usr/bin/env python3
"""Run the unified compiled IR optical, decoder, holdout, FAR, and diode verifier."""
from pathlib import Path
import subprocess
import sys

root = Path(__file__).resolve().parent.parent
if not (root / "build/esp32sim/.git").exists():
    subprocess.run([str(root / "e2e/run"), "--prepare-only"], cwd=root, check=True)
cmd = [
    "cargo",
    "run",
    "--quiet",
    "--release",
    "--locked",
    "--manifest-path",
    str(root / "e2e/Cargo.toml"),
    "--bin",
    "ir_verify",
    "--",
    *sys.argv[1:],
]
raise SystemExit(subprocess.run(cmd, cwd=root).returncode)
