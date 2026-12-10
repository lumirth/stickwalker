#!/usr/bin/env python3
"""Replay IR_DUMP files through the production decoder in main/infrared.

ir_verify with IR_DUMP=DIR/ writes one file per Tier 1 case: the case's light
pulses (P), startup readings (S), payload (T), verdict rule (V), the decoder state at the start
of traffic (I), every traffic reading (O) in batches, each batch's state
digest (D) and the bytes ir_verify decoded (B). Its stdout names each file
("IR_DUMP 000123 label"); keep it to label the replay.

This builds e2e/c_shim/ir_replay.c against the current decoder sources and
replays each dump. Run on the decoder that wrote the dump, a replay is exact
(the digest matches after every batch), which makes any case traceable
reading by reading with --trace. Run on a changed decoder, it shows what the
change does to the same readings.

    IR_DUMP=/tmp/d/ IR_ONLY=corner e2e/target/release/ir_verify > /tmp/d/index.log
    python3 e2e/ir_replay.py /tmp/d                  # one line per case
    python3 e2e/ir_replay.py --failing /tmp/d        # only the cases that fail
    python3 e2e/ir_replay.py --trace /tmp/d/000123.txt
    python3 e2e/ir_replay.py --against HEAD /tmp/d   # same decisions as HEAD's decoder?

--against REV builds the decoder as it is at git revision REV too, replays
both from the startup readings (the dump's state fits only one layout), and
requires the same bytes and, reading by reading, the same rate, background,
excess and threshold: a check that a rewrite changes no decision.
"""
import argparse
import hashlib
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
IR = os.path.join(ROOT, "main", "infrared")
SRC = os.path.join(ROOT, "e2e", "c_shim", "ir_replay.c")
OUT = os.path.join(ROOT, "e2e", "target", "ir_replay")


def export_revision(rev):
    """The decoder sources at git revision rev, in a directory of their own."""
    sha = subprocess.run(["git", "-C", ROOT, "rev-parse", rev], capture_output=True, text=True,
                         check=True).stdout.strip()
    dest = os.path.join(OUT, "rev-" + sha[:12])
    if not os.path.isdir(dest):
        os.makedirs(dest)
        names = subprocess.run(["git", "-C", ROOT, "ls-tree", "--name-only", sha, "main/infrared/"],
                               capture_output=True, text=True, check=True).stdout.split()
        for name in names:
            if name.endswith((".c", ".h")):
                data = subprocess.run(["git", "-C", ROOT, "show", f"{sha}:{name}"], capture_output=True,
                                      check=True).stdout
                with open(os.path.join(dest, os.path.basename(name)), "wb") as fh:
                    fh.write(data)
    return dest


def build(ir=IR, name="ir_replay"):
    """Build the replay shim against the decoder in ir; return the binary.

    The binary is named by a hash of everything that builds it (sources,
    headers, compiler and flags), so a decoder variant can never run another
    variant's binary: two variant directories replayed under one name each
    get their own. name is only a readable prefix.
    """
    sources = [SRC] + [os.path.join(ir, n) for n in ("infrared_decoder.c", "ir_physics.c", "ir_framer.c")
               if os.path.exists(os.path.join(ir, n))]
    headers = sorted(os.path.join(ir, n) for n in os.listdir(ir) if n.endswith(".h"))
    cc = os.environ.get("CC", "cc")
    flags = ["-O2", "-g", "-w", "-I", ir, "-I", os.path.join(ROOT, "pokewalker", "include"),
             "-DCALIBRATION_SAMPLES=4096u", "-DIR_DECODER_TRACE=ir_replay_trace",
             "-DIR_LATTICE_TRACE=ir_replay_lattice", "-DIR_DECODER_COST=ir_replay_cost"]
    digest = hashlib.sha256("\0".join([cc] + flags[4:]).encode())
    for path in sources + headers:
        digest.update(os.path.basename(path).encode() + b"\0")
        with open(path, "rb") as fh:
            digest.update(fh.read())
    binary = os.path.join(OUT, f"{name}-{digest.hexdigest()[:16]}")
    if os.path.exists(binary):
        return binary
    os.makedirs(OUT, exist_ok=True)
    partial = f"{binary}.{os.getpid()}.partial"
    subprocess.run([cc, *flags, "-o", partial] + sources, check=True)
    os.replace(partial, binary)
    return binary


