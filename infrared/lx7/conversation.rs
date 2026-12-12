// Can the assembled instrument supply the evidence used in a conversation?
use super::*;

unsafe extern "C" {
    fn g5_place(words: *const Reading, n: u32, setting: *mut i32) -> i32;
    fn g5_listen(words: *const Reading, n: u32, out: *mut u8) -> i32;
}

fn tune(unit: Unit, base: Profile) -> Profile {
    let mut answers = Vec::new();
    loop {
        let mut s = [0; 5];
        let state = unsafe { g5_place(answers.as_ptr(), answers.len() as u32, s.as_mut_ptr()) };
        let [center, down, pre, up, between] = s.map(|v| v as usize);
        let pull = down + up;
        // Moving NOPs into all nine gaps advances the fifth read
        // by five gaps. Compensate before spreading the bank.
        let read = center + 5 * between;
        assert!(
            state >= 0 && answers.len() < 200,
            "Recheck the calibration search range"
        );
        let p = Profile {
            pre: pre as u32,
            between,
            post: 197 - read,
            delay: if pull == 0 { 0 } else { read - pull - 7 },
            bias: if up != 0 {
                Bias::LateUp(up)
            } else if pull == 0 {
                Bias::Floating
            } else {
                Bias::TimedDown
            },
            ..base
        };
        let (log, _) = execute(unit, p, &[]);
        let t = log[3].tick;
        let j = if pre == 0 { 4 } else { 6 };
        if pre != 0 {
            assert_eq!(log[4].tick - t, 12);
            assert_eq!(log[5].tick - log[4].tick, pre as u64);
        }
        if pull != 0 {
            assert_eq!(log[j].tick - t, pull as u64);
        }
        assert_eq!(
            log[j + 1].tick - t,
            210,
            "Keep the off label after all ten reads"
        );
        assert_eq!(log[j + 2].tick - t, 219);
        assert_eq!(log[j + 3].tick - t, 249);
        if state == 1 {
            return p;
        }
        let codes = capture(unit, p, &log, &[], 5., 0., 1.);
        answers.extend_from_slice(&codes[..8]);
    }
}

fn decode(words: &[Reading], out: &mut [u8; 184]) -> i32 {
    unsafe { g5_listen(words.as_ptr(), words.len() as u32, out.as_mut_ptr()) }
}

fn interruptions(unit: Unit, p: Profile) {
    let p = Profile {
        duration_us: 960,
        ..p
    };
    let wire = [0, 255, 0, 255, 0, 255, 0, 255];
    let mut out = [0; 184];
    let read = |profile| {
        let (log, _) = execute(unit, profile, &[]);
        capture(unit, profile, &log, &wire, 20., 107.8, 1.)
    };
    let reference = read(p);
    assert_eq!(decode(&reference, &mut out), 8);
    assert_eq!(&out[..8], &wire);
    let stalled = read(Profile {
        stall_gate: Some((222, 3)),
        ..p
    });
    assert_eq!(
        decode(&stalled, &mut out),
        -1,
        "Break on a changed packed span or cadence"
    );
    // Same instructions and timestamps. Delay the application of the pull
    // by one bus cycle during the first data pulse, including nearby gates.
    let shifted = read(Profile {
        slip: |i| if (220..=227).contains(&i) { 3 } else { 0 },
        ..p
    });
    assert_eq!(reference.len(), shifted.len());
    let mut changed = 0;
    for (a, b) in reference.iter().zip(&shifted) {
        assert_eq!((a.start, a.end), (b.start, b.end));
        changed += usize::from(a.code != b.code);
    }
    let n = decode(&shifted, &mut out);
    println!(
        "3-cycle stall flagged, hidden pad delay changed {changed} readings, yielded {n} bytes"
    );
    assert_eq!(
        n, 0,
        "Recheck run consistency after a silent change in pad timing"
    );
    assert!(
        changed > 0,
        "Place the delay across the incoming data pulse"
    );
}

pub(super) fn run(base: Profile) {
    let wire: Vec<u8> = (0..136).map(|i| (i * 71) as u8).collect();
    for (b, background, scene) in [
        (false, 0., 0),
        (true, 0.3, 5),
        (true, 22.05, 5),
        (true, 45., 5),
        (false, 26.95, 1),
    ] {
        let unit = if b {
            Unit {
                pad_pf: 4.,
                pull_ohm: 37000,
                falling: (if background == 45. { 1.398 } else { 1.403 }) / 3.3,
                rising: 0.58,
                ..Unit::default()
            }
        } else {
            Unit::default()
        };
        let p = tune(
            unit,
            Profile {
                duration_us: 15,
                io: 9,
                scene,
                background,
                stride: 249,
                monitor: true,
                packed: true,
                apb: true,
                ..base
            },
        );
        let quiet = [6, 9, 12].map(|io| {
            let alt = Profile { io, ..p };
            let (log, _) = execute(unit, alt, &[]);
            let codes = capture(unit, alt, &log, &[], 5., 0., 1.);
            (codes[6].start - codes[5].start, codes[6].code)
        });
        println!(
            "scene {scene} background {background} {:?} early {} delay {} post {} spacing {} cadence/quiet {quiet:?}",
            p.bias, p.pre, p.delay, p.post, 1 + p.between
        );
        if scene == 5 && p.pre != 0 {
            interruptions(unit, p);
        }
        for power in [9., 144.] {
            let p = Profile {
                duration_us: 12100,
                ..p
            };
            let (log, _) = execute(unit, p, &[]);
            let codes = capture(unit, p, &log, &wire, (3600f64 / power).sqrt(), 107.8, 1.);
            let mut out = [0; 184];
            let n = decode(&codes, &mut out);
            println!("  {power} uW/cm2 -> {n} bytes");
            assert_eq!(
                n, 136,
                "Recheck the quiet probes and action times on the compiled loop"
            );
            assert_eq!(&out[..n as usize], &wire);
        }
    }
}
