//! Ask the compiled loop for quiet transitions. The search receives
//! counts from SRAM. Only the observer knows the device and light.
use super::*;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
struct Exposure {
    desktop_cadence: i32,
    read: i32,
    pull: i32,
    reserve: i32,
}

unsafe extern "C" {
    fn place_reads(
        count: extern "C" fn(*mut c_void, i32, i32) -> i32,
        context: *mut c_void,
        divisor: i32,
    ) -> Exposure;
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum Timing {
    Direct,       // desktop budget, spare cycles spent driving high
    Aligned,      // same recharge policy, align pad writes
    Fixed(usize), // align writes and keep this many extra drive cycles
}

#[derive(Clone, Copy, Debug, PartialEq)]
enum Origin {
    Held, // same CCOUNT residue for each probe
    Walk, // negative control, unrelated probes use different residues
    All,  // repeat each query at all three residues
}

#[derive(Clone, Copy)]
struct Trial {
    unit: Unit,
    base: Profile,
    timing: Timing,
    origin: Origin,
    traffic: Option<f64>,
}

#[derive(Default)]
struct Audit {
    probes: usize,
    changed: usize,
    first: Option<u32>,
    mixed: bool,
    us: u64,
}

impl Trial {
    fn program(self, read: i32, pull: i32, late: usize) -> Profile {
        // R = 92 + 3k. Release to pull is R-P, pull-off at R+13,
        // drive at R+22. Delay the pull to a whole APB tick. Budget
        // six cycles before pull-off, including two spare cycles to move the reads.
        let tail = match self.timing {
            Timing::Fixed(n) => n,
            _ => (149 - read).max(0) as usize,
        };
        let pad = if self.timing == Timing::Direct { 0 } else { 6 };
        let shift = if pad == 0 {
            0
        } else {
            (pull - read).rem_euclid(3) as usize
        };
        assert!(shift + late <= pad);
        Profile {
            stride: read as u32 + 52 + (tail + pad) as u32,
            delay: (pull - 7) as usize + late,
            post: pad - shift - late,
            tail,
            ..self.base
        }
    }

    fn record(self, p: Profile, wire: &[u8], power: f64, start: f64) -> Vec<Reading> {
        let (log, _) = execute(self.unit, p, &[]);
        let release = log[3].tick;
        let next = log[7].tick;
        assert_eq!(next - release, p.stride as u64);
        assert_eq!(
            next - log[6].tick,
            30 + p.tail as u64,
            "Keep drive time independent of the read position"
        );
        assert_eq!(
            log[5].tick - log[4].tick,
            20 + (p.delay + p.post) as u64,
            "Check pull width after sliding the reads"
        );
        if self.timing != Timing::Direct {
            assert!(
                log.iter().all(|a| a.tick % 3 == p.launch as u64),
                "Align every pad action to the release residue"
            );
        }
        let codes = capture(self.unit, p, &log, wire, (3600. / power).sqrt(), start, 1.);
        assert!(
            codes
                .windows(2)
                .all(|r| r[1].start - r[0].start == p.stride),
            "Keep calibration on a uniform cadence"
        );
        codes
    }

    fn place(self, divisor: i32) -> (Exposure, Audit) {
        let mut search = Search {
            trial: self,
            audit: Audit::default(),
        };
        // Synchronous calls into query for the lifetime of search.
        let e = unsafe { place_reads(query, std::ptr::from_mut(&mut search).cast(), divisor) };
        (e, search.audit)
    }

    fn reserve(self, e: Exposure, a: &Audit) -> Option<i32> {
        (matches!(self.timing, Timing::Fixed(_)) && e.reserve > 0 && a.changed == 0 && !a.mixed)
            .then_some(e.reserve)
    }
}

struct Search {
    trial: Trial,
    audit: Audit,
}

extern "C" fn query(ptr: *mut c_void, read: i32, pull: i32) -> i32 {
    let s = unsafe { &mut *ptr.cast::<Search>() };
    let t = s.trial;
    let a = &mut s.audit;
    let p = t.program(read, pull, 0);
    let n = if t.origin == Origin::All { 3 } else { 1 };
    let drift = if t.origin == Origin::Held {
        0
    } else {
        a.probes
    };
    let mut result = 10;
    let mut seen = 0;
    for k in 0..n {
        let p = Profile {
            duration_us: (p.stride as u64 * 10).div_ceil(240) + 2,
            launch: (p.launch + drift + k) % 3,
            ..p
        };
        let wire: &[u8] = if t.traffic.is_some() { &[0, 0] } else { &[] };
        let codes = t.record(p, wire, 36., t.traffic.unwrap_or(0.));
        let residue = codes[0].start % 3;
        if n == 1 {
            a.mixed |= *a.first.get_or_insert(residue) != residue;
        }
        seen |= 1 << residue;
        // Allow two gates to settle. A maximum can survive some
        // traffic. Record disagreements even if a setting is found.
        let settled = &codes[2..9];
        let q = settled.iter().map(|r| r.code).max().unwrap();
        a.changed += usize::from(settled.iter().any(|r| r.code != q));
        a.us += p.duration_us;
        result = result.min(q as i32);
    }
    if n == 3 {
        assert_eq!(
            seen, 7,
            "Collect all three launch residues before taking the minimum"
        );
    }
    a.probes += 1;
    result
}

fn grid(b: Trial) {
    let wire: Vec<_> = (0..8).map(|i| (97 * i) as u8).collect();
    for drive in [f64::INFINITY, 500., 250.] {
        for (timing, divisor) in [
            (Timing::Aligned, 0),
            (Timing::Aligned, 6),
            (Timing::Fixed(30), 6),
            (Timing::Fixed(57), 6),
        ] {
            let mut complete = [0; 2];
            let mut total = [[0; 4]; 2];
            let mut measured = 0;
            let mut times = Vec::new();
            for mv in -16..=16 {
                let t = Trial {
                    unit: Unit {
                        falling: (1.4 + mv as f64 * 0.001) / 3.3,
                        ..b.unit
                    },
                    base: Profile { drive, ..b.base },
                    timing,
                    ..b
                };
                let (e, a) = t.place(divisor);
                times.push(a.us);
                measured += usize::from(t.reserve(e, &a).is_some());
                if e.pull == 0 {
                    continue;
                }
                let p = Profile {
                    duration_us: 870,
                    ..t.program(e.read, e.pull, 2)
                };
                for (i, power) in [4.5, 9.].into_iter().enumerate() {
                    let codes = t.record(p, &wire, power, 150.17);
                    assert_eq!(
                        codes[5].code, 7,
                        "Recheck the settled quiet count after moving the reads"
                    );
                    let score = joint_score(&codes, p.stride, &wire, 150.17, 1.);
                    complete[i] += usize::from(score == [wire.len(), 0, 0, 0]);
                    for (sum, n) in total[i].iter_mut().zip(score) {
                        *sum += n;
                    }
                }
            }
            println!("drive {drive} {timing:?} divisor {divisor} measured {measured} time {}..{} us complete {complete:?} totals {total:?}",times.iter().min().unwrap(),times.iter().max().unwrap());
        }
    }
}

pub(super) fn run(base: Profile, expanded: bool) {
    let unit = Unit {
        pad_pf: 4.,
        pull_ohm: 37000,
        falling: 1.403 / 3.3,
        rising: 0.58,
        ..Unit::default()
    };
    let base = Profile {
        packed: true,
        io: 9,
        background: 0.3,
        scene: 5,
        apb: true,
        ..base
    };
    let b = Trial {
        unit,
        base,
        origin: Origin::Held,
        timing: Timing::Fixed(57),
        traffic: None,
    };
    drift(b);
    phases(b);
    check_reference(b, expanded);
    if expanded {
        darkness(base);
        grid(b);
    }
}

// Keep the same light relative to release for this control. A launch
// offset of 1 or 2 moves the entire pad schedule one APB tick later.
fn phases(b: Trial) {
    let mut censored = 0;
    let mut reference = None;
    let wire = [0, 97, 194, 35];
    for launch in 0..3 {
        let t = Trial {
            base: Profile { launch, ..b.base },
            ..b
        };
        let (raw, _) = Trial {
            timing: Timing::Direct,
            ..t
        }
        .place(6);
        let (e, a) = t.place(6);
        assert!(
            t.reserve(e, &a).is_some(),
            "Hold launch residue and align all four writes before bracketing"
        );
        if launch == 0 {
            reference = Some(e);
        }
        let mut quiet = [0; 3];
        let mut depths = None;
        for (restart, q) in quiet.iter_mut().enumerate() {
            let start = 120.17 + if restart == 0 { 0. } else { 3. / 240. };
            let capture = |late| {
                let p = Profile {
                    launch: restart,
                    duration_us: 510,
                    ..t.program(e.read, e.pull, late)
                };
                (p, t.record(p, &wire, 4.5, start))
            };
            let (_, early) = capture(0);
            censored += usize::from(early[5].code == 10);
            let (p, codes) = capture(2);
            *q = codes[5].code;
            assert!((5..=9).contains(q), "Leave two counts for restart phase");
            let depth: Vec<_> = codes
                .iter()
                .take_while(|r| r.start < 500 * 240)
                .map(|r| *q - r.code)
                .collect();
            assert!(depth.contains(&1));
            assert_eq!(
                depths.get_or_insert_with(|| depth.clone()),
                &depth,
                "Check relative pad timing and clipping before relying on quiet subtraction"
            );
            assert_eq!(
                joint_score(&codes, p.stride, &wire, start, 1.),
                [wire.len(), 0, 0, 0]
            );
        }
        let (walk, mixed) = Trial {
            origin: Origin::Walk,
            ..t
        }
        .place(6);
        assert!(
            mixed.mixed && t.reserve(walk, &mixed).is_none(),
            "Check CCOUNT residue across calibration probes"
        );
        let (all, census) = Trial {
            origin: Origin::All,
            ..t
        }
        .place(6);
        assert_eq!(
            Some(all),
            reference,
            "Compare the minimum across three distinct launch residues"
        );
        println!("launch {launch} direct P={} aligned G={} R={} P={} reserve {} restart {quiet:?} walking P={} held/census {}/{} us",
            raw.pull,t.program(e.read,e.pull,2).stride,e.read,e.pull,e.reserve,walk.pull,a.us,census.us);
    }
    assert_eq!(
        censored, 3,
        "Check the clipped quiet control before shifting the reads"
    );
    let (fixed, _) = Trial {
        base: Profile {
            apb: false,
            ..b.base
        },
        ..b
    }
    .place(6);
    assert_eq!(Some(fixed), reference);
}

fn check_reference(b: Trial, expanded: bool) {
    let mut spurious = 0;
    for mv in if expanded { -16..=16 } else { 3..=3 } {
        let t = Trial {
            unit: Unit {
                falling: (1.4 + mv as f64 * 0.001) / 3.3,
                ..b.unit
            },
            base: Profile {
                drive: 250.,
                background: 0.,
                ..b.base
            },
            ..b
        };
        let (e, a) = t.place(6);
        assert!(
            e.pull > 0 && e.reserve == 0 && t.reserve(e, &a).is_none(),
            "Hold recharge constant so darkness cannot supply a float reference"
        );
        let recycled = Trial {
            timing: Timing::Aligned,
            ..t
        };
        let (bad, a) = recycled.place(6);
        if bad.reserve > 0 {
            assert_eq!(a.changed, 0);
            spurious += 1;
            assert_eq!(
                recycled.reserve(bad, &a),
                None,
                "Never infer a float margin when the recharge duration also moved"
            );
            println!(
                "dark variable recharge {mv:+} mV R={} raw reserve {}, fixed reserve {}",
                bad.read, bad.reserve, e.reserve
            );
        }
    }
    assert!(
        spurious > 0,
        "Include a slow recharge witness for the confounded search"
    );
    for background in [0., 0.1, 0.3] {
        let t = Trial {
            base: Profile {
                background,
                ..b.base
            },
            ..b
        };
        let (e, a) = t.place(6);
        let mut same = 0;
        let mut rejected = 0;
        let mut bracket = 0;
        let trials = if expanded { 8 } else { 1 };
        for i in 0..trials {
            let dirty = Trial {
                traffic: Some(i as f64 * 1.05),
                ..t
            };
            let (other, a) = dirty.place(6);
            same += usize::from(other == e);
            bracket += usize::from(other.reserve > 0);
            rejected += usize::from(dirty.reserve(other, &a).is_none());
        }
        assert_eq!(
            rejected, trials,
            "Withhold the reserve on inconsistent quiet probes"
        );
        println!("background {background} R={} P={} quiet {:?} traffic identical {same}, brackets {bracket}, withheld {rejected}/{trials}",e.read,e.pull,t.reserve(e,&a));
    }
}

fn darkness(base: Profile) {
    let wire = [0, 97, 194, 35];
    let mut complete = [[0; 4]; 2];
    let mut outcomes = [[0; 4]; 2];
    let mut visible = complete;
    for mv in -12..=12 {
        let t = Trial {
            unit: Unit {
                falling: (1.65 + mv as f64 * 0.001) / 3.3,
                rising: 0.58,
                ..Unit::default()
            },
            base: Profile {
                scene: 0,
                background: 0.,
                ..base
            },
            origin: Origin::Held,
            timing: Timing::Fixed(57),
            traffic: None,
        };
        let (e, a) = t.place(6);
        assert!(e.pull > 0 && e.read == 149 && t.reserve(e, &a).is_none());
        for (k, add) in [0, 39, 99, 174].into_iter().enumerate() {
            let p = Profile {
                duration_us: 510,
                ..t.program(e.read + add, e.pull, 2)
            };
            for (i, power) in [4.5, 9.].into_iter().enumerate() {
                let codes = t.record(p, &wire, power, 120.17);
                assert_eq!(codes[5].code, 7);
                visible[i][k] +=
                    usize::from(codes.iter().any(|r| r.code < 7 && r.start > 120 * 240));
                let score = joint_score(&codes, p.stride, &wire, 120.17, 1.);
                for (sum, n) in outcomes[i].iter_mut().zip(score) {
                    *sum += n;
                }
                complete[i][k] += usize::from(score == [wire.len(), 0, 0, 0]);
            }
        }
    }
    println!("dark any drop {visible:?} complete {complete:?} totals {outcomes:?}");
}

// Revisit the two sides of the learned boundary while the operating
// count stays unchanged. Use the same calibration launch throughout.
fn drift(b: Trial) {
    let (e, a) = b.place(6);
    let reserve = b.reserve(e, &a).unwrap();
    let edge = e.read + reserve;
    let wire = [0, 97, 194, 35];
    for pct in [-50, -30, -20, -10, -5, -1, 0, 1, 5, 10, 20] {
        let t = Trial {
            base: Profile {
                background: b.base.background * (1. + pct as f64 / 100.),
                ..b.base
            },
            ..b
        };
        // A wider pair asks if the extra time is still between half
        // and twice the calibration value, at the bus resolution.
        let witness = [
            edge,
            edge + 3,
            e.read + 3 * (reserve / 6),
            e.read + 2 * reserve,
        ]
        .map(|read| {
            let p = Profile {
                duration_us: 20,
                ..t.program(read, e.pull, 0)
            };
            let codes = t.record(p, &[], 4.5, 0.);
            assert!(codes[2..].iter().all(|r| r.code == codes[2].code));
            codes[2].code
        });
        let p = Profile {
            duration_us: 510,
            ..t.program(e.read, e.pull, 2)
        };
        let codes = t.record(p, &wire, 4.5, 120.17);
        let q = codes[5].code;
        let score = joint_score(&codes, p.stride, &wire, 120.17, 1.);
        if pct == 0 {
            assert_eq!(
                witness,
                [9, 8, 9, 8],
                "Revisit the learned boundary at the calibration residue"
            );
        }
        if pct == -30 {
            assert_eq!(
                (q, witness[3]),
                (7, 9),
                "Exercise drift that the operating count alone hides"
            );
        }
        println!("drift {pct:+}% quiet {q} edge and wider pair {witness:?} score {score:?}");
    }
}
