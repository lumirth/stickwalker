"""Read Vishay 81503 rev 2.3 figures 5–7 from the pinned PDF with Poppler."""

import re
import subprocess
import xml.etree.ElementTree as ET
from itertools import pairwise
from pathlib import Path


def trace(origin_x, origin_y):
    pdf = Path(__file__).resolve().parents[1] / ".sources/optics/bpv10nf.pdf"
    svg = subprocess.check_output(
        ["pdftocairo", "-f", "3", "-l", "3", "-svg", pdf, "-"]
    )
    # Select a cubic path by its transform. Follow the stroke centerline.
    paths = []
    for element in ET.fromstring(svg).iter():
        d = element.get("d", "").split()
        if not d or d[0] != "M" or "C" not in d:
            continue
        transform = element.get("transform", "")
        numbers = list(map(float, re.findall(r"-?[0-9.]+", transform)))
        if (
            len(numbers) == 6
            and abs(numbers[4] - origin_x) < 0.1
            and abs(numbers[5] - origin_y) < 0.1
        ):
            paths.append((numbers, d))
    if len(paths) != 1:
        raise ValueError(
            "Check page 3 of the pinned BPV10NF sheet and the SVG transform"
        )
    (sx, xy, yx, sy, x0, y0), d = paths[0]
    assert (sx, xy, yx, sy) == (1, 0, 0, -1)
    p = list(map(float, d[1:3]))
    for i in range(3, len(d), 7):
        assert d[i] == "C"
        v = p + list(map(float, d[i + 1 : i + 7]))
        p = v[-2:]
        for j in range(256):
            t = j / 256
            w = [(1 - t) ** 3, 3 * (1 - t) ** 2 * t, 3 * (1 - t) * t * t, t**3]
            x, y = (sum(a * b for a, b in zip(w, v[k::2])) for k in range(2))
            yield x0 + x, y0 - y
    yield x0 + p[0], y0 - p[1]


def curve():
    points = [(0.0, 11.0)]  # Zero-bias typical from the table, off the log axis.
    for x, y in trace(98.287, 548.87):
        bias = 10 ** ((x - 98.332) / 49.202 - 1)
        pf = 12 * (664.144 - y) / 133.32
        assert bias > points[-1][0]
        points.append((bias, pf))
    return points


def sample(points, bias):
    for (x, y), (xx, yy) in pairwise(points):
        if xx >= bias:
            return y + (bias - x) * (yy - y) / (xx - x)
    raise ValueError("Sample within the published bias range")


def samples(pts):
    for bias in (
        0,
        0.1,
        0.15,
        0.2,
        0.25,
        0.3,
        0.4,
        0.5,
        0.6,
        0.7,
        0.8,
        0.9,
        1,
        1.2,
        1.4,
        1.6,
        1.8,
        2,
        2.2,
        2.4,
        2.6,
        2.8,
        3,
        3.3,
        4,
        5,
        10,
    ):
        yield bias, sample(pts, bias)


if __name__ == "__main__":
    table = Path(__file__).resolve().parents[1] / "infrared/physics/fig5.inc"
    values = list(samples(curve()))
    saved = [
        tuple(map(float, re.findall(r"[0-9.]+", row)))
        for row in table.read_text().splitlines()
    ]
    if len(values) != len(saved) or any(
        v != a or abs(pf - b) > 0.002 for (v, pf), (a, b) in zip(values, saved)
    ):
        for v, pf in values:
            print(f"{{{v:g}, {pf:.3f}}},")
        raise SystemExit(
            "Verify the PDF revision and replace infrared/physics/fig5.inc with the reviewed samples."
        )
    print(f"Verified {len(values)} capacitance samples against Vishay figure 5")
