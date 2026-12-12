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
const _: () = assert!(
    INPUT & (3 << 10) == 0,
    "Update drive_high for the selected FUN_DRV"
);
const PULL: u32 = 0x80;
const UP: u32 = 0x100;
#[path = "g5/ambient.rs"]
mod ambient;
#[path = "g5/conversation.rs"]
mod conversation;
#[path = "g5/placement.rs"]
mod placement;
#[path = "g5/turn.rs"]
mod turn;

// These offsets come from assembler labels. Only move complete NOPs.
// The loop entry and the backwards jump stay where the assembler put them.
struct Image {
    key: (u32, bool, u32, bool),
    blob: &'static [u8],
    offset: usize,
    size: usize,
    pad: usize,
    pull: usize,
    reads: usize,
    off: usize,
    jump: usize,
}
impl Image {
    fn slots(&self) -> usize {
        (self.pull - self.pad) / 2
    }
    fn assemble(&self, delay: usize, tail: usize, post: usize) -> Vec<u8> {
        // Relocate the suffix first, then move the pull across delay.
        // The remaining prefix is all float time.
        let moved = tail + post;
        assert!(delay + moved <= self.slots());
        let mut body = self.blob[self.offset..self.offset + self.size].to_vec();
        body[self.pad..self.jump].rotate_left(2 * moved);
        body[self.off - 2 * moved..self.jump].rotate_right(2 * post);
        let start = self.pull - 2 * (delay + moved);
        body[start..self.reads - 2 * moved].rotate_left(2 * delay);
        body
    }
}
const PROGRAMS: &[Image] = include!(concat!(env!("OUT_DIR"), "/programs.rs"));
const TICKS: u64 = esp32s3::periph::CPU_HZ / 1_000_000;

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Reading {
    start: u32,
    end: u32,
    code: u32,
}

#[repr(C)]
struct Possibilities {
    flash: u32,
    blank: u32,
    feasible: bool,
}

unsafe extern "C" {
    fn quiet_span(cadence: u32, modes: u32) -> u32;
    fn phase_read(
        code: *const i32,
        n: u32,
        cadence: u32,
        frames: u32,
        error: u32,
        period_ppm: u32,
        modes: u32,
    ) -> Possibilities;
    fn g5_new(
        supply: f64,
        pf: f64,
        leak: f64,
        pull: f64,
        fall: f64,
        rise: f64,
        cm: f64,
        start: f64,
        wire: *const u8,
        length: u32,
        period_scale: f64,
        scene: i32,
        background: f64,
        drive: f64,
    ) -> *mut c_void;
    fn g5_joint(words: *const Reading, count: u32, cadence: u32, result: *mut i32);
    fn g5_stream(words: *const Reading, count: u32, result: *mut i32) -> u32;
    fn g5_free(f: *mut c_void);
    fn g5_step(
        f: *mut c_void,
        until: f64,
        drive: bool,
        down: bool,
        up: bool,
        extra: f64,
        shift_mv: f64,
    ) -> bool;
    fn g5_decode(
        mhz: u32,
        codes: *const Reading,
        count: u32,
        reserve: i32,
        reject_late: bool,
    ) -> i32;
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

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Bias {
    TimedDown,
    Floating,
    PullUp,
    LateUp(usize), // enable this many CPU cycles after release
}

#[derive(Clone, Copy)]
struct Profile {
    bias: Bias,
    extra_current: fn(u64) -> f64,
    between: usize, // delay NOPs moved into each gap between dedicated reads
    duration_us: u64,
    dma: bool,
    // Target cycles at 9 cycles per MMIO. Zero selects the 80 MHz register control.
    stride: u32,
    packed: bool,
    monitor: bool,
    pre: u32,
    early_ticks: u64,
    // Additional pull delay on successive gates, in CPU cycles.
    slip: fn(usize) -> u64,
    io: u32,
    stall_gate: Option<(usize, u32)>,
    filter: bool,
    apb: bool,
    delay: usize,
    tail: usize,
    post: usize,
    launch: usize,
    background: f64,
    drive: f64,
    scene: i32,
}
impl Profile {
    fn program(self) -> &'static Image {
        PROGRAMS
            .iter()
            .find(|image| image.key == (self.stride, self.packed, self.pre, self.monitor))
            .expect("Assemble the requested cadence")
    }
    // Count the two fixed instruction sequences in g5.S.
    fn mhz(self) -> u32 {
        if self.stride != 0 {
            240
        } else {
            80
        }
    }
    fn period(self) -> f64 {
        if self.stride != 0 {
            let writes = if self.pre == 0 { 4 } else { 6 };
            f64::from(self.stride - 9 * writes + writes * self.io) / 240.
        } else {
            f64::from(86 + 14 * self.io) / 80.
        }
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
                    tick: cycle * (240 / self.profile.mhz() as u64),
                    address: a.address,
                    write,
                });
                let mut cost = self.profile.io;
                if a.address == MUX && a.value & PULL != 0 {
                    if let Some((gate, extra)) = self.profile.stall_gate {
                        if gate == self.pulls {
                            cost += extra;
                        }
                    }
                    self.pulls += 1;
                }
                return Ok(cost);
            }
        }
        Ok(1)
    }
}
fn end_tick(p: Profile) -> u64 {
    p.duration_us * TICKS
}
fn execute(unit: Unit, p: Profile, edges: &[(u64, bool)]) -> (Vec<Access>, Vec<Reading>) {
    let (log, records) = observe(unit, p, edges);
    (log, falling_counts(records))
}

