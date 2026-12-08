#!/usr/bin/env python3
"""Physical margins of IR_DUMP cases, from the true pulse times (no decoder).

For each case: how much excess charge each light pulse leaves in the readings it
touches, against the noise of nearby quiet readings. A case whose pulses sit
inside the noise here is beyond any decoder; one with a wide margin that the
decoder fails is the decoder's to fix.

    python3 e2e/ir_margins.py DUMP_DIR [LABEL_REGEX]

Columns:
  per    median reading period (cycles)
  noise  robust sd of quiet-reading excess about a local (+-4000 cycle) median rate
  worstq largest quiet-reading excess
  p5     5th-percentile excess charge per pulse (summed over the readings it touches)
  pmin   smallest per-pulse excess
  split  fraction of pulses whose charge lands in more than one reading
  snr    p5 / worstq: above 1, every pulse but the weakest 5% outshines every quiet reading
         D marks a directly pulled pad
Saturating pulses confuse the median background, so their excess can read negative.
"""
import os
import re
import statistics as st
import sys


Q = 65536.0
TRAIL = 4


def load(path):
    P, O, B, S, cal, T, payload = [], [], [], [], None, None, None
    with open(path) as fh:
        lines = fh.read().splitlines()
    i = 0
    while i < len(lines):
        line = lines[i]
        k = line[:1]
        f = line.split()
        if k == 'P':
            P.append((float(f[1]), float(f[2]), float(f[3])))
        elif k == 'O':
            O.append(tuple(int(x) for x in f[1:6]))  # end dur flt gap flags
        elif k == 'S':
            S.append(tuple(int(x) for x in f[1:6]))
        elif k == 'B':
            B.append((int(f[1]), f[2], int(f[3])))
        elif k == 'C':
            cal = {kv.split('=')[0]: int(kv.split('=')[1]) for kv in f[1:]}
        elif k == 'T':
            T = (float(f[1]), float(f[2]), int(f[3]))
            payload = bytes.fromhex(lines[i + 1]) if i + 1 < len(lines) and lines[i + 1] and lines[i+1][0] not in 'OBDPSCTVI' else b''
            i += 1
        i += 1
    return dict(P=P, O=O, B=B, S=S, cal=cal, T=T, payload=payload)


