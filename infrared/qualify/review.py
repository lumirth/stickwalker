"""Reevaluate one or more disjoint qualification runs without rerunning the circuit."""

import argparse
from collections import Counter, defaultdict
from pathlib import Path
from statistics import median

from .assess import (
    ITINERARIES,
    STRIPS,
    assess,
    exact,
    finished,
    gaps,
    mark,
    one_sided,
    verdict,
)
from .evidence import Batch
from .plan import studies


def combine(folders):
    controls = {}
    ranges = []
    settings = None
    for folder in folders:
        batch = Batch(folder)
        if not batch.setup:
            raise ValueError(
                f"Missing {batch.index}. Run infrared/run qualify in a fresh directory."
            )
        first = batch.setup["first"]
        compare = {key: value for key, value in batch.setup.items() if key != "first"}
        if settings is not None and compare != settings:
            raise ValueError(
                "Campaign settings or native binaries differ. Rerun both ranges with the same "
                "options and --resume to recompute only incompatible observations."
            )
        settings = compare
        trials = list(studies(settings["full"]))
        stop = first + max(t.count for t in trials)
        if any(lo < stop and first < hi for lo, hi in ranges):
            raise ValueError(f"Overlapping assemblies at {first}. Use disjoint runs.")
        ranges.append((first, stop))
        for trial in trials:
            rows, _ = batch.rows(trial)
            _, failures = assess(trial, first, rows)
            if trial.name in ("match", "route"):
                if trial in controls:
                    if rows != controls[trial]:
                        raise ValueError(
                            f"Repeated {trial.name} changed. Check determinism."
                        )
                    continue
                controls[trial] = rows
            yield first, trial, rows, failures


def action(name, row):
    if name in ITINERARIES:
        return {
            "32": "first stroll",
            "00": "visit on stroll",
            "60": "collect gifts",
            "40": "return",
            "52": "next stroll",
        }[row["mode"]]
    if name in ("twins", "visits"):
        return "two Sticks"
    if row["mode"] == "00":
        # The role belongs to the original. It enters INITIATOR (3)
        # on receiving FA and RESPONDER (4) on receiving F8.
        return {"3": "Stick sends FA", "4": "Stick receives FA"}[row["role"]]
    return "card refusal"


def spread(values):
    return " / ".join(f"{x:.2f}" for x in (min(values), median(values), max(values)))


def report(batches):
    totals = defaultdict(Counter)
    studies = defaultdict(Counter)
    counts = defaultdict(Counter)
    power = Counter()
    actions = defaultdict(list)
    searches = defaultdict(Counter)
    problems = 0
    for first, trial, rows, failures in batches:
        name = trial.name
        if failures:
            problems += len(failures)
            print(trial.repeat(first), *failures, sep="\n  ")
        if trial.searching:
            counts_for_search = searches[trial.label()]
            for r in rows:
                counts_for_search[r["original"] == "1", finished(name, r)] += 1
            continue
        if name == "diversity":
            for r in rows:
                power[float(r["peak"]), exact(r)] += 1
            continue
        strips = defaultdict(str)
        for r in rows:
            old, new, required = verdict(name, r)
            band = totals["ordinary" if required else "surrounding"]
            partial = one_sided(name, r)
            for c in (band, studies[name]):
                c[old, new] += 1
                if not new:
                    c["imperfect" if finished(name, r) else "unfinished"] += 1
                c["one-sided"] += partial
            if old and new and required:
                actions[action(name, r)].append(r)
            if name in STRIPS:
                column, values = STRIPS[name]
                counts[f"{column}={float(r[column]):g}"][old, new] += 1
                strips[r["trial"]] += mark(old, new)
            if partial:
                print(
                    f"One-sided save  {trial.label()}  {r.get('trial', first)}  "
                    f"{r.get('source_mw_sr', '')}"
                )
        for index, pattern in strips.items():
            holes = list(gaps(pattern, values))
            if holes:
                print(
                    f"{trial.label()}  {index}  {pattern}  gap at {column}={', '.join(holes)}"
                )

    print("\nFirst attempts and endings of the substitutions that missed")
    for title, table in [("Range", totals), ("Study", studies), ("Sweep", counts)]:
        print(
            f"\n{title:18}   both    original only    Stick only    neither"
            "    imperfect    unfinished    one-sided saves"
        )
        for key, c in table.items():
            print(
                f"{key:18} {c[1, 1]:6} {c[1, 0]:16} {c[0, 1]:13} {c[0, 0]:10}"
                f" {c['imperfect']:12} {c['unfinished']:13} {c['one-sided']:18}"
            )
    if searches:
        print(
            "\nOne selection (including discovery)    both  original only  Stick only  neither"
        )
        for label, c in searches.items():
            print(f"{label:42} {c[1, 1]:6} {c[1, 0]:12} {c[0, 1]:11} {c[0, 0]:8}")
    print("\nExact 136-byte reads")
    for level in STRIPS["diversity"][1]:
        got = power[level, True]
        print(f"{level:6g} µW/cm²   {got}/{got + power[level, False]}")
    print("\nFirst attempts, ms (min / median / max). Differences within each pair.")
    for label, rows in sorted(actions.items()):
        old = [float(r["original_ms"]) for r in rows]
        new = [float(r["elapsed_ms"]) for r in rows]
        request = [
            float(r["request_ms"]) - float(r["original_request_ms"]) for r in rows
        ]
        longest = max(int(r["reply_us"]) for r in rows)
        print(
            f"{label:18} {len(rows):5}   original {spread(old)}   Stick {spread(new)}"
            f"\n    Δ first request {spread(request)}"
            f"   Δ completion {spread([b - a for a, b in zip(old, new)])}"
            f"   longest Stick turn {longest / 1000:.3f}"
        )
    if problems:
        raise ValueError(f"Check the {problems} flagged comparisons above.")


def main(argv):
    parser = argparse.ArgumentParser(prog="infrared/run review", description=__doc__)
    parser.add_argument("folders", nargs="+", type=Path)
    try:
        report(combine(parser.parse_args(argv).folders))
    except (ValueError, KeyError, OSError) as e:
        raise SystemExit(str(e)) from e
