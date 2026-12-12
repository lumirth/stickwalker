// Desktop inference sees the packed records, schedule and intended wire.
// It has no access to the circuit, programmed transitions or reply.
use super::{count, slots, Record, FA, G, TX};

// Fold leading edges using only the wire we intended to send and
// the measured markers. All times relative to the marker read.
pub(super) type Interval = (f64, f64);

pub(super) type Fit = Option<(Interval, Interval)>;
pub(super) fn slopes(c: &[Record], read: f64, verbose: bool) -> (Fit, [Fit; 4]) {
    let positions = slots(&FA);
    let rises: Vec<_> = c
        .windows(2)
        .filter(|w| w[0].bits & TX == 0 && w[1].bits & TX != 0)
        .map(|w| w[1])
        .collect();
    assert_eq!(positions.len(), rises.len());
    let mut phase = (f64::NEG_INFINITY, f64::INFINITY);
    let mut bounds = [phase; 3];
    for (r, x) in rises.iter().zip(positions) {
        let t = r.start as f64 - x;
        phase.0 = phase.0.max(t - G as f64 - 1.5);
        phase.1 = phase.1.min(t + 1.5);
        for (d, (lo, hi)) in bounds.iter_mut().enumerate() {
            let j = 4 - d;
            let v = t + j as f64 - 9.;
            if r.bits & (1 << j) != 0 {
                *lo = lo.max(v - 1.5);
            } else {
                *hi = hi.min(v + 1.5);
            }
        }
    }
    // Count only guaranteed exposure after release for a high sample.
    // Earlier light might have partially survived reset. For a low
    // sample, credit the entire time since the pulse started.
    for (i, (a, _)) in bounds.iter_mut().enumerate() {
        *a = a.min(phase.0 + read - i as f64);
    }
    let fit = estimate(phase, bounds, 9.);
    let immediate = estimate(phase, bounds, 0.);
    if verbose {
        println!("Immediate model {immediate:.3?}");
        println!(
            "phase {phase:.1?} onset {:.1?} fit {:.3?}",
            bounds.map(|(a, b)| (a - phase.1, b - phase.0)),
            fit
        );
    }
    let [shared, markers, paired] = both_edges(c, read, phase, bounds, verbose);
    (immediate, [fit, shared, markers, paired])
}

// A common one-pole response shifts both edges by the same mean delay.
// Q = marker phase + tau. Use surviving highs on the falling edge only:
// any residual from incomplete reset adds exposure, never subtracts it.
fn both_edges(
    c: &[Record],
    read: f64,
    mut phase: Interval,
    bounds: [Interval; 3],
    verbose: bool,
) -> [Fit; 3] {
    let initial = phase;
    let falls: Vec<_> = c
        .windows(2)
        .filter(|w| w[0].bits & TX != 0 && w[1].bits & TX == 0)
        .map(|w| w[1])
        .collect();
    let positions = slots(&FA);
    assert_eq!(positions.len(), falls.len());
    let mut trailing = [f64::NEG_INFINITY; 3];
    let remainder = |duration: f64| 9. * (-duration.max(0.) / 9.).exp();
    for (r, x) in falls.iter().zip(positions) {
        let t = r.start as f64 - x - 6250. / 16.;
        phase.0 = phase.0.max(t - G as f64 - 1.5);
        phase.1 = phase.1.min(t + 1.5);
        for (d, a) in trailing.iter_mut().enumerate() {
            if r.bits & (1 << (4 - d)) != 0 {
                // Release is read+5 ticks before the marker. Bound any
                // missing tail at this read with the latest possible fall.
                let f = read + 5. - t;
                *a = a.max(f - 1.5 - remainder(t - phase.1 - 1.5 - 5. - d as f64));
            }
        }
    }
    // D+Q on the rise, D-Q on the fall, where D = k*(m+d).
    // Include a small allowance for numerical integration and prior history.
    let shared = |p: Interval, tail: [f64; 3]| {
        let mut q = (p.0, p.1 + 9.);
        let mut adjusted = bounds;
        for ((a, b), f) in adjusted.iter_mut().zip(tail) {
            *a -= 0.1;
            *b += 0.1 + remainder(*b - p.1);
            q.1 = q.1.min((*b - f + 0.1) / 2.);
        }
        estimate(q, adjusted, 0.)
    };
    let ignore = [f64::NEG_INFINITY; 3];
    let fits = [
        shared(initial, ignore),
        shared(phase, ignore),
        shared(phase, trailing),
    ];
    if verbose {
        println!("both markers {phase:.1?} shared response {fits:.3?}");
    }
    fits
}

