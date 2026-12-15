"""Translate reference spectra and fields of view into BPV10NF current estimates."""

import csv
from bisect import bisect_left
from itertools import pairwise
from math import atan2, cos, expm1, hypot, log, radians, sin
from pathlib import Path

from bpv10nf import curve, samples, trace

OPTICS = Path(__file__).resolve().parents[1] / ".sources/optics"


def integrate(samples):
    return sum((b - a) * (x + y) / 2 for (a, x), (b, y) in pairwise(samples))


def lookup(points):
    def value(x):
        i = bisect_left(points, (x,))
        if not i or i == len(points):
            raise ValueError("Keep the integral inside the plotted curve")
        (a, y), (b, z) = points[i - 1 : i + 1]
        return y + (z - y) * (x - a) / (b - a)

    return value


def spectral():
    # Fig. 6 major grid, PDF points. Stop at 1099 nm inside the plot.
    response = lookup(
        [
            (400 + 700 * (x - 364.81) / 147.607, max(0, (243.12 - y) / 133.326))
            for x, y in trace(354.21, 242.70)
        ]
    )
    peak = response(940)
    assert abs(peak - 1) < 0.02 and 0.45 < response(780) < 0.55
    return lambda nm: response(nm) / peak


def angular():
    # Fig. 7 right half. Keep only the central 40 degrees, up to
    # the small sidelobe where angle ceases to be single-valued.
    points = []
    for x, y in trace(435.8, 451.55):
        dx, dy = x - 438.54, 454.29 - y
        theta = atan2(dx, dy)
        if theta < -0.01:
            continue
        points.append((theta, hypot(dx, dy)))
        if theta > radians(40):
            break
    assert all(a[0] < b[0] for a, b in pairwise(points))
    radius = lookup(points)
    return lambda theta: radius(theta) / radius(0)


def cone(gain, blocked):
    # Fixed radiance. Normalize to unobstructed irradiance on a plane
    # facing a uniform 40 degree cone. The plotted gain includes projection.
    angles = [blocked + (radians(40) - blocked) * i / 4000 for i in range(4001)]
    return 2 * integrate((t, gain(t) * sin(t)) for t in angles) / sin(radians(40)) ** 2


def reflected(gain, per_klx):
    # Centered Lambertian disk, transmitter and receiver co-located.
    # E_patch = E_axis cos(theta)^(n+3), L = rho E_patch / pi.
    # The detector response includes its projection. Integrate L A dOmega.
    n = log(0.5) / log(cos(radians(10)))
    radius, rho = 2, 0.5
    for cm in [2.5, 5, 10, 20]:
        edge = atan2(radius, cm)
        angles = [edge * i / 1000 for i in range(1001)]
        weight = (
            2
            * rho
            * integrate((t, gain(t) * sin(t) * cos(t) ** (n + 3)) for t in angles)
        )
        # 2.1 mW/sr conditional Stick, 3.6 mW/sr reference walker.
        axial = 2100 / cm**2
        # A single reflection in a perpendicular plane, 4% power.
        mirror = 0.04 * axial / 4
        print(
            f"{cm:g} cm, radius {radius} cm: return µA diffuse {weight * axial * 0.060:.4f}, "
            f"mirror {mirror * 0.060:.4f}, facing walker {3600 / cm**2 * 0.045:.4f}, "
            f"shaded {cone(gain, edge) * per_klx:.3f}"
        )


def crossing():
    # Full reset, no pull or optical tail. The fixed
    # capacitance is in parallel with the digitized junction.
    top, trip = 3.3, 1.403
    points = [(v, pf + 4) for v, pf in samples(curve())]
    cap = lookup(points)
    charge = integrate(
        [(trip, cap(trip)), *((v, c) for v, c in points if trip < v <= top)]
    )
    # Shift only the reset voltage, only the proportional threshold,
    # then both together. Small-signal response to a 10 mV supply change.
    reset = 0.010 * cap(top)
    threshold = -0.010 * trip / top * cap(trip)
    print(f"Charge from {top} V to {trip} V, {charge:.3f} pC")
    for background in (22.05, 25, 45, 50, 60):
        scale = 240 / background
        free = charge * scale
        advance = free * 0.405 / (background + 0.405)
        print(
            f"{background:g} µA, free {free:.2f} cycles, full pulse advances {advance:.2f}, "
            f"supply reset {reset * scale:+.2f}, trip {threshold * scale:+.2f}, "
            f"both {(reset + threshold) * scale:+.2f}"
        )


def main():
    crossing()
    with (OPTICS / "astm-g173.csv").open() as f:
        rows = csv.reader(f)
        next(rows)
        assert next(rows)[-1] == "direct"
        sun = {float(r[0]): float(r[3]) for r in rows}
    with (OPTICS / "photopic.csv").open() as f:
        eye = {int(nm): float(v) for nm, v in csv.reader(f)}
    assert 899 < integrate(sun.items()) < 901 and eye[555] == 1
    gain = spectral()
    angle = angular()
    open_field = cone(angle, 0)
    shaded = cone(angle, radians(20))
    print(
        f"20° ray {angle(radians(20)):.3f}, 40° cone {open_field:.3f}, masked {shaded:.3f}"
    )
    # Relative Planck spectrum per unit wavelength. ASTM spacing is 1 nm
    # over the detector band. Use the same integer grid for photometry.
    for name, spd in [
        ("direct", sun.__getitem__),
        ("2856 K", lambda nm: (560 / nm) ** 5 / expm1(1.438777e7 / (nm * 2856))),
    ]:
        lux = 683 * integrate((nm, spd(nm) * v) for nm, v in eye.items())
        weighted = integrate((nm, spd(nm) * gain(nm)) for nm in range(400, 1100))
        # 1 W/m² = 100 µW/cm². Use the 940 nm, 5 V typical responsivity.
        current = 100 * 0.060 * weighted
        per_klx = current * 1000 / lux
        if name == "2856 K":
            reflected(angle, per_klx)
        if name == "direct":
            print(
                f"ASTM direct {lux:.0f} lx, {weighted:.1f} W/m² equivalent, {current:.1f} µA"
            )
        print(
            f"{name} µA at 1000 lx: axial {per_klx:.2f}, cone {per_klx * open_field:.2f}, "
            f"masked {per_klx * shaded:.2f}"
        )


if __name__ == "__main__":
    main()