def calibrate(d):
    """Pull-down rate r_pd (Q per cycle) and ambient a (Q per cycle) from the
    direct-pulled probe and the settled startup readings, like ir_calibrate_r_pd."""
    cal = d['cal']
    probe = cal['probe_dur'] - TRAIL
    S = [s for s in d['S'] if s[4] == 0 and s[1] < 1840]
    durs = sorted(S, key=lambda s: s[1])
    mid = durs[len(durs) // 2]
    dcal = mid[1] - TRAIL
    fcal = mid[2]
    direct = cal['blocks'] == 0
    if direct or fcal == 0:
        # both direct pulled or floating crossing: (a+p)*d = Q only
        p = Q / max(probe, 16)
        if direct:
            p = Q / max(dcal, 16)
        return p, 0.0, direct
    # (a+p)*probe = Q ; a*dcal + p*(dcal-fcal) = Q
    # => a = Q/probe - p ; (Q/probe - p)*dcal + p*(dcal - fcal) = Q => p*(-fcal) = Q - Q*dcal/probe
    p = (Q * dcal / probe - Q) / fcal
    a = Q / probe - p
    return p, max(a, 0.0), direct


def readings(d, r_pd, direct):
    """Per reading: start, end (unwrapped from the first), d_hi, gap, q_lo, q_hi, floating."""
    O = d['O']
    base = O[0][0] - 10_000_000
    out = []
    for (end, dur, flt, gap, flags) in O:
        e = (end - base) & 0xffffffff
        d_hi = max(dur - TRAIL, 6)
        g = max(gap, 2)
        s = e - dur
        crossed_floating = (not direct) and flt == 0
        if crossed_floating:
            q_lo = q_hi = Q
        else:
            p_hi = d_hi if direct else max(d_hi - flt, 0)
            p_lo = max(p_hi - g, 0)
            q_lo = Q - r_pd * p_hi
            q_hi = Q - r_pd * p_lo
        out.append(dict(s=s, e=e, d=d_hi, gap=g, q_lo=q_lo, q_hi=q_hi, flt=crossed_floating,
                        flags=flags, pulled=(dur - flt) if flt else (dur if direct else 0)))
    return out, base


def pulses(d, base):
    return [((on - base) % 2**32, (off - base) % 2**32, ua) for on, off, ua in d['P']]


def overlap_light(rows, P):
    """True pulse light (uA*cycles) inside each reading."""
    pi = 0
    lit = []
    for r in rows:
        s, e = r['s'], r['e']
        tot = 0.0
        while pi < len(P) and P[pi][1] < s - 10000:
            pi += 1
        j = pi
        while j < len(P) and P[j][0] < e:
            on, off, ua = P[j]
            ov = min(e, off) - max(s, on)
            if ov > 0:
                tot += ov * ua
            j += 1
        lit.append(tot)
    return lit


def analyse(path):
    d = load(path)
    r_pd, amb, direct = calibrate(d)
    rows, base = readings(d, r_pd, direct)
    P = pulses(d, base)
    lit = overlap_light(rows, P)
    n = len(rows)
    quiet = [i for i in range(1, n - 1) if lit[i] == 0 and lit[i - 1] == 0 and lit[i + 1] == 0]
    if len(quiet) < 50 or not P:
        return None
    # local background: running median of quiet rates within +-4000 cycles
    qi = 0
    bg = [0.0] * n
    qs = [(rows[i]['s'], (rows[i]['q_lo'] + rows[i]['q_hi']) / 2 / rows[i]['d']) for i in quiet]
    lo = 0
    for i in range(n):
        t = rows[i]['s']
        while lo < len(qs) and qs[lo][0] < t - 4000:
            lo += 1
        hi = lo
        win = []
        while hi < len(qs) and qs[hi][0] < t + 4000:
            win.append(qs[hi][1]); hi += 1
        bg[i] = st.median(win) if win else (bg[i - 1] if i else 0)
    exc = [(rows[i]['q_lo'] + rows[i]['q_hi']) / 2 - bg[i] * rows[i]['d'] for i in range(n)]
    noise_samples = [exc[i] for i in quiet]
    med = st.median(noise_samples)
    mad = st.median([abs(x - med) for x in noise_samples]) * 1.4826
    worst_quiet = max(noise_samples)
    # per-pulse measured excess
    pex, nsplit = [], 0
    j0 = 0
    for (on, off, ua) in P:
        while j0 < n and rows[j0]['e'] < on:
            j0 += 1
        tot, cnt = 0.0, 0
        j = j0
        while j < n and rows[j]['s'] < off:
            if lit[j] > 0:
                tot += exc[j]; cnt += 1
            j += 1
        if cnt:
            pex.append(tot)
            nsplit += cnt > 1
    pex.sort()
    pmin = pex[len(pex) // 20] if pex else 0
    periods = sorted(rows[i + 1]['s'] - rows[i]['s'] for i in range(n - 1))
    return dict(period=periods[len(periods) // 2], noise=mad, worst=worst_quiet, pmin=pmin,
                pworst=pex[0] if pex else 0, split=nsplit / max(len(pex), 1),
                snr=pmin / max(worst_quiet, 1), r_pd=r_pd, amb=amb, direct=direct)


def main():
    corpus = sys.argv[1]
    pattern = re.compile(sys.argv[2]) if len(sys.argv) > 2 else None
    labels = {}
    for line in open(os.path.join(corpus, 'index.log')):
        if line.startswith('IR_DUMP '):
            _, job, label = line.rstrip('\n').split(' ', 2)
            labels[job] = label
    print(f"{'case':60s} {'per':>5s} {'noise':>6s} {'worstq':>7s} {'p5':>8s} {'pmin':>8s} {'split':>5s} {'snr':>6s}")
    for job, label in labels.items():
        if not label.strip() or (pattern and not pattern.search(label)):
            continue
        path = os.path.join(corpus, f'{job}.txt')
        if not os.path.exists(path):
            continue
        try:
            r = analyse(path)
        except Exception as ex:  # noqa
            print(f"{label[:60]:60s} error {ex}")
            continue
        if r is None:
            print(f"{label[:60]:60s} (no pulses or too few quiet readings)")
            continue
        print(f"{label[:60]:60s} {r['period']:5d} {r['noise']:6.0f} {r['worst']:7.0f} {r['pmin']:8.0f} {r['pworst']:8.0f} {r['split']:5.2f} {r['snr']:6.1f}{' D' if r['direct'] else ''}")


if __name__ == '__main__':
    main()