// B is the common marker phase, L an unknown delay. At the d-th
// earlier sample a rectangular input must last k*(m+d) cycles,
// k = background / added current, m = quiet fraction of one read.
// Each transition brackets B+L+k*(m+d). Eliminate the intercept.
fn estimate(phase: Interval, bounds: [Interval; 3], lag: f64) -> Option<(Interval, Interval)> {
    if phase.0 > phase.1
        || bounds
            .iter()
            .any(|&(a, b)| a > b || !a.is_finite() || !b.is_finite())
    {
        return None;
    }
    let bounds = bounds.map(|(lo, hi)| (lo - lag, hi));
    let mut k = (0_f64, f64::INFINITY);
    for (i, &(a, b)) in bounds.iter().enumerate() {
        for (j, &(c, d)) in bounds.iter().enumerate().skip(i + 1) {
            k.0 = k.0.max((c - b) / (j - i) as f64);
            k.1 = k.1.min((d - a) / (j - i) as f64);
        }
    }
    if k.0 <= 0. || k.1 < k.0 {
        return None;
    }
    let mut m = (0_f64, 1_f64);
    for (i, (a, b)) in bounds.into_iter().enumerate() {
        m.0 = m.0.max((a - phase.1) / k.1 - i as f64);
        m.1 = m.1.min((b - phase.0) / k.0 - i as f64);
    }
    (m.0 <= m.1).then_some((k, m))
}

fn gaps(c: &[Record]) -> (Vec<usize>, Vec<(usize, usize, u32)>, usize) {
    let slots = slots(&FA);
    let mut pulses = vec![];
    let mut examples = vec![];
    let mut last = 0;
    for (i, r) in c.iter().enumerate() {
        if r.bits & TX != 0 {
            if i > 0 && c[i - 1].bits & TX == 0 {
                pulses.push(i);
            }
            last = i;
        } else if !pulses.is_empty() && i - last >= 4 && pulses.len() < slots.len() {
            examples.push((i, pulses.len(), count(*r)));
        }
    }
    assert!(
        pulses.len() <= slots.len(),
        "Check G46 for extra pulses before folding a prefix"
    );
    (pulses, examples, last)
}

// A sufficient test for any positive mixture of exponential tails.
// Match high intervals newest first. Edges round by at most 1.5 ticks,
// so even corresponding fractions of two highs differ by at most three
// ticks from nominal relative timing. Widths are 390 or 393 ticks.
// For fast components, youth alone pays for the possible width loss.
// For slow ones, credit a single unmatched pulse to cover all deficits.
fn dominates(head_start: f64, extra_age: f64, n: usize) -> bool {
    if head_start <= 0. || n == 0 || n >= 130 {
        return false;
    }
    let fast_until = head_start / (393_f64 / 390.).ln();
    let slow_from = extra_age / (390. / (3. * n as f64)).ln();
    fast_until >= slow_from
}

