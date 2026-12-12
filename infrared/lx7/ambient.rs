// Passive discharge on the packed sampler. The schedule is independent
// of the signal. Only SRAM values and the cadence enter the comparison.
use super::*;

const G: u32 = 249;
const H: usize = 4;
const START: f64 = 25.;
const COUNT: usize = 16;
const BYTE: f64 = 1e7 / 115200.;

// At most one of the two can see a flash. A settled quiet input gives
// its actual count even if the other reading is completely saturated.
fn pair(c: &[Record]) -> u32 {
    assert_eq!(
        c[3 + H].start - c[3].start,
        H as u32 * G,
        "Re-establish the quiet spacing after a timing gap"
    );
    let bits = c[3].bits | c[3 + H].bits;
    assert_eq!(
        bits,
        (1 << bits.trailing_ones()) - 1,
        "Check electrical recovery before assuming a single quiet crossing"
    );
    bits.trailing_ones()
}

// Vary the placement of the reads alone. For LateUp, keep the
// enabling write fixed by trading post-read NOPs for pull delay.
pub(super) fn place(mut p: Profile, mut ask: impl FnMut(Profile) -> u32) -> Option<Profile> {
    let mut lo = 0;
    let mut hi = match p.bias {
        Bias::LateUp(f) => G as usize - 59 - f,
        _ => p.program().slots(),
    };
    let mut setting = |post| {
        p.post = post;
        if let Bias::LateUp(f) = p.bias {
            p.delay = G as usize - 59 - f - post
        }
        p
    };
    while lo < hi {
        let mid = (lo + hi) / 2;
        if ask(setting(mid)) < 5 {
            lo = mid + 1;
        } else {
            hi = mid
        }
    }
    let placed = setting(lo);
    (ask(placed) == 5).then_some(placed)
}

// The sixth read stays put. Move delay NOPs into the earlier and
// later gaps. For a timed pull-up the start must stay fixed too.
fn spread(p: Profile, spacing: usize) -> Option<Profile> {
    let between = spacing - 1;
    let post = p.post.checked_sub(4 * between)?;
    let delay = if matches!(p.bias, Bias::LateUp(_)) {
        p.delay + 4 * between
    } else {
        9 * between
    };
    (delay >= 9 * between && delay + post <= p.program().slots()).then_some(Profile {
        between,
        post,
        delay,
        ..p
    })
}

// Detect an observable free crossing. Try the brake two bus ticks
// before it. Measure how far moving the brake by one bus tick moves
// the crossing. Fit that distance into the five earlier reads.
fn choose(base: Profile, mut ask: impl FnMut(Profile) -> u32) -> Option<Profile> {
    let free = place(
        Profile {
            bias: Bias::Floating,
            ..base
        },
        &mut ask,
    )?;
    let crossing = G as usize - 52 - free.post + 5;
    let f = (crossing - 6) / 3 * 3;
    if f < 30 || f + 3 > G as usize - 59 {
        return Some(free);
    }
    let mut late = |time| {
        place(
            Profile {
                bias: Bias::LateUp(time),
                ..base
            },
            &mut ask,
        )
    };
    if let (Some(a), Some(b)) = (late(f), late(f + 3)) {
        let shift = b.post.saturating_sub(a.post);
        if shift > 0 {
            if let Some(p) = spread(a, shift.div_ceil(5)) {
                if ask(p) == 5 {
                    return Some(p);
                }
            }
        }
    }
    Some(free)
}

pub(super) fn probes(unit: Unit, traffic: bool) -> impl FnMut(Profile) -> u32 {
    let mut trial = 0;
    move |q| {
        let (log, _) = execute(unit, q, &[]);
        if let Bias::LateUp(f) = q.bias {
            assert_eq!(
                log[4].tick - log[3].tick,
                f as u64,
                "Preserve pull-up onset while sliding the reads"
            );
        }
        trial += 1;
        let wire: &[u8] = if traffic { &[0] } else { &[] };
        let c = replay(
            unit,
            q,
            &log,
            wire,
            5.,
            if trial % 2 == 0 { 3.6 } else { 7.8 },
            1.,
        );
        let high = pair(&c);
        if traffic {
            let dark = replay(unit, q, &log, &[], 5., 0., 1.);
            assert_eq!(
                dark[3].bits,
                dark[3 + H].bits,
                "Let the electrical state settle before combining readings"
            );
            assert!(
                [3, 3 + H].iter().any(|&i| c[i].bits == dark[i].bits),
                "Recheck pulse memory when both probe words change"
            );
            assert_eq!(
                high,
                pair(&dark),
                "Recheck whether both readings could see a pulse"
            );
        }
        high
    }
}

