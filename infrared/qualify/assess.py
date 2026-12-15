"""Score player outcomes from observations alone."""

import re
from collections import Counter, defaultdict

ACTIONS = ("32", "00", "60", "40", "52")
ITINERARIES = ("cards", "trips", "route")
STRIPS = {
    "weak": ("source_mw_sr", [1.8, 0.9, 0.45, 0.225]),
    "distance": ("cm", [2.5 + 1.25 * i for i in range(17)] + [25.0, 30.0]),
    "bearing": ("yaw", [-30 + 2.5 * i for i in range(25)]),
    "diversity": ("peak", [144, 36, 24, 18, 12, 9, 6, 4.5]),
}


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
