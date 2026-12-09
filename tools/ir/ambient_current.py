#!/usr/bin/env python3
"""Photocurrent a light source puts on a BPV10NF, from its spectrum and illuminance.

Sources: BPV10NF datasheet (Vishay 81503 rev 2.3): Ira = 60 uA typ (30 min) at
Ee = 1 mW/cm^2, 940 nm; 55 uA at 870 nm; lambda_0.5 = 780..1050 nm, peak 940.
The relative curve below is a piecewise fit through those points (Fig. 6 shape).
CIE 1931 photopic V(lambda) approximated by a Gaussian fit (peak 555 nm, 683 lm/W).
Sources are blackbodies: the sun at 5778 K (no atmosphere, so it overstates the
940 nm water band), tungsten at 2856 K (CIE illuminant A; IrDA A.1 cites
2700-3050 K filaments)."""
import math

def planck(lam_nm, t):
    lam = lam_nm * 1e-9
    return 1.0 / (lam ** 5 * (math.exp(1.4388e-2 / (lam * t)) - 1.0))

def v_lambda(lam):  # CIE photopic, Gaussian-sum fit (Wyman-Sloan-Shirley style)
    x = lam
    return (1.019 * math.exp(-0.5 * ((x - 559.0) / 41.0) ** 2) if x < 559 else 1.019 * math.exp(-0.5 * ((x - 559.0) / 49.0) ** 2))

S_PTS = [(700, 0.0), (750, 0.2), (780, 0.5), (870, 0.917), (940, 1.0), (1000, 0.85), (1050, 0.5), (1100, 0.15), (1150, 0.0)]
def s_rel(lam):
    for (a, sa), (b, sb) in zip(S_PTS, S_PTS[1:]):
        if a <= lam <= b:
            return sa + (sb - sa) * (lam - a) / (b - a)
    return 0.0

IRA_940 = 60.0  # uA per mW/cm^2, typical

def current_ua(t, lux):
    step = 1.0
    lum = sum(683.0 * v_lambda(l) * planck(l, t) for l in range(380, 781)) * step
    k = lux / lum  # scales planck to W/m^2/nm
    ee = sum(k * planck(l, t) * s_rel(l) for l in range(700, 1151)) * step  # W/m^2 weighted by s_rel
    band = sum(k * planck(l, t) for l in range(850, 901)) * step
    return ee * 0.1 * IRA_940, band * 100.0  # W/m^2 -> mW/cm^2 is x0.1; band in uW/cm^2

for name, t, lux in [("sunlight 10 klux", 5778.0, 10000.0), ("incandescent 1000 lux", 2856.0, 1000.0)]:
    ua, band = current_ua(t, lux)
    print(f"{name}: {ua:.0f} uA typical ({ua/2:.0f} uA for a min-sensitivity diode); 850-900 nm band {band:.0f} uW/cm^2")