// If the center were quiet and its crossing at most half a read spacing
// earlier than the mean quiet crossing of its two neighbors, the
// following integer contrast would be strictly less than three.
// An all-low neighbor has no lower bound. An all-high center has
// no upper bound. Neither can support this inference.
pub(super) fn contrast(before: u32, center: u32, after: u32) -> bool {
    before > 0 && after > 0 && center < 10 && before + after >= 2 * center + 3
}

// A monotone quiet word cannot dip below both its neighbors. Light
// reducing either neighbor only makes this test more conservative.
fn valley(before: u32, center: u32, after: u32) -> bool {
    center < before.min(after)
}

#[derive(Default, Debug)]
struct Score {
    flashes: usize,
    seen: usize,
    stray: usize,
    changed_neighbors: usize,
}

// The observer can replay identical electrical actions with the sender
// removed. Neither that control nor the wire feeds the detector.
fn evaluate(unit: Unit, p: Profile, power: f64) -> [Score; 4] {
    let wire: [u8; COUNT] = std::array::from_fn(|i| (i * 97) as u8);
    let p = Profile {
        duration_us: (START + BYTE * COUNT as f64 + 25.).ceil() as u64,
        ..p
    };
    let (log, _) = execute(unit, p, &[]);
    let period = (p.period() * 240.).round() as u32;
    let release = (log[3].tick + 3).next_multiple_of(3);
    let data = capture(unit, p, &log, &wire, (3600. / power).sqrt(), START, 1.);
    let quiet = capture(unit, p, &log, &[], 5., START, 1.);
    assert!(data.windows(2).all(|w| w[1].start - w[0].start == period));
    assert_eq!(data.len(), quiet.len());
    let mut scores: [Score; 4] = Default::default();
    let mut both = 0;
    let mut range = (f64::INFINITY, f64::NEG_INFINITY);
    let mut hits = [[false; COUNT * 10]; 4];
    for i in 3 + H..data.len() - H {
        let mid = data[i].code;
        let detected = [
            mid < 5,
            mid < 4,
            contrast(data[i - H].code, mid, data[i + H].code),
            valley(data[i - H].code, mid, data[i + H].code),
        ];
        let t = (release + i as u64 * period as u64) as f64 - START * 240.;
        let slot = (t * 3. / 6250.).round() as isize;
        let offset = t - slot as f64 * 6250. / 3.;
        let valid = slot >= 0
            && slot < (10 * COUNT) as isize
            && slot % 10 != 9
            && ((wire[slot as usize / 10] as u16 * 2) >> (slot % 10)) & 1 == 0;
        // Assign to the nearest nominal slot. Audit that attribution
        // independently of the contrast test, including very late effects.
        if mid != quiet[i].code {
            assert!(
                valid && mid < quiet[i].code,
                "Inspect remote history before assigning the affected gate to a slot"
            );
            range = (range.0.min(offset), range.1.max(offset));
            both += usize::from(data[i - H].code != quiet[i - H].code);
        }
        for (j, on) in detected.into_iter().enumerate() {
            if on {
                if valid && mid < quiet[i].code {
                    hits[j][slot as usize] = true;
                } else {
                    scores[j].stray += 1;
                }
                if [i - H, i + H]
                    .iter()
                    .any(|&k| data[k].code != quiet[k].code)
                {
                    scores[j].changed_neighbors += 1;
                }
            }
        }
    }
    assert_eq!(
        both, 0,
        "Revisit the spacing of the quiet references when history reaches both"
    );
    if range.0.is_finite() {
        println!(
            "affected offsets {:.1}..{:.1} paired changes {both}",
            range.0, range.1
        );
    } else {
        println!("no changed readings");
    }
    for (s, marked) in scores.iter_mut().zip(hits) {
        s.flashes = wire.iter().map(|b| 1 + b.count_zeros() as usize).sum();
        s.seen = marked.into_iter().filter(|v| *v).count();
    }
    scores
}