fn falling_counts(records: Vec<Record>) -> Vec<Reading> {
    records
        .into_iter()
        .map(|r| {
            assert!(
                r.end > r.start,
                "Packed timestamp overflow. Stop and start a new time base"
            );
            let code = r.bits.trailing_ones();
            assert_eq!(
                r.bits,
                (1 << code) - 1,
                "Investigate nonmonotonic G5 before reducing to a count"
            );
            Reading {
                start: r.start,
                end: r.end,
                code,
            }
        })
        .collect()
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct Record {
    start: u32,
    end: u32,
    bits: u32,
}

fn observe(unit: Unit, p: Profile, edges: &[(u64, bool)]) -> (Vec<Access>, Vec<Record>) {
    observe_inputs(unit, p, edges, &[])
}

fn observe_inputs(
    unit: Unit,
    p: Profile,
    edges: &[(u64, bool)],
    tx: &[(u64, bool)],
) -> (Vec<Access>, Vec<Record>) {
    let (mut m, _board) = k150::machine_with_unit(Default::default(), unit).unwrap();
    if p.dma {
        // EX276 streaming DMA with its completion interrupt pending.
        // IDF 5.5.1 SPI3, GDMA OUT0, interrupt_core0 and SYSTEM registers.
        use esp32s3::service::{attach, Profile as Service};
        attach(&mut m, Service::payload_only()).unwrap();
    }
    let events = Rc::new(RefCell::new(vec![]));
    if !p.dma {
        m.set_cost_model(Box::new(Price {
            profile: p,
            pulls: 0,
            events: events.clone(),
        }))
        .unwrap();
    }
    m.bus
        .write32(0x600c0010, if p.stride != 0 { 6 } else { 4 })
        .unwrap();
    m.bus.write32(0x600c0060, 1 << 10).unwrap();
    m.bus.write32(GPIO + 0x568, 0x500).unwrap();
    assert_eq!(
        m.bus.periph.frequencies(),
        (u64::from(p.mhz()) * 1_000_000, 80_000_000)
    );
    if p.stride != 0 {
        // TRM v1.8 table 6.11-1, route G5 to PRO_ALONEGPIO_IN5.
        m.bus.write32(GPIO + 0x154 + 4 * 226, 0x85).unwrap();
    }
    if p.monitor {
        // GPIO46 input buffer and PRO_ALONEGPIO_IN6. The test supplies
        // the digital pad history externally. No UART output is implied.
        m.bus.write32(0x600090bc, INPUT).unwrap();
        m.bus.write32(GPIO + 0x154 + 4 * 227, 0x80 | 46).unwrap();
        m.bus.gpio_set_input(46, false);
        for &(at, level) in tx {
            m.bus.schedule_gpio(at, 46, Some(level)).unwrap();
        }
    } else {
        assert!(tx.is_empty());
    }
    let image = p.program();
    let mut code = image.assemble(p.delay, p.tail, p.post);
    if p.between > 0 {
        // Each EE.GET_GPIO_IN occupies three bytes. Move complete two-byte
        // NOPs from just before the reads. The last read stays put.
        assert!(p.packed && p.delay >= 9 * p.between);
        assert_eq!(image.off - image.reads, 30);
        let mut first = image.reads - 2 * (p.tail + p.post);
        for reads in (1..10).rev() {
            let bytes = 2 * p.between;
            code[first - bytes..first + 3 * reads].rotate_left(bytes);
            first -= bytes;
        }
    }
    // Vary the starting bus phase with zero to two NOPs before
    // the program. Take their encoding from the assembled padding.
    assert!(p.launch <= 2);
    if p.launch != 0 {
        let image = p.program();
        let n = image.offset + image.pad;
        m.bus
            .load_bytes(PC, &image.blob[n..n + 2 * p.launch])
            .unwrap();
    }
    let entry = PC + 2 * p.launch as u32;
    m.bus.load_bytes(entry, &code).unwrap();
    m.cores[0].pc = PC;
    let input = if p.filter { INPUT | 0x8000 } else { INPUT };
    // Keep the instruction and bus costs identical for all bias choices.
    let (off, on) = match p.bias {
        Bias::TimedDown => (input, input | PULL),
        Bias::Floating => (input, input),
        Bias::PullUp => (input | UP, input | UP),
        Bias::LateUp(_) => (input, input | UP),
    };
    for (i, v) in [BIT, RAM, GPIO, MUX, off, on].into_iter().enumerate() {
        m.cores[0].set_ar(i as u8, v);
    }
    if p.packed {
        m.cores[0].set_ar(15, 0);
        m.bus.write32(RAM, 0).unwrap();
        m.bus.write32(RAM + 4, 0).unwrap();
    }
    m.bus.gpio_set_input(EXPANSION_G5, false);
    for &(at, level) in edges {
        m.bus.schedule_gpio(at, EXPANSION_G5, Some(level)).unwrap();
    }
    if p.dma {
        let spi = 0x60025000;
        let out = 0x6003f060;
        // IRAM at PC aliases DRAM at 0x3fc90000.
        let desc = 0x3fcf0100;
        assert!(
            desc >= RAM + 256 * 1024,
            "Keep DMA above both the IRAM alias and capture buffer"
        );
        let len = 1024;
        for (addr, v) in [
            (0x600c001c, 64),
            (0x600c0024, 0),
            (spi + 0xe8, 6),
            (spi + 0xc, 1 << 12),
            (spi + 0x10, 1 << 27),
            (spi + 0x1c, len * 8 - 1),
            (spi + 0x30, 1 << 28),
            (spi + 0x34, 1 << 12),
            (desc, 0xc0000000 | (len << 12) | len),
            (desc + 4, desc + 64),
            (desc + 8, 0),
            (out + 0x48, 1),
            (out, 4),
            (out + 4, 1 << 12),
            (out + 0x10, 2),
            (out + 0x20, (desc & 0xfffff) | (1 << 21)),
            (0x600c2000 + 71 * 4, 9),
            (spi, 1 << 24),
        ] {
            m.bus.write32(addr, v).unwrap();
        }
        m.cores[0].intenable = 1 << 9;
        m.cores[0].ps = 1;
    }
    Timeline::default().run_to(&mut m, end_tick(p)).unwrap();
    assert_eq!(m.bus.cycles, end_tick(p));
    assert!(
        (entry..entry + code.len() as u32).contains(&m.cores[0].pc),
        "LX7 left probe pc={:x} cause={} status={:?}",
        m.cores[0].pc,
        m.cores[0].exccause,
        m.bus.observations()
    );
    let bytes = m.cores[0].get_ar(1) - RAM;
    let stride = if p.packed { 4 } else { 48 };
    let fill = u32::from(p.packed);
    let n = bytes / stride - fill;
    assert!(
        n >= 4
            && bytes + if p.packed { 8 } else { 48 }
                <= match p.duration_us {
                    212 => 8192,
                    360 => 32 * 1024,
                    _ => 256 * 1024,
                },
        "Allow room for scratch and an unpublished gate"
    );
    // A0..A15 are live at a stop. Read only the prefix published via a1.
    let mut previous = Some(0);
    let codes = (0..n)
        .map(|i| {
            let addr = RAM + (i + fill) * stride;
            if p.packed {
                let word = m.bus.read32(addr).unwrap();
                let span = word >> 21;
                let gap = (word >> 10) & 2047;
                // No relative timestamps are usable after an overflow.
                let start = previous.unwrap_or(0) + gap;
                previous = if span == 0 || previous.is_none() {
                    None
                } else {
                    Some(start + span)
                };
                Record {
                    start,
                    end: previous.unwrap_or(start),
                    bits: word & 1023,
                }
            } else {
                let mut bits = 0;
                for j in 0..10 {
                    bits |= u32::from(m.bus.read32(addr + j * 4).unwrap() & BIT != 0) << j;
                }
                Record {
                    start: m.bus.read32(addr + 40).unwrap(),
                    end: m.bus.read32(addr + 44).unwrap(),
                    bits,
                }
            }
        })
        .collect();
    if p.dma {
        let bus = m.bus.observations().unwrap();
        assert_eq!(
            (bus.tx_read, bus.shifted, bus.lost),
            (1024, 1024, 0),
            "{bus:?}"
        );
        assert_ne!(m.cores[0].interrupt & (1 << 9), 0);
        m.cores[0].ps = 0;
        for _ in 0..20 {
            let next = m.bus.cycles + 1;
            Timeline::default().run_to(&mut m, next).unwrap();
            if m.cores[0].exccause == 4 {
                break;
            }
        }
        assert_eq!(m.cores[0].exccause, 4, "Check delivery on unmask");
    }
    let log = events.take();
    // A host stop can land mid-gate. SRAM publication uses a1.
    let reads = log.iter().filter(|e| e.write.is_none()).count();
    if p.stride != 0 {
        assert_eq!(reads, 0);
    } else {
        assert!(reads >= n as usize * 10);
    }
    (log, codes)
}

fn capture(
    unit: Unit,
    p: Profile,
    log: &[Access],
    wire: &[u8],
    cm: f64,
    start: f64,
    period_scale: f64,
) -> Vec<Reading> {
    falling_counts(replay(unit, p, log, wire, cm, start, period_scale))
}

fn replay(
    unit: Unit,
    p: Profile,
    log: &[Access],
    wire: &[u8],
    cm: f64,
    start: f64,
    period_scale: f64,
) -> Vec<Record> {
    let f = circuit(unit, p, wire, cm, start, period_scale);
    respond(unit, p, log, f, &[], |_| (0., 0.))
}

fn circuit(unit: Unit, p: Profile, wire: &[u8], cm: f64, start: f64, period_scale: f64) -> Circuit {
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
            wire.as_ptr(),
            wire.len() as u32,
            period_scale,
            p.scene,
            p.background,
            p.drive,
        )
    });
    assert!(!f.0.is_null());
    f
}

