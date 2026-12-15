"""Compare complete games, then look past the edge of each comparison."""

import argparse
import os
import re
import shlex
from collections import Counter, defaultdict
from concurrent.futures import ThreadPoolExecutor
from dataclasses import dataclass
from pathlib import Path

from .evidence import Batch

ACTIONS = ("32", "00", "60", "40", "52")
ITINERARIES = ("cards", "trips", "route")
STRIPS = {
    "weak": ("source_mw_sr", [1.8, 0.9, 0.45, 0.225]),
    "distance": ("cm", [2.5 + 1.25 * i for i in range(17)] + [25.0, 30.0]),
    "bearing": ("yaw", [-30 + 2.5 * i for i in range(25)]),
    "diversity": ("peak", [144, 36, 24, 18, 12, 9, 6, 4.5]),
}


def arguments(argv, default):
    parser = argparse.ArgumentParser(prog="infrared/run qualify", description=__doc__)
    parser.add_argument(
        "--full",
        action="store_true",
        help="vary clocks, circuits and placements more widely",
    )
    parser.add_argument(
        "--first", type=int, default=3912873, help="first assembly number"
    )
    parser.add_argument("--jobs", type=int, default=min(4, os.cpu_count() or 1))
    parser.add_argument(
        "--output", type=Path, help="directory for the CSVs and summary"
    )
    parser.add_argument(
        "--resume",
        action="store_true",
        help="rescore completed studies from the same binaries and rerun changed or missing ones",
    )
    args = parser.parse_args(argv)
    if not 0 < args.first < 99_999_000 or args.jobs < 1:
        parser.error("Use positive job and assembly numbers below 99,999,000.")
    if not args.output:
        args.output = default / f"{'full' if args.full else 'regular'}-{args.first}"
    return args


@dataclass(frozen=True)
class Trial:
    name: str
    count: int = 1
    clock: str = "grid"
    lumped: bool = False
    edge_fc: float = 0
    step_mv: float = 0
    stagger_ms: float | None = None
    turn_ms: float | None = None
    noise_mv: float = 2
    tip_mm: float | None = None

    @property
    def searching(self):
        return self.turn_ms is not None or self.stagger_ms is not None

    def label(self):
        if self.name in ("match", "route"):
            return self.name
        suffix = "-fixed" if self.lumped else ""
        for key, value in self.conditions():
            suffix += f"-{key.split('-')[0]}{value:g}"
        return f"{self.name}-{self.clock}" + suffix

    def conditions(self):
        if self.edge_fc:
            yield "edge-fc", self.edge_fc
        if self.step_mv:
            yield "step-mv", self.step_mv
        if self.stagger_ms is not None:
            yield "stagger-ms", self.stagger_ms
        if self.turn_ms is not None:
            yield "turn-ms", self.turn_ms
        if self.tip_mm is not None:
            yield "tip-mm", self.tip_mm

    def command(self, binary, first):
        cmd = [binary, f"--{self.name}"]
        if self.name not in ("match", "route"):
            cmd.extend(
                [
                    str(first),
                    str(self.count),
                    self.clock,
                    str(self.noise_mv),
                    str(int(self.lumped)),
                ]
            )
            if self.name != "diversity":
                cmd.extend(
                    [
                        str(self.edge_fc),
                        str(self.step_mv),
                        "draw" if self.stagger_ms is None else str(self.stagger_ms),
                        "still" if self.turn_ms is None else str(self.turn_ms),
                    ]
                )
                if self.tip_mm is not None:
                    cmd.append(str(self.tip_mm))
        return cmd

    def repeat(self, first):
        cmd = ["infrared/run", self.name]
        if self.name not in ("match", "route"):
            cmd.extend(
                [
                    "--first",
                    str(first),
                    "--timing",
                    self.clock,
                    "--noise-mv",
                    str(self.noise_mv),
                ]
            )
            if self.name not in ("twins", "cards"):
                cmd.extend(["--count", str(self.count)])
            if self.lumped:
                cmd.append("--lumped")
            for key, value in self.conditions():
                cmd.extend([f"--{key}", str(value)])
        return shlex.join(cmd)


