"""Run the native studies and report them in a stable order at any job count."""

import argparse
import os
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

from .assess import assess
from .evidence import Batch
from .plan import studies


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
