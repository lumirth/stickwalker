// Can a sampler use the known activity of its own transmitter?
// Supply a digital history to the G46 input, independently of how much
// response reaches G5. Only the packed words go to the analysis.
use super::*;
#[path = "turn/inference.rs"]
mod inference;
use inference::{contradiction, predict, slopes, Fit, Interval};

const G: u32 = 249;
const TX: u32 = 1 << 9;
// First two packets in tests/peers.py --turns, trade, after discovery.
const FA: [u8; 8] = [0x50, 0xa8, 0x90, 0x41, 0xfc, 0xd2, 0x30, 0x17];
const F8: [u8; 8] = [0x52, 0xa8, 0x91, 0x43, 0xfc, 0xd2, 0x30, 0x14];

unsafe extern "C" {
    fn g5_free_reserve(f: *const c_void, period: u32, drive: u32, read: u32) -> f64;
}

fn pulses(wire: &[u8], start: u64) -> Vec<(u64, bool)> {
    let mut tx = vec![];
    for t in slots(wire) {
        for level in [true, false] {
            let end = if level { 0. } else { 6250. / 16. };
            tx.push((start + 3 * ((t + end) / 3.).round() as u64, level));
        }
    }
    tx
}

#[derive(Clone, Copy, Default)]
struct Return {
    trip_mv: f64,
    current: f64, // µA for a sustained high
    tau: f64,     // µs
    edge: f64,    // pC displaced by one transition, opposite signs
}

impl Return {
    fn drive(self, tx: &[(u64, bool)]) -> impl FnMut(u64) -> (f64, f64) + '_ {
        let mut i = 0;
        let mut flux = 0.;
        let dt = 1. / 240.;
        let retain = if self.tau > 0. {
            f64::exp(-dt / self.tau)
        } else {
            0.
        };
        move |tick| {
            // Average on [tick-1,tick), including the previous light history.
            while i < tx.len() && tx[i].0 < tick {
                i += 1;
            }
            let high = i % 2 != 0;
            let target = if high { self.current } else { 0. };
            let next = target + (flux - target) * retain;
            let mean = target + (flux - next) * self.tau / dt;
            flux = next;
            let coupled = if i > 0 && tick - tx[i - 1].0 <= 6 {
                self.edge / (6. * dt) * if high { -1. } else { 1. }
            } else {
                0.
            };
            (mean + coupled, if high { self.trip_mv } else { 0. })
        }
    }
}

fn count(r: Record) -> u32 {
    let bits = r.bits & (TX - 1);
    let n = bits.trailing_ones();
    assert_eq!(
        bits,
        (1 << n) - 1,
        "Inspect a second crossing before reducing the nine G5 samples"
    );
    n
}

fn groups(words: &[Record]) -> [[usize; 10]; 4] {
    let mut groups = [[0; 10]; 4];
    for pair in words.windows(2) {
        let [a, b] = [pair[0], pair[1]];
        assert_eq!(b.start - a.start, G, "Break transmitter history at any gap");
        let bin = usize::from(a.bits & TX != 0) * 2 + usize::from(b.bits & TX != 0);
        groups[bin][count(b) as usize] += 1;
    }
    groups
}

// Use quiet probes only. Start with free discharge. Otherwise move the
// pull-down earlier, in bus steps, then slide reads at fixed pull onset.
fn tune(unit: Unit, b: Profile) -> Profile {
    let mut ask = ambient::probes(unit, false);
    if let Some(p) = ambient::place(b, &mut ask) {
        return p;
    }
    let setting = |steps, post| Profile {
        bias: Bias::TimedDown,
        delay: 3 * steps - post,
        post,
        ..b
    };
    let (mut lo, mut hi) = (1, b.program().slots() / 3);
    while lo < hi {
        let mid = (lo + hi) / 2;
        if ask(setting(mid, 0)) > 5 {
            lo = mid + 1;
        } else {
            hi = mid;
        }
    }
    while lo <= b.program().slots() / 3 {
        if let Some(p) = (0..=3 * lo).map(|j| setting(lo, j)).find(|&p| ask(p) == 5) {
            return p;
        }
        lo += 1;
    }
    panic!("Check pull timing and recharge before measuring a shadow")
}