def studies(full):
    # Only the job and physical set points determine the sample. All timing
    # and circuit alternatives see the same assemblies and external clocks.
    yield Trial("route")
    yield Trial("match")
    yield Trial("twins")
    yield Trial("trips", 6 if full else 1, "heavy")
    yield Trial("distance", 12 if full else 3)
    yield Trial("bearing", 12 if full else 3)
    for name, quick, deep in [
        ("field", 32, 192),
        ("shade", 6, 48),
        ("visits", 12, 64),
        ("weak", 6, 36),
        ("fringe", 12, 96),
        ("diversity", 80, 640),
    ]:
        for clock in ("grid", "heavy"):
            yield Trial(name, deep if full else quick, clock)
    for name, size in (("field", 96), ("visits", 32)):
        for clock in ("grid", "heavy"):
            yield Trial(name, size if full else 8, clock, edge_fc=50, step_mv=4)
        # The press is the unit of success for an arrival. Vary the
        # order and the opportunity, including a late aligned start.
        for gap, turn in [(0, None), (-450, 500), (710, 820), (1500, None)]:
            if full or gap == -450:
                yield Trial(
                    name,
                    24 if full else 4,
                    edge_fc=50,
                    step_mv=4,
                    stagger_ms=gap,
                    turn_ms=turn,
                )
    # Repeat the same placements aiming at the visible diode as in the player guide.
    yield Trial("dome", 192 if full else 32)
    if full:
        yield Trial("tilt", 192)
        yield Trial("trips", 6, "grid")
        yield Trial("cards")
        for clock, fixed in (("busy", False), ("posted", False), ("grid", True)):
            yield Trial("field", 96, clock, fixed)
            yield Trial("visits", 32, clock, fixed)
            yield Trial("diversity", 256, clock, fixed)


def verdict(name, row):
    """Return first-try original, clean substitution, inside the design region."""
    original = row["original"] == "1" and int(row["original_extra"]) == 0
    ok = finished(name, row) and int(row["invalid"]) == int(row["wrong"]) == 0
    if name in ("visits", "twins"):
        second = int(float(row["stagger"]) > 0)
        ok &= int(row["probes"]) == 2
        ok &= int(row["tx_left"]) == int(row["tx_right"]) == 27
        ok &= int(row["rx_left"]) == 26 + second and int(row["rx_right"]) == 27 - second
        ok &= int(row["missed"]) == 0
    else:
        meeting = row["mode"] == "00"
        ok &= int(row["probes"]) == (2 if meeting else 1)
        if meeting:
            ok &= int(row["role"]) == 3 + int(row["side"])
    if name == "distance":
        required = float(row["cm"]) <= 10
    elif name == "bearing":
        required = abs(float(row["yaw"])) <= 15
    elif name == "weak":
        required = float(row["source_mw_sr"]) >= 0.9
    else:
        required = name != "fringe"
    return original, ok, required


def coordinates(trial, first):
    """An interrupted run or repeated assembly must never stand in for the entire study."""
    ids = range(first, first + trial.count)
    name = trial.name
    if name in STRIPS:
        column, values = STRIPS[name]
        return ("trial", column), [(i, x) for i in ids for x in values]
    if name == "cards":
        return ("case", "point", "mode"), [
            ("card", i, mode) for i in range(12) for mode in ACTIONS
        ]
    if name == "trips":
        return ("case", "point", "mode"), [
            ("trip", i, mode) for i in ids for mode in ACTIONS
        ]
    if name == "route":
        return ("case", "point", "mode"), [("route", 0, mode) for mode in ACTIONS]
    if name == "twins":
        return ("trial", "later"), [
            (first + i, side) for side in (1, 0) for i in range(13)
        ]
    if name == "match":
        points = [(i, "00", side) for i in range(13) for side in (0, 1)]
        points += [(i, "32", 0) for i in range(12)]
        return ("case", "point", "mode", "side"), [
            (k, *t) for k in ("ordinary", "mounted") for t in points
        ]
    return ("trial",), [(i,) for i in ids]


