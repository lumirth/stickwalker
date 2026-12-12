//! An IRAM program on the pinned K150. No boot ROM or application.
//! ESP-IDF v5.5.1 S3 system_reg.h, gpio_reg.h and io_mux_reg.h.
use emu_core::{Bus, CostModel, ExecutionFacts, LifecycleFacts, MemoryAccessKind};
use esp32s3::{
    board::k150::{self, Unit, EXPANSION_G5},
    timeline::Timeline,
};
use esp_soc::SocBus as _;
use std::{cell::RefCell, ffi::c_void, rc::Rc};

const GPIO: u32 = 0x60004000;
const BIT: u32 = 1 << EXPANSION_G5;
const RAM: u32 = 0x3fca0000;
const PC: u32 = 0x40380000;
const MUX: u32 = 0x60009018;
const INPUT: u32 = 0x1200;
const PULL: u32 = 0x80;
const PROGRAMS: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/programs.bin"));
const TICKS: u64 = esp32s3::periph::CPU_HZ / 1_000_000;

#[repr(C)]
#[derive(Clone, Copy)]
struct Reading {
    start: u32,
    end: u32,
    code: u32,
}

unsafe extern "C" {
    fn g5_new(
        supply: f64,
        pf: f64,
        leak: f64,
        pull: f64,
        fall: f64,
        rise: f64,
        cm: f64,
        start: f64,
        byte: i32,
        scene: i32,
    ) -> *mut c_void;
    fn g5_free(f: *mut c_void);
    fn g5_step(f: *mut c_void, until: f64, drive: bool, down: bool) -> bool;
    fn g5_decode(codes: *const Reading, count: u32, reserve: i32, reject_late: bool) -> i32;
}
struct Circuit(*mut c_void);
impl Drop for Circuit {
    fn drop(&mut self) {
        unsafe { g5_free(self.0) }
    }
}

// The instruction stream is signal-independent. Discover the schedule from
// one execution, then check every access again with feedback. This shortcut
// is invalid for a program that branches on the pad.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
struct Access {
    tick: u64,
    address: u32,
    write: Option<u32>,
}

#[derive(Clone, Copy)]
struct Profile {
    early_ticks: u64,
    io: u32,
    stall_gate: Option<usize>,
    filter: bool,
    delay: usize,
    scene: i32,
}
impl Profile {
    // From g5.S: 86 non-I/O instructions and 14 I/O instructions.
    fn period(self) -> f64 {
        f64::from(86 + 14 * self.io) / 80.
    }
}
struct Price {
    profile: Profile,
    pulls: usize,
    events: Rc<RefCell<Vec<Access>>>,
}
impl CostModel for Price {
    fn lifecycle(&mut self, _: &LifecycleFacts) -> Result<(), String> {
        Ok(())
    }
    fn cycles(&mut self, _: &ExecutionFacts<'_>) -> Result<u32, String> {
        Err("Require timed MMIO".into())
    }
    fn cycles_at(&mut self, f: &ExecutionFacts<'_>, cycle: u64) -> Result<u32, String> {
        for a in f.accesses {
            assert!(a.fault.is_none());
            if (GPIO..=MUX).contains(&a.address) {
                let write = (a.kind == MemoryAccessKind::Write).then_some(a.value);
                self.events.borrow_mut().push(Access {
                    tick: cycle * 3,
                    address: a.address,
                    write,
                });
                let mut cost = self.profile.io;
                if a.address == MUX && a.value & PULL != 0 {
                    cost += u32::from(self.profile.stall_gate == Some(self.pulls));
                    self.pulls += 1;
                }
                return Ok(cost);
            }
        }
        Ok(1)
    }
}
const END: u64 = 212 * TICKS;
fn execute(unit: Unit, p: Profile, edges: &[(u64, bool)]) -> (Vec<Access>, Vec<Reading>) {
    let (mut m, _board) = k150::machine_with_unit(Default::default(), unit).unwrap();
    let events = Rc::new(RefCell::new(vec![]));
    m.set_cost_model(Box::new(Price {
        profile: p,
        pulls: 0,
        events: events.clone(),
    }))
    .unwrap();
    m.bus.write32(0x600c0010, 4).unwrap();
    m.bus.write32(0x600c0060, 1 << 10).unwrap();
    m.bus.write32(GPIO + 0x568, 0x500).unwrap();
    assert_eq!(m.bus.periph.frequencies(), (80_000_000, 80_000_000));
    let (images, tail) = PROGRAMS.as_chunks::<{ PROGRAMS.len() / 64 }>();
    assert!(tail.is_empty());
    let code = &images[p.delay];
    m.bus.load_bytes(PC, code).unwrap();
    m.cores[0].pc = PC;
    let input = if p.filter { INPUT | 0x8000 } else { INPUT };
    for (i, v) in [BIT, RAM, GPIO, MUX, input, input | PULL]
        .into_iter()
        .enumerate()
    {
        m.cores[0].set_ar(i as u8, v);
    }
    m.bus.gpio_set_input(EXPANSION_G5, false);
    for &(at, level) in edges {
        m.bus.schedule_gpio(at, EXPANSION_G5, Some(level)).unwrap();
    }
    Timeline::default().run_to(&mut m, END).unwrap();
    assert_eq!(m.bus.cycles, END);
    assert!(
        (PC..PC + code.len() as u32).contains(&m.cores[0].pc),
        "LX7 left probe"
    );
    let n = (m.cores[0].get_ar(1) - RAM) / 48;
    assert!(
        n >= 4 && (n + 1) * 48 <= 8192,
        "Allow an unfinished group in the 8 KiB capture buffer"
    );
    let codes = (0..n)
        .map(|i| {
            let mut highs = 0;
            for j in 0..10 {
                let word = m.bus.read32(RAM + i * 48 + j * 4).unwrap();
                if word & BIT != 0 {
                    assert_eq!(highs, j, "nonmonotone readout");
                    highs += 1;
                }
            }
            Reading {
                start: m.bus.read32(RAM + i * 48 + 40).unwrap(),
                end: m.bus.read32(RAM + i * 48 + 44).unwrap(),
                code: highs,
            }
        })
        .collect();
    let log = events.take();
    // A 212 µs host stop can land mid-gate. SRAM publication uses a1.
    assert!(log.iter().filter(|e| e.write.is_none()).count() >= n as usize * 10);
    (log, codes)
}

