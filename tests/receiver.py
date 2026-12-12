"""Compare G5 measurement policies and desktop inference on independent light histories."""

import argparse
import os
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

parser = argparse.ArgumentParser(description=__doc__)
mode = parser.add_mutually_exclusive_group()
mode.add_argument(
    "--edges", action="store_true", help="compare pulse edges, framing and dark calibration"
)
mode.add_argument("--headroom", action="store_true", help="probe electrical margin and visibility")
mode.add_argument("--joint", action="store_true", help="combine measurement and stream inference")
mode.add_argument("--cadence", action="store_true", help="compare gate timing and phase inference")
mode.add_argument("--oscillator", action="store_true", help="measure phase in a GPIO feedback loop")
mode.add_argument("--feedback", action="store_true", help="plan electrical actions over possible bytes")
mode.add_argument("--shape", action="store_true", help="move part of the pull into the exposure")
mode.add_argument("--map", action="store_true", help="emit split-pulse phase intervals as CSV")
mode.add_argument(
    "--sweep",
    action="store_true",
    help="cross all byte phases and compare voltage trajectories",
)
args = parser.parse_args()
root = Path(__file__).resolve().parents[1]
with TemporaryDirectory(prefix="stick-receiver-") as tmp:
    binary = Path(tmp) / "receiver"
    subprocess.run(
        [
            os.environ.get("CC", "cc"),
            "-std=c11",
            "-O1",
            "-g",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wpedantic",
            "-fsanitize=address,undefined",
            "-fno-sanitize-recover=all",
            "-Iinfrared",
            "infrared/light.c",
            "infrared/peer.c",
            "infrared/receive.c",
            "infrared/node.c",
            "infrared/stream.c",
            "infrared/phase.c",
            "infrared/joint.c",
            "infrared/headroom.c",
            "infrared/edges.c",
            "tests/receiver/edges.c",
            "tests/receiver/headroom.c",
            "tests/receiver/cadence.c",
            "tests/receiver/joint.c",
            "tests/receiver/shaping.c",
            "tests/receiver/feedback.c",
            "tests/receiver/oscillator.c",
            "infrared/envelope.c",
            "tests/receiver/pad.c",
            "tests/receiver/explore.c",
            "tests/receiver/equality.c",
            "-Itests/peers",
            "tests/peers/hgss.c",
            "tests/receiver/main.c",
            "tests/receiver/world.c",
            "tests/receiver/reference.c",
            "tests/receiver/margin.c",
            "-lm",
            "-o",
            binary,
        ],
        cwd=root,
        check=True,
    )
    flags = [f"--{key}" for key, enabled in vars(args).items() if enabled]
    subprocess.run([binary, *flags], cwd=tmp, check=True)