pub(super) fn drift(t: u64) -> f64 {
    0.405 * ((t as f64 / 240. - START) / (COUNT as f64 * BYTE)).clamp(0., 1.)
}

fn compare(name: &str, unit: Unit, p: Profile, power: f64) -> (Score, Score) {
    let scores = evaluate(unit, p, power);
    println!(
        "{name} {:.2} {:?} post {} pitch {} power {power} of {} {:?}",
        p.background,
        p.bias,
        p.post,
        p.between + 1,
        scores[0].flashes,
        scores
            .each_ref()
            .map(|x| (x.seen, x.stray, x.changed_neighbors))
    );
    let [_, _, local, dip] = scores;
    assert_eq!(
        (dip.stray, dip.changed_neighbors),
        (0, 0),
        "Check monotone background and quiet spacing against the no-sender control"
    );
    (local, dip)
}

// Hold every other probe input steady. No peer. Look at the detector
// output and the timestamps an application would have received.
fn interference(unit: Unit, p: Profile) {
    let p = Profile {
        duration_us: (START + BYTE * COUNT as f64 + 25.).ceil() as u64,
        ..p
    };
    let probe = |q: Profile| {
        let (log, _) = execute(unit, q, &[]);
        capture(unit, q, &log, &[], 5., 0., 1.)
    };
    let clean = probe(p);
    for (label, q) in [
        ("common", Profile { slip: |_| 3, ..p }),
        (
            "one",
            Profile {
                slip: |i| if i == 35 { 3 } else { 0 },
                ..p
            },
        ),
        (
            "step",
            Profile {
                extra_current: |t| if t > 40 * 240 { 0.405 } else { 0. },
                ..p
            },
        ),
        (
            "slow",
            Profile {
                extra_current: drift,
                ..p
            },
        ),
        ("io6", Profile { io: 6, ..p }),
        ("io12", Profile { io: 12, ..p }),
    ] {
        let c = probe(q);
        let stamps = clean.len() == c.len()
            && clean
                .iter()
                .zip(&c)
                .all(|(a, b)| (a.start, a.end) == (b.start, b.end));
        let n = (H + 3..c.len() - H)
            .filter(|&i| contrast(c[i - H].code, c[i].code, c[i + H].code))
            .count();
        match label {
            "one" => assert!(
                stamps && n > 0,
                "Check the unobserved pad shift even when timestamps match"
            ),
            "common" | "slow" => assert!(
                stamps && n == 0,
                "Separate common movement from a single changed reading"
            ),
            "step" => assert!(
                stamps
                    && c[3].code > c.last().unwrap().code
                    && (H + 3..c.len() - H).all(|i| !valley(
                        c[i - H].code,
                        c[i].code,
                        c[i + H].code
                    )),
                "A monotone change alone must not create a valley"
            ),
            _ => assert!(!stamps, "Charge the new I/O price to the guest clock"),
        }
        println!(
            "{label} same times {stamps} first {} last {} contrast {n}",
            c[3].code,
            c.last().unwrap().code
        );
    }
}

pub(super) fn run(base: Profile) {
    for (name, drive) in [("G5 code 0", 0.), ("4 kOhm history control", 250.)] {
        println!("{name}");
        compare_drive(Profile { drive, ..base });
    }
}

