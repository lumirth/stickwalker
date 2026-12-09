#!/usr/bin/env python3
"""The infrared receiver's report card: docs/infrared-requirements.md as numbers.

    python3 e2e/ir_tools/report_card.py [--tree DIR] [--streams 0,1,2,3] [--name NAME]
    python3 e2e/ir_tools/report_card.py --compare A.json B.json ...

Runs DIR's ir_verify (built in DIR/e2e, so it tests DIR's decoder and DIR's
build/firmware) on each noise stream, collects its REPORT lines, and prints each
number at its worst across streams beside its gate. Saves the card to
e2e/local/ir/report/NAME.json. --compare prints saved cards side by side.

Worst means: most failures, highest CPU peak, the weakest floor a gate can see
(the highest value where the gate is an upper bound, the lowest otherwise).
"""
import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
OUT = ROOT / "e2e/local/ir/report"
LINE = re.compile(r"^REPORT ([\w.\-\[\]=]+?)=(-?[\d.]+)(?: gate(<=|>=|<)(-?[\d.]+))?\s*$")


def run(tree: Path, stream: int) -> dict:
    exe = tree / "e2e/target/release/ir_verify"
    if not exe.is_file():
        sys.exit(f"{exe} is missing: build it with (cd {tree}/e2e && cargo build --release --bin ir_verify)")
    sys.path.insert(0, str(ROOT / "e2e"))
    from freshness import require_fresh, require_fresh_firmware
    require_fresh(exe, ("main/infrared", "e2e/src", "e2e/c_shim", "e2e/build.rs"), "ir_verify", tree)
    if (tree / "build/firmware/stickwalker.elf").exists():
        require_fresh_firmware(tree / "build/firmware", tree)
    proc = subprocess.run([str(exe), "--stream", str(stream)], capture_output=True, text=True)
    found = {}
    for line in proc.stdout.splitlines():
        m = LINE.match(line)
        if m:
            key, val, op, gate = m.groups()
            found[key] = {"value": float(val), "op": op, "gate": float(gate) if gate else None}
    if not found:
        sys.exit(f"stream {stream}: no REPORT lines; ir_verify exited {proc.returncode}\n{proc.stdout[-2000:]}{proc.stderr[-2000:]}")
    return found


def worst(key: str, entries: list) -> float:
    op = entries[0]["op"]
    vals = [e["value"] for e in entries]
    if op == ">=":
        return min(vals)
    return max(vals)


def passes(value: float, op, gate) -> str:
    if op is None:
        return ""
    ok = value <= gate if op == "<=" else value >= gate if op == ">=" else value < gate
    return "pass" if ok else "FAIL"


COUNT_GATES = {  # counts that must be zero
    "captures.fails", "bootstrap.tier1_fails", "structural.fails", "mechanism.fails", "floors.fails",
    "fleet.gated_fails", "enclosure.fails", "far.gated_false_bytes", "diode.fails", "lockstep_and_cpu.fails",
    "tier1.fails",
}


def card(tree: Path, streams: list, name: str) -> dict:
    per = [run(tree, s) for s in streams]
    keys = sorted({k for p in per for k in p})
    rows = {}
    for k in keys:
        entries = [p[k] for p in per if k in p]
        op, gate = entries[0]["op"], entries[0]["gate"]
        if op is None and k in COUNT_GATES:
            op, gate = "<=", 0.0
        w = worst(k, entries) if op else max(e["value"] for e in entries)
        rows[k] = {"worst": w, "streams": [e["value"] for e in entries], "op": op, "gate": gate,
                   "verdict": passes(w, op, gate)}
    rev = subprocess.run(["git", "-C", str(tree), "describe", "--always", "--dirty", "--tags"],
                         capture_output=True, text=True).stdout.strip()
    result = {"name": name, "tree": str(tree), "revision": rev, "streams": streams, "rows": rows}
    OUT.mkdir(parents=True, exist_ok=True)
    (OUT / f"{name}.json").write_text(json.dumps(result, indent=1))
    return result


def show(cards: list) -> None:
    keys = []
    for c in cards:
        for k in c["rows"]:
            if k not in keys:
                keys.append(k)
    order = lambda k: (0 if k.startswith("tier1") else 1 if k.startswith("cpu") else 2 if k.startswith("floor") else 3, k)
    keys.sort(key=order)
    head = ["number", "gate"] + [f'{c["name"]} ({c["revision"]})' for c in cards]
    print("| " + " | ".join(head) + " |")
    print("|" + "---|" * len(head))
    for k in keys:
        gate = ""
        cells = []
        for c in cards:
            r = c["rows"].get(k)
            if r is None:
                cells.append("—")
                continue
            if r["op"] and not gate:
                gate = f'{r["op"]} {r["gate"]:g}'
            v = r["worst"]
            text = f"{v:g}"
            if len(r["streams"]) > 1 and min(r["streams"]) != max(r["streams"]):
                text += f' ({min(r["streams"]):g}–{max(r["streams"]):g})'
            if r["verdict"] == "FAIL":
                text = f"**{text} ✗**"
            cells.append(text)
        print(f"| {k} | {gate or 'telemetry'} | " + " | ".join(cells) + " |")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--tree", default=str(ROOT))
    ap.add_argument("--streams", default="0,1,2,3")
    ap.add_argument("--name")
    ap.add_argument("--compare", nargs="+")
    a = ap.parse_args()
    if a.compare:
        show([json.loads(Path(p).read_text()) for p in a.compare])
        return
    tree = Path(a.tree).resolve()
    name = a.name or tree.name
    c = card(tree, [int(s) for s in a.streams.split(",")], name)
    show([c])
    print(f"\nSaved {OUT / (name + '.json')}")


if __name__ == "__main__":
    main()