def labels_for(directory):
    labels = {}
    log = os.path.join(directory, "index.log")
    if os.path.exists(log):
        for line in open(log, errors="replace"):
            if line.startswith("IR_DUMP "):
                _, job, label = line.rstrip("\n").split(" ", 2)
                labels[job + ".txt"] = label
    return labels


def run(binary, path, *flags):
    return subprocess.run([binary, *flags, path], capture_output=True, text=True, check=True).stdout


def summary(binary, path, *flags):
    out = run(binary, path, *flags)
    last = out.strip().splitlines()[-1]
    fields = dict(kv.split("=", 1) for kv in last.split()[2:])
    return last.split()[1], fields


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="+", help="dump files, or directories of them")
    ap.add_argument("--trace", action="store_true", help="print every decided reading (one file)")
    ap.add_argument("--failing", action="store_true", help="list only the cases ir_verify's rule fails")
    ap.add_argument("--against", metavar="REV", help="require the same decisions as the decoder at REV")
    ap.add_argument("--fresh", action="store_true",
                    help="ignore the dumped decoder state: calibrate from the startup readings")
    ap.add_argument("--rev", metavar="REV", help="replay with the decoder as it is at git revision REV")
    args = ap.parse_args()
    binary = build(export_revision(args.rev), "ir_replay-" + args.rev.replace("/", "_")) if args.rev else build()

    if args.trace:
        if len(args.paths) != 1 or os.path.isdir(args.paths[0]):
            sys.exit("--trace takes one dump file")
        os.execv(binary, [binary, "-t", args.paths[0]])

    cases = []
    for p in args.paths:
        if os.path.isdir(p):
            labels = labels_for(p)
            for name in sorted(os.listdir(p)):
                if name.endswith(".txt"):
                    cases.append((os.path.join(p, name), labels.get(name, name)))
        else:
            cases.append((p, os.path.basename(p)))

    if args.against:
        other = build(export_revision(args.against), "ir_replay-" + args.against.replace("/", "_"))
        differ = 0
        for path, label in cases:
            a = run(other, path, "-a", "-t").splitlines()
            b = run(binary, path, "-a", "-t").splitlines()
            if a != b:
                differ += 1
                k = next((i for i, (x, y) in enumerate(zip(a, b)) if x != y), min(len(a), len(b)))
                print(f"{label[:64]:64s} differs at line {k + 1}")
                print(f"    {args.against}: {a[k] if k < len(a) else '(end)'}")
                print(f"    now: {b[k] if k < len(b) else '(end)'}")
        print(f"{len(cases)} cases, {differ} decided differently from {args.against}")
        sys.exit(1 if differ else 0)

    kinds = {}
    failing = 0
    cost = dict.fromkeys(("readings", "decides", "fits", "visits", "tracked", "tracked_fits"), 0)
    for path, label in cases:
        kind, f = summary(binary, path, *(["-a"] if args.fresh else []))
        kinds[kind] = kinds.get(kind, 0) + 1
        failed = int(f["err"]) > 0
        for k in cost:
            cost[k] += int(f.get(k, 0))
        failing += failed
        if failed or not args.failing:
            print(f"{label[:64]:64s} {kind:11s} err={f['err']:>4s} good={f['good']:>9s} {f['rule']}")
    print(f"{len(cases)} cases, {failing} failing by ir_verify's rule; "
          + ", ".join(f"{n} {k}" for k, n in sorted(kinds.items())))
    if cost["readings"]:
        # The decoder's work per reading: CPU0 has ~240 (bright) to ~640 (dark) cycles for each.
        n = cost["readings"]
        print(f"cost: {cost['visits'] / n:.1f} visits/reading, {1000 * cost['fits'] / n:.1f} fits and "
              f"{1000 * cost['decides'] / n:.2f} decides per 1000 readings; "
              f"{cost['tracked']} of {cost['decides']} decides tracked, "
              f"{cost['tracked_fits'] / max(cost['tracked'], 1):.0f} fits each, "
              f"{(cost['fits'] - cost['tracked_fits']) / max(cost['decides'] - cost['tracked'], 1):.0f} untracked")


if __name__ == "__main__":
    main()