def validate(trial, first, rows):
    fields, expected = coordinates(trial, first)
    if len(rows) != len(expected) or any(None in r or None in r.values() for r in rows):
        raise ValueError(
            f"Expected {len(expected)} complete rows for {trial.name}, got {len(rows)}. Check the bench output."
        )
    for r, ref in zip(rows, expected):
        if "price" in r and r["price"] != trial.clock:
            raise ValueError(
                f"Expected {trial.clock}, got {r['price']}. Run {trial.label()} at the requested timing."
            )
        for field, x in zip(fields, ref):
            v = int(float(r["stagger"]) > 0) if field == "later" else type(x)(r[field])
            if v != x:
                raise ValueError(
                    f"Expected {field}={x}, got {v}. Restore the order and range of {trial.name}."
                )


def gaps(profile, values):
    """Stick successes bracket a miss, even beyond the original's reach."""
    for loss in re.finditer(r"(?<=[=+])[-.]+(?=[=+])", profile):
        a, b = loss.span()
        yield f"{values[a]:g}" if b == a + 1 else f"{values[a]:g}…{values[b - 1]:g}"


def finished(name, row):
    if name in ("visits", "twins"):
        return row["left"] == row["right"] == "1"
    if row["accepted"] != "1":
        return False
    # Registration of an already paired walker should end in a refusal.
    # The very same command starts a successful first walk in a trip.
    refusal = name not in ITINERARIES and row["mode"] == "32"
    expected = ("3", "4") if refusal else ("0", "15")
    observed = row["local"], row["remote"]
    if observed != expected:
        raise ValueError(
            f"Wrong outcomes for {name} mode {row['mode']}: {observed}. "
            f"Check both participants before accepting the exchange. Expected {expected}."
        )
    return True


def one_sided(name, r):
    if name in ("visits", "twins"):
        return r["left"] != r["right"]
    # Refusing a second pairing is a correct ending with no committed inventory.
    return (r["local"] == "0") != (r["remote"] == "15")


def mark(old, new):
    return ("=" if new else "-") if old else ("+" if new else ".")


def exact(r):
    return (
        r["correct"] == "1"
        and r["out"] == "136"
        and not int(r["lost"])
        and not int(r["extra"])
    )


def arrivals(trial, rows):
    """Every probe shares the one search a player started."""
    original = sum(r["original"] == "1" for r in rows)
    errors = []
    times = []
    for r in rows:
        if not finished(trial.name, r):
            errors.append(
                f"trial={r['trial']} original={r['original']} probes={r['probes']}"
            )
            continue
        times.append(float(r["request_ms"]))
    summary = f"one selection  original {original}/{len(rows)}  Stick {len(times)}/{len(rows)}"
    if times:
        summary += f"  first request after later start {min(times):g}…{max(times):g} ms"
    summary += f"  extra or differing reads {sum(int(r['wrong']) for r in rows)}"
    summary += f"  rejected triggers {sum(int(r['invalid']) for r in rows)}"
    return summary, errors