// While sending, how far into a low run can the code still differ
// from the level observed before the transmission? Hold out the last run.
fn memory(words: &[Record]) -> (usize, usize) {
    let base = count(words[0]);
    let mut worst = 0;
    let mut age = 0;
    let mut tail = 0;
    for &r in words {
        if r.bits & TX != 0 {
            worst = worst.max(tail);
            tail = 0;
            age = 0;
        } else {
            age += 1;
            if count(r) != base {
                tail = age;
            }
        }
    }
    (worst, tail)
}

// Causal replays: same command and electrical actions, with or without
// return current and peer light. The host sees the answer for scoring.
struct Trial {
    unit: Unit,
    p: Profile,
    cm: f64,
    log: Vec<Access>,
    tx: Vec<(u64, bool)>,
    reply: f64,
    join: usize,
}
impl Trial {
    fn new(unit: Unit, mut p: Profile, cm: f64) -> Self {
        p.monitor = true;

        let start = 25 * 240;
        let tx = pulses(&FA, start);
        let reply = start as f64 / 240. + 8e7 / 115200. + 122.45;
        p.duration_us = (reply + F8.len() as f64 * 1e7 / 115200. + 20.).ceil() as u64;
        let (log, words) = execute(unit, p, &[]);
        let join = words.partition_point(|r| r.start < ((reply - 2.) * 240.) as u32);
        Self {
            unit,
            p,
            cm,
            log,
            tx,
            reply,
            join,
        }
    }

    fn capture(&self, light: Return, answer: bool) -> Vec<Record> {
        self.mixed(light, Return::default(), answer)
    }
    fn mixed(&self, light: Return, slow: Return, answer: bool) -> Vec<Record> {
        let wire: &[u8] = if answer { &F8 } else { &[] };
        let f = circuit(self.unit, self.p, wire, self.cm, self.reply, 1.);
        let mut x = light.drive(&self.tx);
        let mut y = slow.drive(&self.tx);
        let words = respond(self.unit, self.p, &self.log, f, &self.tx, |tick| {
            let (i, a) = x(tick);
            let (j, b) = y(tick);
            (i + j, a + b)
        });
        // Independently check the marker at instruction issue. On this
        // schedule CCOUNT precedes release issue by two cycles.
        for r in &words {
            let at = u64::from(r.start + 2 + 3 + G - 52 - self.p.post as u32 + 9);
            let n = self.tx.partition_point(|e| e.0 <= at);
            assert_eq!(
                r.bits & TX != 0,
                n % 2 == 1,
                "Check the sampled G46 input and the marker's instruction slot"
            );
        }
        words
    }
}

// Relative to a second execution with the same local actions and no
// peer. Attribute changes to the nearest transmitted bit in the reply.
fn reply_slot(at: u32, reply: f64) -> Option<usize> {
    let k = ((f64::from(at) + 5. - reply * 240.) / (6250. / 3.)).round() as i32;
    let n = usize::try_from(k).ok()?;
    let byte = F8.get(n / 10)?;
    let bit = n % 10;
    (bit < 9 && ((u16::from(*byte) * 2) >> bit) & 1 == 0).then_some(n)
}

fn score(t: &Trial, quiet: &[Record], data: &[Record]) -> (u32, u32, usize) {
    assert_eq!(data.len(), quiet.len());
    assert_eq!(data[..t.join], quiet[..t.join]);
    let mut visible = 0u128;
    let mut marked = 0u128;
    let mut flags = 0;
    let end = data.len() - 4;
    assert!(
        f64::from(data[end].start) > (t.reply + F8.len() as f64 * 1e7 / 115200.) * 240.,
        "Capture the complete reply and leave four reference gates after it"
    );
    assert_eq!(
        quiet[end..],
        data[end..],
        "Extend the capture through the last visible effect"
    );
    for i in t.join..end {
        let flag = count(data[i]) < 9
            && ambient::contrast(count(data[i - 4]), count(data[i]), count(data[i + 4]));
        if data[i] == quiet[i] {
            assert!(!flag, "Check for a local imitation of a peer flash");
            continue;
        }
        let slot = reply_slot(data[i].start, t.reply)
            .expect("Verify each change against the entire reply before attributing it to a flash");
        visible |= 1 << slot;
        if flag {
            flags += 1;
            marked |= 1 << slot;
        }
    }
    (visible.count_ones(), marked.count_ones(), flags)
}

fn optical(current: f64) -> Return {
    Return {
        current,
        tau: 0.035,
        ..Default::default()
    }
}

