#!/usr/bin/env python3
"""Exercise the optics, circuit and serial models without game code or ABI flags."""
import os
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

root = Path(__file__).resolve().parents[1]
with TemporaryDirectory(prefix="stick-optics-") as tmp:
    binary = Path(tmp) / "optics"
    subprocess.run([
        os.environ.get("CC", "cc"), "-std=c11", "-O1", "-g", "-Wall", "-Wextra",
        "-Werror", "-Wpedantic", "-fsanitize=address,undefined", "-fno-sanitize-recover=all",
        "-Iinfrared", "infrared/light.c", "infrared/peer.c", "infrared/serial.c",
        "infrared/node.c", "tests/optics/circuit.c", "tests/optics/receiver.c",
        "-lm", "-o", binary], cwd=root, check=True)
    subprocess.run([binary], cwd=tmp, check=True)