def assess(trial, first, rows):
    validate(trial, first, rows)
    if trial.searching:
        return arrivals(trial, rows)
    name = trial.name
    lines, failures = [], []
    if name == "diversity":
        for level in STRIPS[name][1]:
            points = [r for r in rows if float(r["peak"]) == level]
            bad = [r for r in points if not exact(r)]
            if level >= 36:
                failures.extend(f"{r['trial']} at {level} µW/cm²" for r in bad)
            lines.append(f"{level:g}={len(points) - len(bad)}/{len(points)}")
        return "exact 136-byte reads at µW/cm²  " + "  ".join(lines), failures

    pairs, profiles = Counter(), defaultdict(str)
    deltas, replies, elapsed = [], [], []
    ordinary = reliable = 0
    partial = rejected = recovered = 0
    for r in rows:
        old, new, required = verdict(name, r)
        pairs[old, new] += 1
        partial += one_sided(name, r)
        ended = finished(name, r)
        recovered += ended and not new
        rejected += not ended and not new
        if name in STRIPS:
            profiles[r["trial"]] += mark(old, new)
        if old and required:
            ordinary += 1
            reliable += int(new)
            if new:
                deltas.append(float(r["request_ms"]) - float(r["original_request_ms"]))
                replies.append(int(r["reply_us"]))
                elapsed.append(float(r["elapsed_ms"]) - float(r["original_ms"]))
            else:
                failures.append(
                    " ".join(
                        f"{k}={r[k]}"
                        for k in (
                            "trial",
                            "case",
                            "point",
                            "mode",
                            "side",
                            "cm",
                            "yaw",
                            "pitch",
                            "roll",
                            "source_mw_sr",
                        )
                        if k in r
                    )
                )
    if name != "fringe" and ordinary == 0:
        failures.append(
            "No successful original controls. Check the peer and placement."
        )
    summary = f"{reliable}/{ordinary} required matches  " if ordinary else ""
    summary += (
        f"both {pairs[True, True]}  original only {pairs[True, False]}  "
        f"Stick only {pairs[False, True]}  neither {pairs[False, False]}"
    )
    if recovered or rejected:
        summary += (
            f"\n    other endings  correct after extra or imperfect reads {recovered}  "
            f"unfinished {rejected}  one-sided saves {partial}"
        )
    if deltas:
        summary += (
            f"\n    Δ first request {min(deltas):+.2f}…{max(deltas):+.2f} ms"
            f"  Δ completion {min(elapsed):+.2f}…{max(elapsed):+.2f} ms"
            f"  longest Stick turn {max(replies)} µs"
        )
    for key, strip in profiles.items():
        column, values = STRIPS[name]
        summary += f"\n    {key}  {strip}"
        holes = list(gaps(strip, values))
        if holes:
            summary += f"  gap at {column}={', '.join(holes)}"
    return summary, failures


def campaign(binary, args):
    folder = args.output.resolve()
    batch = Batch(folder)
    batch.start(binary, args)
    summary = folder / "summary.txt"
    trials = list(studies(args.full))

    def run(trial):
        try:
            rows, resumed = batch.rows(trial, binary)
            score, problems = assess(trial, args.first, rows)
            return ("resumed  " if resumed else "") + score, problems
        except (KeyError, ValueError) as e:
            return "Incomplete study", [str(e)]

    failed = 0
    with summary.open("w") as log, ThreadPoolExecutor(max_workers=args.jobs) as pool:

        def show(text):
            print(text, flush=True)
            print(text, file=log, flush=True)

        show(
            f"First assembly {args.first}. First probe when aligned, one selection for arrivals. Profiles use = both, "
            "- original only, + Stick only, . neither."
        )
        # The 60 card actions and the two complete itineraries dominate
        # elapsed time. Start those with the controls and print the same
        # summary in the same order at every worker count.
        early = {"route", "match", "twins", "trips", "cards"}
        queue = (
            sorted(trials, key=lambda t: t.name not in early)
            if args.jobs > 1
            else trials
        )
        pending = {trial: pool.submit(run, trial) for trial in queue}
        for trial in trials:
            score, errors = pending[trial].result()
            show(f"{trial.label()}  {score}")
            if errors:
                failed += len(errors)
                show("\n".join(f"  {error}" for error in errors))
                show(f"  Reproduce with {trial.repeat(args.first)}")
        show(f"Required comparisons with a problem: {failed}")
    print(f"Results in {folder}")
    if failed:
        raise SystemExit(
            "Inspect the flagged comparisons and rerun the corresponding study."
        )