// First contradiction of the old quiet maximum in a complete G46
// low interval, ignoring pre-transmit records and the final pause.
fn later_crossing(words: &[Record], old: u32) -> Option<(f64, u32)> {
    let lit = |r: &Record| r.bits & TX != 0;
    let first = words.iter().position(lit)?;
    let last = words.iter().rposition(lit)?;
    let pair = words[first..last]
        .windows(2)
        .find(|p| !lit(&p[0]) && !lit(&p[1]) && count(p[1]) > old)?;
    Some((
        (pair[1].start - words[first].start) as f64 / 240.,
        count(pair[1]),
    ))
}

fn shadow(unit: Unit, base: Profile) {
    let mut far = None;
    // tools/ambient.py, centered 2 cm disk and the thermal cone.
    for (cm, background, current) in [
        (20., 21.780, 0.0014),
        (10., 18.109, 0.0147),
        (5., 8.257, 0.0855),
        (2.5, 0.277, 0.3462),
    ] {
        let b = Profile { background, ..base };

        let p = tune(unit, b);

        let test = Trial::new(unit, p, cm);
        let zero = test.capture(Return::default(), false);
        let alone = test.capture(optical(current), false);
        let both = test.capture(optical(current), true);
        let self_hits = delta(&alone, &zero);
        let peer_hits = delta(&alone, &both);
        let fixed = Trial::new(
            unit,
            Profile {
                background,
                ..*far.get_or_insert(p)
            },
            cm,
        );
        let static_alone = fixed.capture(optical(current), false);
        let previous = count(static_alone[4]);
        let static_both = fixed.capture(optical(current), true);
        let stale = later_crossing(&static_both, 5);
        println!("later crossing during outgoing packet {stale:?}");
        assert_eq!(
            stale.map(|(_, n)| n),
            (cm < 20.).then_some(9),
            "Test for loss of the old quiet boundary during transmission"
        );
        let static_changes = delta(&static_alone, &static_both);
        let old = score(&fixed, &static_alone, &static_both);
        let new = score(&test, &alone, &both);
        let flashes = slots(&F8).len() as u32;
        assert_eq!(
            (new.0, new.1),
            (flashes, flashes),
            "Check every occupied slot of the retuned reply"
        );
        println!("fixed vs tuned (changed pulses, marked pulses, flags) {old:?} {new:?}");
        assert_eq!(count(zero[4]), 5);
        assert!(
            peer_hits > 0 && both[..test.join] == alone[..test.join],
            "Confirm the peer response independently of local light"
        );
        if cm == 5. || cm == 10. {
            assert!(
                self_hits == 0 && static_changes == 0,
                "Retest the fixed setting while the target shades the diode"
            );
        }
        println!("{cm} cm bg {background} fixed count {previous} reply {static_changes} {:?} delay {} post {}, own changes {self_hits} peer full reply {peer_hits}",p.bias,p.delay,p.post);
    }
}

fn delta(a: &[Record], b: &[Record]) -> usize {
    assert_eq!(a.len(), b.len());
    a.iter().zip(b).filter(|(x, y)| x != y).count()
}

// Change the background during the train itself. Contrast a fast
// response with a slow one that can hide decreasing background.
fn moving(trial: &mut Trial) {
    let old = trial.p.extra_current;
    for sign in [-1, 0, 1] {
        trial.p.extra_current = match sign {
            -1 => |t| -ambient::drift(t),
            0 => old,
            _ => ambient::drift,
        };
        for tau in [0.035, 1e7 / 115200.] {
            let local = Return { tau, ..optical(2.) };
            let alone = trial.capture(local, false);
            let both = trial.capture(local, true);
            let changed = later_crossing(&both, 5);
            let hits = score(trial, &alone, &both);
            println!("drift {sign} tau {tau:.3} later crossing {changed:?} before reply {} hits {hits:?}", count(both[trial.join-1]));
            let end = both.iter().rposition(|r| r.bits & TX != 0).unwrap();
            let train = &both[..=end];
            let witness = contradiction(train);
            if let Some(index) = witness {
                assert_eq!(
                    contradiction(&train[..index]),
                    None,
                    "Detect the reversal using only observations available so far"
                );
            }
            assert_eq!(
                witness.is_some(),
                sign < 0,
                "Compare ordered histories under both signs of drift"
            );
            assert_eq!(
                changed.is_some(),
                sign < 0 && tau < 1.,
                "Check whether slow recovery masks a decrease in background"
            );
            if tau > 1. {
                assert_eq!(
                    predict(train, 0.01).is_some(),
                    sign == 0,
                    "Check whether the steady single-decay explanation survived drift"
                );
            }
            if sign >= 0 {
                assert!(
                    changed.is_none(),
                    "Check whether a second effect delays discharge"
                );
            }
        }
    }
    trial.p.extra_current = old;
}