fn run(unit: Unit, p: Profile, log: &[Access], byte: i32, cm: f64, start: f64) -> Vec<Reading> {
    let f = Circuit(unsafe {
        g5_new(
            f64::from(unit.l2_mv) / 1000.,
            unit.pad_pf,
            f64::from(unit.leakage_na),
            f64::from(unit.pull_ohm),
            unit.falling,
            unit.rising,
            cm,
            start,
            byte,
            p.scene,
        )
    });
    assert!(!f.0.is_null());
    let mut high = false;
    let (mut drive, mut down, mut out) = (false, false, false);
    let mut edges = vec![];
    let mut at = 0;
    let mut advance = |end: u64, drive, down| {
        while at < end {
            at += 1;
            let next = unsafe { g5_step(f.0, at as f64 / TICKS as f64, drive, down) };
            if next != high {
                edges.push((at, next));
                high = next;
            }
        }
    };
    let mut gate = 0;
    for a in log {
        // One 80 MHz cycle from issue to the assumed pad change.
        let mut change = a.tick + 3;
        if a.address == MUX && a.write.is_some_and(|v| v & PULL != 0) {
            if gate == 19 {
                change -= p.early_ticks;
            }
            gate += 1;
        }
        advance(change, drive, down);
        match (a.address, a.write) {
            (MUX, Some(v)) => {
                assert_eq!(v & !(PULL | 0x8000), INPUT, "Require digital G5 input");
                down = v & PULL != 0;
            }
            (addr, Some(BIT)) if addr == GPIO + 8 => out = true,
            (addr, Some(BIT)) if addr == GPIO + 0x24 => drive = true,
            (addr, Some(BIT)) if addr == GPIO + 0x28 => drive = false,
            (addr, None) if addr == GPIO + 0x3c => (),
            _ => panic!("Unmodeled MMIO {a:?}"),
        }
        assert!(!drive || (out && !down));
    }
    advance(END, drive, down);
    let (actual, codes) = execute(unit, p, &edges);
    assert!(
        actual == log,
        "Signal-dependent timing needs live circuit feedback"
    );
    codes
}

fn decode(codes: &[Reading], reserve: i32, reject_late: bool) -> i32 {
    unsafe { g5_decode(codes.as_ptr(), codes.len() as u32, reserve, reject_late) }
}

// Offline calibration costs separate trials. Inspect only quiet SRAM words.
// Keep the highest uncensored quiet count, choosing the shortest pull on ties.
fn calibrate(unit: Unit, mut p: Profile) -> Profile {
    let (mut lo, mut hi) = (0, 64);
    let mut best = None;
    while lo < hi {
        p.delay = (lo + hi) / 2;
        let (log, _) = execute(unit, p, &[]);
        let quiet = run(unit, p, &log, -1, 10., 0.);
        let dark = quiet[0].code;
        assert!(quiet[..4].iter().all(|v| v.code == dark));
        if dark == 10 {
            lo = p.delay + 1;
        } else {
            if dark != 0 {
                best = Some(p);
            }
            hi = p.delay;
        }
    }
    best.expect("No delay brackets the quiet crossing in this read window")
}

fn distance(a: &[Reading], b: &[Reading]) -> u32 {
    assert_eq!(a.len(), b.len());
    a.iter()
        .zip(b)
        .map(|(a, b)| a.code.abs_diff(b.code))
        .max()
        .unwrap()
}