pub(super) fn contradiction(c: &[Record]) -> Option<usize> {
    let slots = slots(&FA);
    let (pulses, samples, _) = gaps(c);
    let elapsed = |j: usize| (c[j].start - c[pulses[0]].start) as f64;
    for (k, &(j, m, y)) in samples.iter().enumerate() {
        for &(i, n, x) in &samples[..k] {
            if y <= x || m <= n {
                continue;
            }
            let lead = (0..n)
                .map(|p| {
                    slots[m - 1 - p] - slots[n - 1 - p] - (c[j].start - c[i].start) as f64 - 3.
                })
                .fold(f64::INFINITY, f64::min);
            // The first rise was within one marker period of detection.
            let age = elapsed(j) + G as f64 + 3. - slots[m - n - 1];
            if dominates(lead, age, n) {
                println!("ordered histories {n}/{m} highs {x}/{y} after {:.3} us, lead {:.4} us, extra age {:.3} us",elapsed(j)/240.,lead/240.,age/240.);
                return Some(j);
            }
        }
    }
    None
}

// After equal, separated pulses, a first-order residual is proportional
// to the sum of exponentials of their ages. Unknown duration, propagation,
// absolute origin and gain all go into the same scale factor. Train on
// completed gaps only, then predict the end of the final transient.
pub(super) fn predict(c: &[Record], spread: f64) -> Option<Interval> {
    let slots = slots(&FA);
    let (pulses, examples, last) = gaps(c);
    assert_eq!(
        pulses.len(),
        slots.len(),
        "Include the final marker before predicting its tail"
    );
    // Deliberately sample the hypotheses, without assigning likelihood.
    let mut results = vec![];
    for j in 0..=1200 {
        let tau = 10_f64.powf(j as f64 / 300.);
        let decay = |ticks: f64| (-ticks / (240. * tau)).exp();
        let mut z = vec![1.];
        for (i, w) in slots.windows(2).enumerate() {
            z.push(z[i] * decay(w[1] - w[0]) + 1.);
        }
        let residual = |i: usize, n: usize| {
            z[n - 1] * decay((c[i].start - c[pulses[0]].start) as f64 - slots[n - 1])
        };
        let mut levels = [(0_f64, f64::INFINITY); 5];
        for &(i, n, y) in &examples {
            let v = residual(i, n);
            for (j, (lo, hi)) in levels.iter_mut().enumerate() {
                if y as usize > j {
                    *lo = lo.max(v * (1. - spread));
                } else {
                    *hi = hi.min(v * (1. + spread));
                }
            }
        }
        if levels.iter().all(|(a, b)| a < b) {
            let m = residual(last, slots.len());
            let (a, b) = levels[4];
            results.push((
                tau,
                tau * (m * (1. - spread) / b).ln(),
                tau * (m * (1. + spread) / a).ln(),
            ));
        }
    }
    let lo = results.iter().map(|r| r.1).fold(f64::INFINITY, f64::min);
    let hi = results
        .iter()
        .map(|r| r.2)
        .fold(f64::NEG_INFINITY, f64::max);
    if results.is_empty() {
        println!("No single decay fits the {} gap samples", examples.len());
        return None;
    }
    println!(
        "{} gap samples, {} candidates from {:.2} to {:.2} us, quiet at {lo:.2}..{hi:.2} us",
        examples.len(),
        results.len(),
        results[0].0,
        results.last().unwrap().0
    );
    Some((lo, hi))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn slope_separates_current_ratio_from_quiet_fraction() {
        // Marker phase 50, ratio 20, reserve 1/4 of a cycle.
        let bounds = [(55., 55.), (75., 75.), (95., 95.)];
        assert_eq!(
            estimate((50., 50.), bounds, 0.),
            Some(((20., 20.), (0.25, 0.25)))
        );
        assert_eq!(estimate((60., 60.), bounds, 0.), None);
        assert_eq!(estimate((50., 50.), [(55., 55.); 3], 0.), None);
    }

    #[test]
    fn a_shorter_pulse_can_win_only_if_the_extra_history_is_old_enough() {
        // Same units for both times. At 0.34 us the fast and slow
        // bounds overlap. At 0.03 us there is a gap between them.
        assert!(dominates(0.34, 84., 2));
        assert!(!dominates(0.03, 84., 2));
        assert!(!dominates(0., 84., 2));
    }
}