fn history(trial: &Trial, control: &[Record]) {
    let slow_edge = Return {
        tau: 2.,
        ..optical(60.)
    };
    let byte = Return {
        tau: 1e7 / 115200.,
        ..optical(2.)
    };
    let none = Return::default();
    for (name, fast, slow) in [
        ("strong", optical(60.), none),
        ("two us", slow_edge, none),
        ("one byte", none, byte),
        ("fast + byte", optical(60.), byte),
        ("two us + byte", slow_edge, byte),
    ] {
        let v = trial.mixed(fast, slow, true);
        let (before, after) = v.split_at(trial.join);
        let tail = memory(&before[4..]);
        let diff = delta(after, &control[trial.join..]);
        println!("{name} changed low positions {tail:?} reply differences {diff}");
        if name == "one byte" {
            let absent = trial.capture(none, false);
            let alone = trial.capture(byte, false);
            assert_eq!(
                absent[trial.join..],
                alone[trial.join..],
                "Check whether quiet itself still distinguishes the two histories"
            );
            println!(
                "reply without vs with memory {:?} {:?}",
                score(trial, &absent, control),
                score(trial, &alone, &v)
            );
        }
        if slow.current == 0. {
            assert_eq!(
                diff, 0,
                "Check how much local history survived into the reply"
            );
        } else {
            assert!(
                tail.0 < tail.1 && diff > 0,
                "Check the held-out gap before reusing a quiet count"
            );
        }
        if name == "strong" {
            continue;
        }
        // Truncate at the final marker. No G5 data from the subsequent
        // quiet interval or reply participates in model selection.
        let end = before.iter().rposition(|r| r.bits & TX != 0).unwrap();
        assert!(
            contradiction(&before[..=end]).is_none(),
            "Check whether stationary superposed tails preserve the ordering"
        );
        let forecast = predict(&before[..=end], 0.01);
        if name == "two us + byte" {
            assert!(
                forecast.is_none(),
                "Revisit whether two time scales fit a single decay"
            );
        } else {
            let (lo, hi) = forecast.expect("Inspect the low gaps for a second source of memory");
            let step = G as f64 / 240.;
            assert!(
                lo <= (tail.1 + 1) as f64 * step && hi >= tail.1 as f64 * step,
                "Compare the prediction with the last changed and first quiet reading"
            );
        }
    }
}