fn compare(name: &str, unit: Unit, p: Profile, cm: f64) {
    let (log, zeros) = execute(unit, p, &[]);
    assert!(zeros.iter().all(|v| v.code == 0));
    let quiet = run(unit, p, &log, -1, cm, 16.);
    let silence = decode(&quiet, 0, false);
    let guarded = decode(&quiet, 0, true);
    if p.early_ticks == 0 {
        assert_eq!(guarded, -2, "Reject visibly late gates in darkness");
    }
    assert!(guarded < 0 && decode(&quiet, 1, true) == -2);
    let stalls = quiet
        .iter()
        .filter(|w| w.end - w.start != quiet[0].end - quiet[0].start)
        .count();
    assert_eq!(
        stalls,
        usize::from(p.stall_gate.is_some()),
        "Check in-band CCOUNT stamps"
    );
    assert_eq!((quiet[1].start - quiet[0].start) as f64 / 80., p.period());
    assert!(silence < 0, "Never resolve a byte from the silent control");
    let mut score = [[0; 4]; 4];
    let mut alternatives = [vec![], vec![]];
    for j in 0..16 {
        let start = 16. + p.period() * j as f64 / 16.;
        for (i, set) in alternatives.iter_mut().enumerate() {
            let byte = 0x56 + i as i32;
            let codes = run(unit, p, &log, byte, cm, start);
            for (row, (reserve, drop_late)) in
                score
                    .iter_mut()
                    .zip([(0, false), (1, false), (0, true), (1, true)])
            {
                let result = decode(&codes, reserve, drop_late);
                row[match result {
                    x if x == byte => 0,
                    -1 => 1,
                    -3 | -2 => 2,
                    _ => 3,
                }] += 1;
            }
            set.push(codes);
        }
    }
    // A pair is robust to independent ±1 code errors exactly when one
    // coordinate differs by at least three. The rival phase is unknown.
    let mut gaps = [0; 11];
    for a in &alternatives[0] {
        let d = alternatives[1]
            .iter()
            .map(|b| distance(a, b))
            .min()
            .unwrap();
        gaps[d as usize] += 1;
    }
    let safe = 16 - gaps[..3].iter().sum::<u32>();
    assert_eq!(
        score[3][3], 0,
        "A protected read accepted a wrong byte. Trace its first divergent gate"
    );
    if p.stall_gate.is_some() {
        assert!(
            score[0][3] > 0 && score[2][3] == 0 && score[2][0] > score[0][0],
            "Keep the late-read counterexample and its timestamp veto together"
        );
    }
    if p.early_ticks > 0 {
        assert!(
            silence == -1 && score[0] == score[2] && score[1][0] > score[0][0],
            "An electrical shift must stay invisible to CCOUNT"
        );
    }
    if p.io == 3 {
        assert!(
            gaps[0] > 0 && score[0][0] < 32,
            "Check the raw SRAM alias at coarse I/O timing"
        );
    }
    if p.scene == 4 {
        if p.delay == 9 {
            assert!(
                gaps[0] == 16 && score[0][2] == 32,
                "Exercise a censored dark crossing"
            );
        } else {
            assert!(
                gaps[0] == 0 && score[0][0] == 32,
                "Locate the quiet crossing before interpreting the signal"
            );
        }
    }
    if p.scene == 0 && p.io == 1 && !p.filter && p.stall_gate.is_none() && p.early_ticks == 0 {
        assert_eq!(
            (quiet[0].code, score[0][0], gaps[0]),
            (8, 32, 0),
            "Reconcile the independent dark crossing with the LX7 sample grid"
        );
    }
    println!(
        "{name:10} {cm:4.1} {:2} {:2} {silence:2} {:?} {:?} {:?} {:?} {:2} {safe:2}",
        p.delay, quiet[0].code, score[0], score[1], score[2], score[3], gaps[0]
    );
}

fn main() {
    let unit = Unit::default();
    let loaded = Unit {
        pull_ohm: 52_000,
        leakage_na: -50,
        falling: 0.38,
        rising: 0.61,
        ..unit
    };
    let base = Profile {
        early_ticks: 0,
        io: 1,
        stall_gate: None,
        filter: false,
        delay: 9,
        scene: 0,
    };
    println!(
        "case         cm  d  Q  S  match/?/quiet/wrong  reserve=1  drop-late   both   same >2"
    );
    for cm in [2.5, 5., 7.5, 10.] {
        compare("base", unit, base, cm);
    }
    for (name, p) in [
        (
            "stall",
            Profile {
                stall_gate: Some(19),
                ..base
            },
        ),
        (
            "pad-4ns",
            Profile {
                early_ticks: 1,
                ..base
            },
        ),
        (
            "pad-12ns",
            Profile {
                early_ticks: 3,
                ..base
            },
        ),
        ("IO2", Profile { io: 2, ..base }),
        ("IO3", Profile { io: 3, ..base }),
        (
            "filter",
            Profile {
                filter: true,
                ..base
            },
        ),
        ("BT", Profile { scene: 1, ..base }),
        ("940-low", Profile { scene: 2, ..base }),
        ("940-typ", Profile { scene: 3, ..base }),
    ] {
        compare(name, unit, p, 10.);
    }
    let slow = Profile { io: 3, ..base };
    compare("IO3-adjust", unit, calibrate(unit, slow), 10.);
    let joint = Profile { scene: 4, ..base };
    compare("joint", loaded, joint, 10.);
    compare("retimed", loaded, calibrate(loaded, joint), 10.);
}