fn compare_drive(base: Profile) {
    println!(
        "Scores for <5, <4, curvature, valley are (flashes seen, stray gates, flags with affected reference)"
    );
    let b = Unit {
        pad_pf: 4.,
        pull_ohm: 37000,
        falling: 1.403 / 3.3,
        rising: 0.58,
        ..Unit::default()
    };
    let a = Unit {
        rising: 0.58,
        ..Unit::default()
    };
    let loaded = Unit { pad_pf: 7., ..b };
    for (label, unit, bg, scene) in [
        ("A", a, 26.95, 0),
        ("B", b, 22.05, 5),
        ("B", b, 25., 5),
        ("B", b, 45., 5),
        ("B", b, 50., 5),
        ("B", b, 60., 5),
        ("loaded", loaded, 50., 5),
        ("loaded", loaded, 60., 5),
    ] {
        let p = Profile {
            packed: true,
            apb: true,
            io: 9,
            delay: 0,
            duration_us: 15,
            stride: G,
            background: bg,
            scene,
            ..base
        };
        let settings = |x: Profile| (x.bias, x.post, x.delay, x.between);
        let active = choose(p, probes(unit, true));
        assert_eq!(
            choose(p, probes(unit, false)).map(settings),
            active.map(settings),
            "Check for a flash reaching both calibration samples"
        );
        if label == "B" && bg >= 45. {
            for bias in [Bias::Floating, Bias::PullUp] {
                if let Some(q) = place(Profile { bias, ..p }, probes(unit, false)) {
                    compare("foil", unit, q, 9.);
                    if bias == Bias::PullUp {
                        let wide = spread(q, 2).unwrap();
                        assert_eq!(
                            probes(unit, true)(wide),
                            5,
                            "Keep the same crossing in the wider read window"
                        );
                        compare("continuous wide", unit, wide, 9.);
                        compare(
                            "continuous wide ramp",
                            unit,
                            Profile {
                                extra_current: drift,
                                ..wide
                            },
                            9.,
                        );
                        compare(
                            "continuous ramp",
                            unit,
                            Profile {
                                extra_current: drift,
                                ..q
                            },
                            9.,
                        );
                    }
                } else {
                    println!("foil {bg} {bias:?} outside");
                }
            }
        }
        let selected = active.expect("Recheck the free crossing before scoring these bright cases");
        if bg == 45. && label == "B" {
            interference(unit, selected);
            let Bias::LateUp(f) = selected.bias else {
                panic!("Recheck the delayed pull-up comparison")
            };
            let compact = place(
                Profile {
                    bias: Bias::LateUp(f),
                    ..p
                },
                probes(unit, false),
            )
            .unwrap();
            compare(
                "tight ramp",
                unit,
                Profile {
                    extra_current: drift,
                    ..compact
                },
                9.,
            );
        }
        compare(label, unit, selected, 9.);
        if label == "B" && (bg == 22.05 || bg == 45. || bg == 60.) {
            compare("close", unit, selected, 576.);
        }
        let ramp = Profile {
            extra_current: drift,
            ..selected
        };
        let (weak, valley) = compare("ramp", unit, ramp, 9.);
        let (normal, _) = compare("ramp", unit, ramp, 36.);
        assert_eq!(
            (normal.stray, normal.seen),
            (0, normal.flashes),
            "Inspect quiet drift and clipping before interpreting contrast"
        );
        if label == "B" && bg == 45. {
            assert_eq!(
                (weak.stray, weak.changed_neighbors, valley.seen),
                (0, 0, valley.flashes),
                "Check quiet spacing and the depth of each weak flash against both neighbors"
            );
            assert_eq!(
                weak.seen == valley.seen,
                p.drive > 0.,
                "Compare identical words. The weak reset masks the curvature losses at code zero"
            );
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_late_rise_does_not_spoil_the_quiet_word() {
        let mut c = [Record {
            start: 0,
            end: 1,
            bits: 0,
        }; 8];
        c[3].bits = 0b1100000000;
        c[7].start = H as u32 * G;
        c[7].bits = 0b1111111111;
        assert_eq!(pair(&c), 10);
    }

    #[test]
    fn monotone_quiet_counts_cannot_simulate_a_valley() {
        assert!(valley(5, 4, 5));
        for a in 0..=10 {
            for b in 0..=10 {
                for c in 0..=10 {
                    if a <= b && b <= c || a >= b && b >= c {
                        assert!(!valley(a, b, c));
                    }
                }
            }
        }
    }

    #[test]
    fn contrast_respects_one_sided_bounds() {
        assert!(contrast(10, 8, 9));
        assert!(contrast(1, 0, 2));
        assert!(!contrast(0, 0, 10));
        assert!(!contrast(10, 0, 0));
        assert!(!contrast(6, 5, 6));
        // All quiet trajectories on a quarter-spacing grid, including
        // clipping and a center up to half a spacing early.
        let count = |x: i32| ((x + 3) / 4).clamp(0, 10) as u32;
        for a in -8..=48 {
            for c in -8..=48 {
                let earliest = (a + c - 4 + 1_i32).div_euclid(2);
                assert!(!contrast(count(a), count(earliest), count(c)));
            }
        }
    }
}