fn respond(
    unit: Unit,
    p: Profile,
    log: &[Access],
    f: Circuit,
    tx: &[(u64, bool)],
    mut local: impl FnMut(u64) -> (f64, f64),
) -> Vec<Record> {
    let mut high = false;
    let (mut drive, mut down, mut up, mut out) = (false, false, false, false);
    let mut edges = vec![];
    let mut at = 0;
    let mut advance = |end: u64, drive, down, up| {
        while at < end {
            at += 1;
            let (current, shift_mv) = local(at);
            let next = unsafe {
                g5_step(
                    f.0,
                    at as f64 / TICKS as f64,
                    drive,
                    down,
                    up,
                    (p.extra_current)(at) + current,
                    shift_mv,
                )
            };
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
        // Alternate hypothesis: pad actions wait for the next APB edge.
        // Keep issue, instruction prices, and CCOUNT identical.
        if p.apb {
            change = change.next_multiple_of(3);
        }
        if a.address == MUX
            && a.write.is_some_and(|v| {
                v & PULL != 0 || (matches!(p.bias, Bias::LateUp(_)) && v & UP != 0)
            })
        {
            change += (p.slip)(gate);
            if gate == 19 {
                change -= p.early_ticks;
            }
            gate += 1;
        }
        advance(change, drive, down, up);
        match (a.address, a.write) {
            (MUX, Some(v)) => {
                assert_eq!(v & !(PULL | UP | 0x8000), INPUT, "Require digital G5 input");
                down = v & PULL != 0;
                up = v & UP != 0;
            }
            (addr, Some(BIT)) if addr == GPIO + 8 => out = true,
            (addr, Some(BIT)) if addr == GPIO + 0x24 => drive = true,
            (addr, Some(BIT)) if addr == GPIO + 0x28 => drive = false,
            (addr, None) if addr == GPIO + 0x3c => (),
            _ => panic!("Unmodeled MMIO {a:?}"),
        }
        assert!(!drive || (out && !down));
    }
    advance(end_tick(p), drive, down, up);
    let (actual, codes) = observe_inputs(unit, p, &edges, tx);
    assert!(
        actual == log,
        "Signal-dependent timing needs live circuit feedback"
    );
    codes
}

fn decode(p: Profile, codes: &[Reading], reserve: i32, reject_late: bool) -> i32 {
    unsafe {
        g5_decode(
            p.mhz(),
            codes.as_ptr(),
            codes.len() as u32,
            reserve,
            reject_late,
        )
    }
}

// Offline calibration costs separate trials. Inspect only quiet SRAM words.
// Keep the highest uncensored quiet count, choosing the shortest pull on ties.
fn calibrate(unit: Unit, mut p: Profile) -> Profile {
    let (mut lo, mut hi) = (0, p.program().slots() + 1);
    let mut best = None;
    while lo < hi {
        p.delay = (lo + hi) / 2;
        let (log, _) = execute(unit, p, &[]);
        let quiet = capture(unit, p, &log, &[], 10., 0., 1.);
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
    let quiet = capture(unit, p, &log, &[], cm, 16., 1.);
    let silence = decode(p, &quiet, 0, false);
    let guarded = decode(p, &quiet, 0, true);
    if p.early_ticks == 0 {
        assert_eq!(guarded, -2, "Reject visibly late gates in darkness");
    }
    assert!(guarded < 0 && decode(p, &quiet, 1, true) == -2);
    let stalls = quiet
        .iter()
        .filter(|w| w.end - w.start != quiet[0].end - quiet[0].start)
        .count();
    assert_eq!(
        stalls,
        usize::from(p.stall_gate.is_some()),
        "Check in-band CCOUNT stamps"
    );
    assert_eq!(
        (quiet[1].start - quiet[0].start) as f64 / f64::from(p.mhz()),
        p.period()
    );
    assert!(silence < 0, "Never resolve a byte from the silent control");
    let mut stream = [0; 3];
    let mut score = [[0; 4]; 4];
    let mut alternatives = [vec![], vec![]];
    for j in 0..16 {
        let start = 16. + p.period() * j as f64 / 16.;
        for (i, set) in alternatives.iter_mut().enumerate() {
            let byte = 0x56 + i as i32;
            let codes = capture(unit, p, &log, &[byte as u8], cm, start, 1.);
            for (row, (reserve, drop_late)) in
                score
                    .iter_mut()
                    .zip([(0, false), (1, false), (0, true), (1, true)])
            {
                let result = decode(p, &codes, reserve, drop_late);
                row[match result {
                    x if x == byte => 0,
                    -1 => 1,
                    -3 | -2 => 2,
                    _ => 3,
                }] += 1;
            }
            if p.stride != 0 {
                let decoded = stream_bytes(&codes);
                let got = match decoded.as_slice() {
                    [x] => *x,
                    [] => -2,
                    _ => 256,
                };
                stream[if got == byte {
                    0
                } else if got < 0 {
                    1
                } else {
                    2
                }] += 1;
            }
            set.push(codes);
        }
    }
    // A pair is robust to independent ±1 code errors exactly when one
    // coordinate differs by at least three. The rival phase is unknown.
    if p.stride != 0 {
        println!("{name} streaming [ok, unresolved, wrong] {stream:?}");
    }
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
    if p.stride == 0 && p.io == 3 {
        assert!(
            gaps[0] > 0 && score[0][0] < 32,
            "Check the raw SRAM alias at coarse I/O timing"
        );
    }
    if p.stride == 0 && p.scene == 4 {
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

fn stream_bytes(words: &[Reading]) -> Vec<i32> {
    let mut values = vec![0; words.len()];
    let n = unsafe { g5_stream(words.as_ptr(), words.len() as u32, values.as_mut_ptr()) };
    values.truncate(n as usize);
    values
}

fn alphabet(unit: Unit, p: Profile) {
    let p = Profile {
        duration_us: 11960,
        ..p
    };
    let (log, _) = execute(unit, p, &[]);
    for (block, cm) in [(0, 2.5), (1, 2.5), (0, 10.), (1, 10.)] {
        let expected: Vec<_> = (0..136)
            .map(|i| {
                if i < 128 {
                    ((i + 128 * block) * 37) & 255
                } else if i % 2 == 1 {
                    255
                } else {
                    0
                }
            })
            .collect();
        let wire: Vec<u8> = expected.iter().map(|&v| v as u8).collect();
        let codes = capture(unit, p, &log, &wire, cm, 16.313, 1.);
        let got = stream_bytes(&codes);
        let refusals = got.iter().filter(|&&v| v < 0).count();
        println!(
            "alphabet block {block}, {cm} cm: {} records, {} decisions, {refusals} refusals, exact {}",
            codes.len(),
            got.len(),
            got == expected
        );
        assert_eq!(
            got, expected,
            "Recheck acquisition, calibration and 8N1 timing on full bursts"
        );
        assert!(codes.windows(2).all(|w| w[1].start - w[0].start == 600));
    }
}

// Maximum observed code per CCOUNT residue estimates the unlit
// crossing. Clip every group to the usable depth of the shallowest one.
fn relative(samples: &[Reading]) -> Vec<i32> {
    let mut quiet = [0; 3];
    for w in samples {
        let i = (w.start % 3) as usize;
        quiet[i] = quiet[i].max(w.code);
    }
    let depth = samples
        .iter()
        .map(|w| quiet[(w.start % 3) as usize])
        .min()
        .unwrap();
    samples
        .iter()
        .map(|w| depth.saturating_sub(quiet[(w.start % 3) as usize] - w.code) as i32)
        .collect()
}

fn outcome(words: &[i32], stride: u32, truth: u32, modes: u32) -> usize {
    let v = unsafe {
        phase_read(
            words.as_ptr(),
            words.len() as u32,
            stride,
            3,
            0,
            18_000,
            modes,
        )
    };
    if !v.feasible {
        2
    } else if (truth & !v.blank) != 0 || (!truth & !v.flash & 0xffffff) != 0 {
        3
    } else {
        usize::from(v.flash & v.blank != 0)
    }
}

// Give the host a three-character window after the first character.
// Neither the channel, the data nor the exact start is a decoder input.
fn phase_probe(unit: Unit, base: Profile) {
    for &Image {
        key: (stride, packed, pre, _),
        ..
    } in PROGRAMS
    {
        if stride == 0 || packed || pre != 0 {
            continue;
        }
        for apb in [false, true] {
            // Leave two additional reads for the possible APB wait.
            let p = Profile {
                stride,
                io: 9,
                duration_us: 360,
                delay: 38,
                apb,
                ..base
            };
            let (log, _) = execute(unit, p, &[]);
            let dark = capture(unit, p, &log, &[], 5., 0., 1.);
            let dark = &dark[10..];
            let pattern: Vec<_> = dark[..3].iter().map(|w| w.code).collect();
            assert!(
                dark.iter()
                    .enumerate()
                    .all(|(i, w)| w.code == pattern[i % 3]),
                "Check the reset transient and bus clock before pooling exposures"
            );
            assert!(
                relative(dark).windows(2).all(|w| w[0] == w[1]),
                "Equalize quiet per clock phase before interpreting drops as flashes"
            );
            if !apb || stride % 3 == 0 {
                assert!(
                    pattern.iter().all(|&x| x == pattern[0]),
                    "Fixed pad timing should give one quiet code"
                );
            }
            let modes = if stride % 3 == 0 { 1 } else { 3 };
            let span = unsafe { quiet_span(stride, modes) } as usize;
            assert!(
                span > 0,
                "Derive a quiet span for the selected gate interval"
            );
            let mut mismatch = 0;
            let mut checked = 0;
            let mut separate = [0; 4];
            let mut direct = [0; 4];
            let mut corrected = [0; 4];
            for power in [4.5, 9., 18., 144.] {
                for scale in [1., 0.9913, 1.0087] {
                    let data = [0u8, 0x91, 0xf7, 0x4a];
                    let raw = capture(unit, p, &log, &data, (3600f64 / power).sqrt(), 2.11, scale);
                    assert!(
                        raw.windows(2).all(|w| w[1].start - w[0].start == stride
                            && w[0].end - w[0].start == w[1].end - w[1].start),
                        "Use a regular published window for the phase experiment"
                    );
                    // A blind sliding estimate. Only the observer has the
                    // counterfactual unlit run. No frame boundaries here.
                    for (index, window) in raw[10..].windows(span).enumerate() {
                        for mode in 0..modes as usize {
                            let peak = window[mode..]
                                .iter()
                                .step_by(modes as usize)
                                .map(|r| r.code)
                                .max()
                                .unwrap();
                            mismatch += usize::from(peak != dark[index + mode].code);
                            checked += 1;
                        }
                    }
                    let start = raw.partition_point(|v| v.start < 83 * 240);
                    let samples = &raw[start..start + 62500usize.div_ceil(stride as usize)];
                    let truth = u32::from_le_bytes([data[1], data[2], data[3], 0]);
                    let words: Vec<_> = samples.iter().map(|v| v.code as i32).collect();
                    direct[outcome(&words, stride, truth, 1)] += 1;
                    separate[outcome(&words, stride, truth, modes)] += 1;
                    let normalized = relative(samples);
                    if stride % 3 == 0 {
                        assert_eq!(
                            words, normalized,
                            "A single bus phase must leave counts unchanged"
                        );
                    }
                    corrected[outcome(&normalized, stride, truth, 1)] += 1;
                }
            }
            println!("phase {stride} APB={apb} dark {pattern:?} [unique, ambiguous, no fit, excluded truth] {direct:?} normalized {corrected:?} separate {separate:?} quiet span {span} mismatches {mismatch}/{checked}");
        }
    }
}

// One long burst through the finite-recharge circuit. Let the first
// byte pass before asking about triples. The 62500-cycle displacement
// advances the alignment by 1/6 of a gate on every triple.
fn split_probe(unit: Unit, base: Profile) {
    let mut wire = vec![0];
    for _ in 0..45 {
        wire.extend([0x91, 0xf7, 0x4a]);
    }
    for pre in [0, 27] {
        let p = calibrate(
            unit,
            Profile {
                stride: 600,
                io: 9,
                packed: true,
                pre,
                ..base
            },
        );
        let p = Profile {
            duration_us: 11960,
            ..p
        };
        let (log, _) = execute(unit, p, &[]);
        for power in [2.25, 4.5] {
            let codes = capture(unit, p, &log, &wire, (3600f64 / power).sqrt(), 2.11, 1.);
            assert!(codes.windows(2).all(|w| w[1].start - w[0].start == 600));
            let mut counts = [0; 4];
            let mut phases = [0; 4];
            let mut drops = [0; 3];
            let quiet = codes.iter().map(|r| r.code).max().unwrap();
            for w in &codes {
                for (i, total) in drops.iter_mut().enumerate() {
                    *total += usize::from(quiet - w.code > i as u32);
                }
            }
            for i in 0..45 {
                // Use only complete records inside the granted interval.
                // Rounding up a gate can include the following start.
                let begin = 85 * 240 + i * 62500;
                let first = codes.partition_point(|w| w.start < begin);
                let limit = codes.partition_point(|w| w.end < begin + 62500);
                let samples: Vec<_> = codes[first..limit].iter().map(|w| w.code as i32).collect();
                let result = outcome(&samples, 600, 0x4af791, 1);
                counts[result] += 1;
                if i < 6 {
                    phases[result] += 1;
                }
            }
            println!("packed: pre {pre}, delay {}, power {power}, {} records, {} bytes with scratch, first six {phases:?}, total {counts:?}, quiet {quiet}, drops {drops:?}",p.delay,codes.len(),codes.len()*4+12);
        }
    }
}

fn storage(unit: Unit, base: Profile) {
    let p = Profile {
        stride: 600,
        io: 9,
        duration_us: 2600,
        delay: 38,
        ..base
    };
    let (_, blank) = observe(unit, p, &[]);
    let mut edges = vec![];
    for (i, w) in blank.iter().take(1024).enumerate() {
        for j in 0..10 {
            edges.push((u64::from(w.start) + 553 + j, i & (1 << j) != 0));
        }
    }
    for pre in [0, 27] {
        let p = Profile {
            pre,
            delay: 38 - pre as usize,
            ..p
        };
        let (raw_log, raw) = observe(unit, p, &edges);
        let (packed_log, packed) = observe(unit, Profile { packed: true, ..p }, &edges);
        assert!(raw_log == packed_log, "Packing moved a GPIO action");
        assert!(packed.len() >= 1024 && raw.len() >= packed.len());
        for (i, (a, b)) in raw.iter().zip(&packed).enumerate() {
            assert_eq!(a, b, "Keep all ten bits and both timestamps at gate {i}");
            if i < 1024 {
                assert_eq!(a.bits, i as u32, "Check the absolute sample instant");
            }
        }
        println!(
            "pre {pre}: {} raw and packed gates identical, all 1024 GPIO patterns",
            packed.len()
        );
    }
    let (_, over) = observe(
        unit,
        Profile {
            packed: true,
            duration_us: 212,
            stall_gate: Some((7, 2048)),
            ..p
        },
        &[],
    );
    assert!(
        over[..7].iter().all(|r| r.start < r.end) && over[7..].iter().all(|r| r.start == r.end),
        "Stop interpreting timestamps after a long stall"
    );
}

// At 600 cycles, every three successive gates include a quiet crossing
// under the support/spacing bounds. A censored result cannot be that
// crossing. Return all quiet residues consistent with every triple.
fn quiet_candidates(codes: &[Reading]) -> u32 {
    codes.windows(3).fold(7, |mask, w| {
        mask & w
            .iter()
            .filter(|r| (1..=9).contains(&r.code))
            .fold(0, |seen, r| seen | (1 << (r.code % 3)))
    })
}

// An 8N1 data flash and a one-bus-tick delay erase each other in the
// sampled record. Check both interventions separately as well as together.
fn timing_alias(unit: Unit, p: Profile) {
    let (log, _) = execute(unit, p, &[]);
    let late = Profile {
        slip: |i| if i == 4 { 3 } else { 0 },
        ..p
    };
    let read = |profile, byte| capture(unit, profile, &log, &[byte], 20., 1.8, 1.);
    let blank = read(p, 0xff);
    let flash = read(p, 0xfe);
    let shifted = read(late, 0xff);
    let both = read(late, 0xfe);
    let crossings = [&blank, &flash, &shifted, &both].map(|r| r[4].code);
    assert_eq!(
        crossings,
        [3, 0, 6, 3],
        "Isolate the first data bit in gate four"
    );
    // execute checked that the ten bits are determined by their count.
    assert_eq!(
        blank, both,
        "Compare all G5 bits and both timestamps before claiming an alias"
    );
    println!(
        "timing alias: {crossings:?}, {} matching records",
        blank.len()
    );
}

fn residue_probe(unit: Unit, base: Profile) {
    let mut p = calibrate(
        unit,
        Profile {
            stride: 600,
            io: 9,
            packed: true,
            ..base
        },
    );
    // Move from quiet 9 to 3 so that two late bus ticks still fit.
    p.delay += 6;
    timing_alias(unit, p);
    p.duration_us = 4720;
    let (log, _) = execute(unit, p, &[]);
    let release = log.iter().find(|a| a.address == GPIO + 0x28).unwrap().tick + 3;
    let pull = log
        .iter()
        .find(|a| a.address == MUX && a.write == Some(INPUT | PULL))
        .unwrap()
        .tick;
    let exposure = pull + 10 + p.delay as u64 + 9 - release;
    let support = exposure + 624;
    assert!(
        support < 2 * 600 && (support + 600) * 6 < 12275,
        "Recompute the three-gate quiet bound for this instruction layout"
    );

    // Negative controls. No triple can decide between the residues
    // introduced by these sub-bus offsets, even in darkness.
    let dark = |p| capture(unit, p, &log, &[], 5., 1., 1.);
    let mut control = p;
    control.slip = |i| (i % 3) as u64;
    assert_eq!(quiet_candidates(&dark(control)), 0b111);
    control.slip = |i| (i % 3 == 2) as u64;
    assert_eq!(quiet_candidates(&dark(control)), 0b011);

    p.slip = |i| (i % 3 * 3) as u64;
    let quiet = dark(p);
    assert!(
        quiet
            .iter()
            .enumerate()
            .all(|(i, w)| w.code == 3 + (p.slip)(i) as u32),
        "Recheck quiet crossings before relying on whole bus ticks"
    );

    // 18 start alignments, repeated at each position in the slip sequence.
    for (byte, power) in [2.25, 4.5, 9., 12., 18., 36.]
        .into_iter()
        .map(|x| (255, x))
        .chain([(0, 2.25), (0, 9.)])
    {
        let codes = capture(unit, p, &log, &[byte; 54], (3600f64 / power).sqrt(), 1., 1.);
        assert!(codes.windows(2).all(|w| w[1].start - w[0].start == 600));
        let mask = quiet_candidates(&codes);
        assert_eq!(
            mask.count_ones(),
            1,
            "Check finite recharge, quiet timing and optical support"
        );
        let residue = mask.trailing_zeros();
        let learned = (3..=codes.len())
            .find(|&n| quiet_candidates(&codes[..n]) == mask)
            .unwrap();
        if byte == 0 && power == 2.25 {
            let majority = codes.windows(5).find(|w| {
                (0..3).any(|k| k != residue && w.iter()
                    .filter(|r| (1..=9).contains(&r.code) && r.code % 3 == k)
                    .count() >= 3)
            }).expect("Keep a dense burst that distinguishes triple intersection from majority voting");
            let counts: Vec<_> = majority.iter().map(|r| r.code).collect();
            assert_ne!(quiet_candidates(majority) & mask, 0, "Intersect possible quiet remainders across triples, even when flashes outvote quiet");
            println!("five-gate counterexample {counts:?}, quiet remainder {residue}");
        }
        let mut visible = [false; 540];
        let mut known = [false; 540];
        assert_eq!(codes.len(), quiet.len());
        for (r, reference) in codes.iter().zip(&quiet) {
            assert_eq!((r.start, r.end), (reference.start, reference.end));
            assert_eq!(residue, reference.code % 3);
            let changed = r.code == 0 || r.code == 10 || r.code % 3 != residue;
            assert!(r.code <= reference.code && (!changed || r.code < reference.code));
            // Truth only for scoring. Assign affected gates to the
            // nearest bit start, including the first partial gate.
            if r.code < reference.code {
                let slot = ((i64::from(r.start) - 240) * 3 + 3125) / 6250;
                assert!(slot % 10 == 0 || (byte == 0 && slot % 10 < 9));
                known[slot as usize] = true;
                visible[slot as usize] |= changed;
            }
        }
        let any = known.into_iter().filter(|&x| x).count();
        let seen = visible.into_iter().filter(|&x| x).count();
        assert_eq!(
            any,
            if byte == 0 { 486 } else { 54 },
            "Check the fixed-timing comparison before attributing a loss to timing ambiguity"
        );
        println!("residue {byte:02x} power {power} learned in {learned} gates, flashes distinguished {seen}/{any}");
    }
}

fn joint_score(
    codes: &[Reading],
    cadence: u32,
    wire: &[u8],
    start: f64,
    period: f64,
) -> [usize; 4] {
    let mut answers = vec![0; codes.len()];
    unsafe {
        g5_joint(
            codes.as_ptr(),
            codes.len() as u32,
            cadence,
            answers.as_mut_ptr(),
        )
    };
    let mut score = [0; 4];
    let mut previous = 0;
    for (r, a) in codes.iter().zip(answers) {
        if a == -1 {
            continue;
        }
        let pos = (r.start as f64 / 240. - start) / (period * 1e7 / 115200.);
        let i = pos.round() as usize;
        let outcome = if a < 0 {
            1
        } else if i <= previous
            || i > wire.len()
            || (pos - i as f64).abs() * period * 1e7 / 115200. > 20.
        {
            3
        } else {
            previous = i;
            if a == i32::from(wire[i - 1]) {
                0
            } else {
                2
            }
        };
        score[outcome] += 1;
    }
    score
}

fn joint_probe(unit: Unit, base: Profile) {
    let profile = Profile {
        stride: 201,
        io: 9,
        packed: true,
        ..base
    };
    let wire: Vec<_> = (0..136).map(|i| (i * 97) as u8).collect();
    for (power, period, scene) in [
        (4.5, 1., 0),
        (9., 1., 0),
        (36., 1., 0),
        (144., 1., 0),
        (36., 0.983, 1),
        (36., 1.017, 1),
        (36., 1., 4),
    ] {
        let calibrated = calibrate(unit, Profile { scene, ..profile });
        let p = Profile {
            duration_us: 12200,
            ..calibrated
        };
        let (log, _) = execute(unit, p, &[]);
        let codes = capture(
            unit,
            p,
            &log,
            &wire,
            (3600f64 / power).sqrt(),
            116.813,
            period,
        );
        let score = joint_score(&codes, p.stride, &wire, 116.813, period);
        assert_eq!(
            score,
            [wire.len(), 0, 0, 0],
            "Check calibration and leave room for the slowest burst before scoring"
        );
        println!("joint 201 delay {} power {power} scale {period} scene {scene} [correct, refused, wrong, unmatched] {score:?}",p.delay);
    }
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
        bias: Bias::TimedDown,
        extra_current: |_| 0.,
        between: 0,
        duration_us: 212,
        dma: false,
        stride: 0,
        packed: false,
        monitor: false,
        pre: 0,
        early_ticks: 0,
        slip: |_| 0,
        io: 1,
        stall_gate: None,
        filter: false,
        apb: false,
        delay: 9,
        tail: 0,
        post: 0,
        launch: 0,
        background: 0.,
        drive: 0., // use the output strength selected by the IO_MUX write
        scene: 0,
    };
    if std::env::args().any(|s| s == "--conversation") {
        conversation::run(base);
        return;
    }
    if std::env::args().any(|s| s == "--turn") {
        turn::run(base);
        return;
    }
    if std::env::args().any(|s| s == "--ambient") {
        ambient::run(base);
        return;
    }
    let expanded = std::env::args().any(|s| s == "--placement");
    placement::run(base, expanded);
    if expanded {
        return;
    }
    joint_probe(unit, base);
    residue_probe(unit, base);
    storage(unit, base);
    split_probe(unit, base);
    phase_probe(unit, base);
    let concurrent = Profile {
        dma: true,
        stride: 600,
        io: 9,
        delay: 36,
        ..base
    };
    let (_, active) = execute(unit, concurrent, &[]);
    let mut intervals: Vec<_> = active.windows(2).map(|w| w[1].start - w[0].start).collect();
    intervals.sort_unstable();
    let spans = active.iter().map(|w| w.end - w.start);
    println!(
        "Concurrent SPI3 DMA: {} gates, cadence {}..{}, measured span {}..{} cycles",
        active.len(),
        intervals[0],
        intervals.last().unwrap(),
        spans.clone().min().unwrap(),
        spans.max().unwrap()
    );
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
                stall_gate: Some((19, 1)),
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
    for io in [6, 9, 12] {
        let fast = calibrate(
            unit,
            Profile {
                stride: 600,
                io,
                ..base
            },
        );
        compare(&format!("fast-{io}"), unit, fast, 10.);
        if io == 9 {
            alphabet(unit, fast);
            compare("fast-dim", unit, fast, 200f64.sqrt());
        }
    }
    let joint = Profile { scene: 4, ..base };
    compare("joint", loaded, joint, 10.);
    compare("retimed", loaded, calibrate(loaded, joint), 10.);
}