fn aperture(unit: Unit, base: Profile, mv: i32) -> Vec<[Interval; 4]> {
    let unit = Unit {
        falling: (1.403 + mv as f64 * 0.001) / 3.3,
        ..unit
    };
    let p = tune(unit, base);
    assert_eq!(p.bias, Bias::Floating);
    let read = G - 52 - p.post as u32 + 4;
    let f = circuit(unit, p, &[], 5., 0., 1.);
    let margin = unsafe { g5_free_reserve(f.0, G, 30, read) };
    let mut trial = Trial::new(unit, p, 20.);
    let control = trial.capture(Return::default(), true);
    let join = trial.join;
    assert!(control[4..join].iter().all(|&r| count(r) == 5));
    println!("Offset {mv} mV, read {read}, quiet reserve {margin} cycles");

    for light in [
        Return {
            current: 0.405,
            ..Default::default()
        },
        optical(0.405),
    ] {
        let c = trial.capture(light, true);
        let (now, [delayed, _, _, paired]) = slopes(&c[..join], read as f64, true);
        let (k, m) = delayed.expect("Check phase coverage before estimating a fraction of a read");
        assert!(
            k.0 <= base.background / light.current
                && base.background / light.current <= k.1
                && m.0 <= margin
                && margin <= m.1,
            "Compare inferred reserve with the independent free crossing"
        );
        if light.tau == 0. {
            let (_, immediate) =
                now.expect("Check the zero-lag calculation against the instantaneous stimulus");
            assert!(immediate.0 <= margin && margin <= immediate.1);
        } else {
            let (_, interval) = paired.expect("Check whether the two edges share a response");
            assert!(
                interval.0 <= margin && margin <= interval.1,
                "Check the paired edge bounds against the free crossing"
            );
        }
    }
    if mv == 0 {
        moving(&mut trial);
        history(&trial, &control);
        let edge = Return {
            edge: 0.165,
            ..Default::default()
        };
        let light = optical(0.405);
        let trip = Return {
            trip_mv: 28.,
            ..Default::default()
        };
        let mut interior = None;
        for (name, source) in [
            ("light", light),
            ("trip", trip),
            ("edges", edge),
            (
                "combined",
                Return {
                    edge: edge.edge,
                    ..light
                },
            ),
        ] {
            let c = trial.capture(source, true);
            assert_eq!(c[join..], control[join..]);
            let hist = groups(&c[4..join]);
            let changed = hist.map(|row| row.iter().sum::<usize>() - row[5]);
            println!(
                "{name} changes LL LH HL HH {changed:?}, interior {:?}",
                hist[3]
            );
            if name == "edges" {
                assert_eq!(
                    changed[3], 0,
                    "Check whether switching still reaches the interior"
                );
            } else {
                assert_eq!(
                    *interior.get_or_insert(hist[3]),
                    hist[3],
                    "Compare the same interior reading before testing the edges"
                );
            }
            if name == "trip" || name == "combined" {
                assert!(
                    slopes(&c[..join], read as f64, true)
                        .1
                        .iter()
                        .all(Option::is_none),
                    "Test competing electrical causes before interpreting a fitted margin"
                );
            }
        }
    }
    if mv != 0 {
        let mut results = vec![];
        for step in 0..G / 3 {
            trial.tx = pulses(&FA, 25 * 240 + 3 * u64::from(step));
            let c = trial.capture(optical(0.405), false);
            let (_, fits) = slopes(&c[..join], read as f64, false);
            let extract = |fit: Fit| {
                let (_, m) = fit.unwrap_or(((0., 0.), (0., 1.)));
                assert!(
                    m.0 <= margin && margin <= m.1,
                    "Check the inferred interval at APB start {step}"
                );
                m
            };
            results.push(fits.map(extract));
        }
        return results;
    }
    vec![]
}

pub(super) fn run(base: Profile) {
    let unit = Unit {
        pad_pf: 4.,
        pull_ohm: 37000,
        falling: 1.403 / 3.3,
        rising: 0.58,
        ..Unit::default()
    };
    let b = Profile {
        stride: G,
        io: 9,
        packed: true,
        apb: true,
        drive: 250.,
        scene: 5,
        background: 22.05,
        duration_us: 15,
        bias: Bias::Floating,
        delay: 0,
        ..base
    };
    shadow(unit, b);
    let [left, _, right] = [-3, 0, 3].map(|mv| aperture(unit, b, mv));
    for (j, label) in ["variable", "shared", "both markers", "both edges"]
        .iter()
        .enumerate()
    {
        let n = left
            .iter()
            .zip(&right)
            .filter(|(l, r)| l[j].0 > r[j].1)
            .count();
        let mut pairs = 0;
        for k in 0..left.len() {
            for i in 0..left.len() {
                if left[i][j].0.max(left[k][j].0) > right[i][j].1.min(right[k][j].1) {
                    pairs += 1;
                }
            }
        }
        println!(
            "{label} separated {n}/{} APB phases, {pairs} ordered pairs, first {:.3?} {:.3?}",
            left.len(),
            left[0][j],
            right[0][j]
        );
    }
}

fn slots(wire: &[u8]) -> Vec<f64> {
    let mut positions = Vec::new();
    for (i, byte) in wire.iter().enumerate() {
        for j in 0..9 {
            if ((u16::from(*byte) * 2) >> j) & 1 == 0 {
                positions.push((10 * i + j) as f64 * 6250. / 3.);
            }
        }
    }
    positions
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn the_second_start_belongs_to_the_next_byte() {
        let slot = |i: u32| reply_slot(240 + (i * 6250 + 1) / 3 - 5, 1.);
        assert_eq!(slot(9), None);
        assert_eq!(slot(10), Some(10));
        assert_eq!(slot(80), None);
        assert_eq!((0..80).filter(|&i| slot(i).is_some()).count(), 46);
    }
}
