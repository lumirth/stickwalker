#!/usr/bin/env python3
"""Replay a Desktop Connect report using this checkout's socket check, calibration and reader."""

import argparse
import ctypes as c
import json
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

ROOT = Path(__file__).resolve().parents[1]
START = '<script type="application/json" id="swir">'
RING = 16384


class DiodeReading(c.Structure):
    _fields_ = [("cycles", c.c_uint16 * 6), ("state", c.c_uint8), ("bias", c.c_uint8)]


class Exposure(c.Structure):
    _fields_ = [(key, c.c_int) for key in "start middle finish before during after stride".split()]

    def values(self):
        return [getattr(self, key) for key, _ in self._fields_]


class Receiver(c.Structure):
    _fields_ = [
        ("gate", Exposure),
        ("period", c.c_uint),
        ("quiet", c.c_uint),
        ("spread", c.c_uint),
        ("min_after", c.c_int),
        ("max_after", c.c_int),
        ("duty", c.c_int),
    ]

    def values(self):
        return dict(gate=self.gate.values(), period=self.period, quiet=self.quiet, spread=self.spread)


Probe = c.CFUNCTYPE(None, c.c_void_p, Exposure, c.POINTER(c.c_uint16))


def reader(folder):
    lib = Path(folder) / "radio.so"
    subprocess.run(
        [os.environ.get("CC", "cc"), "-std=c11", "-O2", "-fPIC", "-shared",
         "-Ipokewalker/include", "main/infrared/aim.c", "main/infrared/read.c", "-o", lib],
        cwd=ROOT, check=True,
    )
    radio = c.CDLL(str(lib))
    radio.diode_state.argtypes = [c.POINTER(DiodeReading)]
    radio.ir_aim.argtypes = [c.POINTER(Receiver), c.c_int, Probe, c.c_void_p]
    radio.ir_aim.restype = c.c_bool
    radio.ir_decode.argtypes = [c.POINTER(Receiver), c.POINTER(c.c_uint16), c.c_uint, c.c_uint,
                                c.POINTER(c.c_uint8)]
    radio.ir_decode.restype = c.c_int
    return radio


def check(condition, message):
    if not condition:
        raise ValueError(message)


def words(samples, count):
    check(len(samples) == count and all(
        type(x) is int and 0 <= x < 0x9000 for x in samples
    ), "Expected ten calibration samples or a complete receive window of 0–8 highs.")
    return (c.c_uint16 * count)(*samples)


def socket(radio, data):
    responses = ["held", "discharged", "active", "clamped"]
    check(data and data["bias"] in responses, "Missing pre-Connect socket inspection.")
    times = data["cycles"]
    check(len(times) == 3 and all(len(edge) == 2 for edge in times),
          "Expected a falling and rising time from each of G4, G5 and G6.")
    cycles = [x for pair in times for x in pair]
    check(all(type(x) is int and 0 <= x <= 65535 for x in cycles), "Invalid socket reading.")
    reading = DiodeReading((c.c_uint16 * 6)(*cycles), 0, responses.index(data["bias"]))
    result = ("Off", "Empty", "Clamped", "Ready")[radio.diode_state(c.byref(reading))]
    check(data["state"] == result, "Socket diagnosis diverged. Try the reported build.")
    print(f"  Socket reproduced {result} from {data['before_ms']} ms before Connect.")


def aim(radio, report):
    queries = report["calibration"]
    if not queries:
        return
    answers = [words(q["samples"], 10) for q in queries]
    gates = []

    @Probe
    def ask(_, gate, out):
        # Compare after returning to Python. Exceptions in a ctypes
        # callback cannot propagate through a C function.
        i = len(gates)
        gates.append(gate.values())
        if i < len(answers):
            c.memmove(out, answers[i], c.sizeof(answers[i]))
        else:
            c.memset(out, 0, 20)

    rx = Receiver()
    ok = radio.ir_aim(c.byref(rx), 0, ask, None)  # initial search during discovery
    for i, (made, stored) in enumerate(zip(gates, queries), 1):
        check(made == stored["gate"], f"Calibration diverged at query {i}. Try the reported build.")
    check(len(gates) == len(queries), "Different calibration query count. Try the reported build.")
    check(ok == bool(report["initial"]["period"]) and rx.values() == report["initial"],
          "Calibration chose a different setting. Check the reported build and input data.")
    print(f"  Calibration reproduced {len(gates)} queries and",
          f"the {rx.period}-cycle setting." if ok else "the unsuccessful search.")


def listen(radio, report):
    if not report["listen"]:
        return
    state = report["last"]
    check(0 < state["period"] <= 0xFFFF and len(state["gate"]) == 7, "Invalid receiver setting.")
    rx = Receiver(Exposure(*state["gate"]), state["period"], state["quiet"], state["spread"])
    first, end = report["first"], report["end"]
    check(0 <= first <= 0x7FFFFFFF and 0 < end < 0x7FFFFFFF, "Invalid sample indices.")
    ring = words(report["ring"], min(end, RING))
    wire = (c.c_uint8 * 144)()
    n = radio.ir_decode(c.byref(rx), ring, first, end, wire)
    index = report["listen"] - 1
    check(0 <= index < len(report["turns"]), "Missing listen in conversation.")
    turn = report["turns"][index]
    kind = "received" if n > 0 else "idle" if n == 0 else "invalid"
    check(turn["kind"] == kind and wire[:max(0, n)] == turn["wire"],
          f"Reader disagrees with turn {index + 1}. Check the reported build and sample window.")
    print(f"  Turn {index + 1} reproduced from {len(ring)} samples.",
          f"Reader reproduced {n} reported bytes." if n > 0 else f"Reader returned {kind}.")


def replay(radio, path, scratch):
    page = path
    if path.suffix == ".swir":
        # A simulated USB download has no HTML yet. Use the Desktop
        # renderer so both inputs exercise exactly the same report.
        page = Path(scratch) / "simulated.html"
        subprocess.run(
            ["cargo", "run", "--quiet", "--locked", "-p", "sw-host", "--example", "device",
             "--", "report", path.resolve(), page.resolve()],
            cwd=ROOT, check=True,
        )
    text = page.read_text(encoding="utf-8")
    raw = text.partition(START)[2].partition("</script>")[0]
    check(raw, "Choose an HTML file exported from Desktop’s Connect diagnostics.")
    report = json.loads(raw)
    check(report["format"] == 1, "Use the replay tool matching this report version.")
    print(f"{path} · {report['firmware']} ({report['build']}) · {report['outcome']}")
    flags = report["summary"]["flags"]
    if flags & 64:
        socket(radio, report.get("socket"))
    if flags & 4:
        print("  Calibration log full. Skipping the search.")
    else:
        aim(radio, report)
    if flags & 8 and report["listen"] > len(report["turns"]):
        print("  Turn log full. The final result is missing.")
    else:
        listen(radio, report)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("reports", type=Path, nargs="+", metavar="REPORT",
                        help="Desktop .html file or simulated .swir download")
    args = parser.parse_args()
    with TemporaryDirectory(prefix="stick-replay-") as temp:
        radio = reader(temp)
        for path in args.reports:
            try:
                replay(radio, path, temp)
            except (OSError, ValueError, KeyError, TypeError, OverflowError,
                    subprocess.CalledProcessError) as exc:
                sys.exit(f"{path} · {exc}")


if __name__ == "__main__":
    main()
