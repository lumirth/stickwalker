//! Run an unmodified game against light. The board exposes G5 pull and drive
//! changes to the attached circuit and sees only its digital level in return.
//! The emitting edge source is the S3's RMT FIFO with the board gate applied.
use super::{Device, FRONT, MS};
#[cfg(all(test, feature = "g5"))]
#[path = "../../infrared/lx7/schedule.rs"]
mod schedule;
mod socket;
use emu_core::Bus;
use esp32s3::{
    board::k150,
    bus::{SocBus, RMT_SIG_OUT0},
    Stop, S3,
};
use esp_soc::{pins::ChipPins, Ctx, Observer, Soc, SocBus as _, Wants};
pub use socket::{socket, Contact, Socket};
use std::{
    cell::RefCell,
    ffi::c_void,
    ops::Range,
    rc::Rc,
    sync::{
        atomic::{AtomicU64, Ordering},
        mpsc, Arc,
    },
};

// Field order and units match bench/port.h. Unit owns the pin and
// supply, this setup owns only the external component and the scene.
#[repr(C)]
struct Setup {
    pf: f64,
    pull: f64,
    falling: f64,
    rising: f64,
    supply: f64,
    leakage: f64,
    scene: Scene,
    bare: bool,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Coupling {
    pub first_us: f64,
    pub period_us: f64,
    pub width_us: f64,
    pub edge_fc: f64,
    pub level_mv: f64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
pub struct Turn {
    pub start_us: f64,
    pub degrees: f64,
}

#[repr(C)]
#[derive(Clone, Copy)]
pub struct Scene {
    pub cm: f64,     // distance from the tip of the fitted diode
    pub loss: f64,   // additional path transmission in both directions
    pub yaw: f64,    // degrees
    pub dc: f64,     // µW/cm² of in-band light
    pub ripple: f64, // lamp amplitude in µA at G5
    pub hz: f64,
    pub noise: f64,       // ±mV per recharge
    pub sensitivity: f64, // µA per µW/cm²
    pub stagger: f64,     // µs from powering the local radio until the peer starts
    pub wiring_pf: f64,   // beyond the pad and junction
    pub drive: f64,       // original emitter output relative to the low-power reference
    pub drift: f64,       // fractional offset of the peer's serial clock, opposite on the Stick
    pub coupling: Coupling,
    pub turn: Turn,
    pub cover: u8,
    pub width: i8, // -1, 0, +1 for short, typical and long pulses
    pub older: bool,
    pub filtered: bool,
}

impl Default for Scene {
    fn default() -> Self {
        Self {
            cm: 5.,
            loss: 1.,
            yaw: 0.,
            dc: 6.,
            ripple: 0.,
            hz: 120.,
            noise: 1.,
            sensitivity: 0.055,
            stagger: 0.,
            wiring_pf: 1.5,
            drive: 1.,
            drift: 0.,
            coupling: Coupling::default(),
            turn: Turn::default(),
            cover: 0,
            width: 0,
            older: false,
            filtered: false,
        }
    }
}

impl Scene {
    fn setup(self, unit: k150::Unit) -> Setup {
        Setup {
            pf: unit.pad_pf,
            pull: f64::from(unit.pull_ohm) / 1000.,
            falling: unit.falling,
            rising: unit.rising,
            supply: f64::from(unit.l2_mv) / 1000.,
            leakage: f64::from(unit.leakage_na) / 1000.,
            scene: self,
            bare: false,
        }
    }
}

unsafe extern "C" {
    fn port_k150(setup: &Setup, mode: u32) -> *mut c_void;
    fn port_verify_partner(port: *mut c_void, before: *const u8) -> *const std::ffi::c_char;
    fn port_verify(
        port: *mut c_void,
        before: *const u8,
        after: *const u8,
    ) -> *const std::ffi::c_char;
    fn port_verify_transfer(
        port: *const c_void,
        image: *const u8,
        tx: *const u8,
        sent: u32,
        rx: *const u8,
        received: u32,
    ) -> *const std::ffi::c_char;
    fn port_free(port: *mut c_void);
    fn port_twin(setup: &Setup, right: bool) -> *mut c_void;
    fn port_emission(port: *const c_void, n: &mut u32) -> *const Span;
    fn port_illuminate(port: *mut c_void, light: *const Span, n: u32);
    fn meeting_outcome(
        before: *const u8,
        after: *const u8,
        visitor: *const u8,
    ) -> *const std::ffi::c_char;
    fn port_step(port: *mut c_void, ticks: u64, load: u32) -> bool;
    fn port_send(port: *mut c_void, ticks: u64, words: *const u32, count: u32);
    fn port_result(port: *mut c_void) -> u32;
    fn port_sent(port: *mut c_void) -> u32;
    fn port_received(port: *mut c_void) -> u32;
}

struct World(*mut c_void);

#[derive(Default)]
pub struct Traffic {
    sent: Vec<usize>,
    received: Vec<usize>,
    tx: Vec<u8>,
    rx: Vec<u8>,
    invalid: usize,
    probes: usize,
}

impl Traffic {
    // Only read the player's USB export, after the exchange has ended.
    pub fn from_report(record: crate::swir::Record<'_>) -> Self {
        use crate::swir::{u32le, Kind};
        let mut bytes = Self::default();
        let mut end = 0;
        for e in record.events {
            let start = u32le(e.meta);
            assert!(start >= end, "Overlapping events in a half-duplex link");
            end = start + u32le(&e.meta[4..]);
            match e.kind {
                Kind::Sent => {
                    bytes.probes += usize::from(e.wire.len() == 1);
                    bytes.sent.push(bytes.tx.len());
                    bytes.tx.extend(e.wire);
                }
                Kind::Received => {
                    bytes.received.push(bytes.rx.len());
                    bytes.rx.extend(e.wire);
                }
                Kind::Idle => (),
                Kind::Invalid | Kind::Failed => bytes.invalid += 1,
            }
        }
        assert!(end <= u32le(&record.header[20..]));
        bytes
    }

    pub fn verify_close(&self) {
        assert_eq!(self.invalid, 0);
        let at = self.rx.len() - 8;
        assert_eq!(
            &self.rx[at..at + 2],
            &[0xf4 ^ 0xaa, 1 ^ 0xaa],
            "Block only the Game Card's commit. Deliver the following close."
        );
    }

    pub fn verify_silence(&self, probes: u32) {
        assert_eq!(self.tx, vec![0x56; probes as usize]);
        assert!(
            self.rx.is_empty() && self.invalid == 0,
            "Keep listening through electrical activity without publishing a burst"
        );
    }

    pub fn verify_approach(&self, peer: &Self) {
        // An FC can be heard while the narrower return path still
        // misses. Allow unanswered FC/FA before the successful handshake.
        // Each walker then sends 26 trains through the last PEER_START.
        const VISIT: usize = 26;
        assert!(self.probes > 1 && self.sent.len() > VISIT && peer.received.len() >= VISIT);
        let at = self.sent.len() - VISIT;
        for i in 0..at {
            let early = &self.tx[self.sent[i]..self.sent[i + 1]];
            assert!(
                early == [0x56] || early.len() == 8 && early[..2] == [0x50, 0xa8],
                "Only discovery can be lost while the players turn"
            );
        }
        let sent = &self.tx[self.sent[at]..];
        let heard = &peer.rx[peer.received[peer.received.len() - VISIT]..];
        assert_eq!(peer.invalid, 0);
        assert!(
            sent == heard,
            "Check the final handshake and every subsequent wire byte"
        );
    }

    pub fn verify_peer(&self, peer: &Self, lost: usize, probes: usize) {
        assert_eq!(self.probes, probes, "Use the first audible probe");
        assert!(lost <= probes, "Only opening probes may be lost");
        assert_eq!(self.invalid, 0);
        assert_eq!(&self.tx[..probes], vec![0x56; probes], "Open with FC");
        let sent = &self.tx[lost..];
        assert_eq!(sent.len(), peer.rx.len(), "Account for each delivered byte");
        assert!(sent == peer.rx, "The other Stick read different bytes");
        assert!(
            self.sent[lost..]
                .iter()
                .map(|start| start - lost)
                .eq(peer.received.iter().copied()),
            "Keep each delivered train intact"
        );
    }
}

// A second clock for the deployed sampler. Count one steady trip
// around measure.S. A single float saves three register accesses,
// two loop setups and ten issue slots. Both schedules take seven
// spacings for eight reads and one to three NOPs for alignment.
// Compare with what the actual guest reported, after the exchange.
fn bank_cycles(profile: esp32s3::service::Profile, query: &[u8; 30]) -> u32 {
    use crate::swir::u16le;
    let delay: u32 = [4, 6, 8]
        .map(|j| u32::from(u16le(&query[j..])))
        .iter()
        .sum();
    let floating = u16le(&query[4..]) == 0;
    let (bus, loops, fixed) = if floating {
        assert_eq!(&query[..4], &[0, 0, 0, 1]);
        assert_eq!(u16le(&query[6..]), 0);
        (3, 2, 73)
    } else {
        (6, 4, 83)
    };
    let service = bus * profile.memory.mmio.cycles(4) as u32 + loops * 5 + profile.taken_branch;
    let slots = fixed + 7 * u32::from(query[3]) + delay;
    (1..=3)
        .map(|pad| service + (slots + pad) * profile.issue)
        .find(|period| period % 3 == 0)
        .expect("Run the service comparison at one or two cycles per issue")
}

pub fn check_cadence(record: &crate::swir::Record<'_>, profile: esp32s3::service::Profile) {
    use crate::swir::u16le;
    for (i, query) in record.queries.iter().enumerate() {
        let period = bank_cycles(profile, query) & 4095;
        // Use the same eight interior intervals as the calibration.
        for j in (14..30).step_by(2) {
            let dt = u16le(&query[j..]).wrapping_sub(u16le(&query[j - 2..])) & 4095;
            assert_eq!(
                u32::from(dt),
                period,
                "Query {i}, bank {}. Check SRAM dependencies, instruction counts and APB \
                 alignment in measure.S and qualify/sampler.c",
                (j - 10) / 2
            );
        }
    }
}

#[test]
fn allow_a_nonzero_alignment_loop() {
    let mut query = [0u8; 30];
    query[3] = 2;
    query[4] = 1;
    query[6] = 1;
    query[8] = 10;
    // Before the loop the periods are 186 and 295. The first case
    // needs three alignment instructions, the second just one.
    assert_eq!(bank_cycles(super::service_profile(1, 9), &query), 189);
    assert_eq!(bank_cycles(super::service_profile(2, 9), &query), 297);

    let mut float = [0u8; 30];
    float[3] = 1;
    float[8] = 40;
    assert_eq!(bank_cycles(super::service_profile(2, 9), &float), 282);
}

pub struct Outcome {
    world: Rc<World>,
    // Bus operations complete when the controller publishes them.
    // Sample the frontier at the actual start of the last RMT burst.
    pub writes_before_last_tx: Option<usize>,
}
impl Outcome {
    pub fn verify_traffic(&self, before: &[u8], bytes: Traffic) {
        assert_eq!(before.len(), crate::wire::SAVE_SIZE);
        assert_eq!(bytes.probes, 1, "Connect on the first probe");
        assert_eq!(bytes.invalid, 0, "Receive every burst cleanly");
        Self::check(unsafe {
            port_verify_transfer(
                self.world.0,
                before.as_ptr(),
                bytes.tx.as_ptr(),
                bytes.tx.len().try_into().unwrap(),
                bytes.rx.as_ptr(),
                bytes.rx.len().try_into().unwrap(),
            )
        });
    }
    pub fn verify_partner(&self, before: &[u8]) {
        crate::save::verify(before);
        Self::check(unsafe { port_verify_partner(self.world.0, before.as_ptr()) });
    }
    pub fn verify(&self, before: &[u8], after: &[u8]) {
        for image in [before, after] {
            crate::save::verify(image);
        }
        Self::check(unsafe { port_verify(self.world.0, before.as_ptr(), after.as_ptr()) });
    }
    fn check(message: *const std::ffi::c_char) {
        if !message.is_null() {
            let reason = unsafe { std::ffi::CStr::from_ptr(message) };
            panic!("Exchange mismatch: {reason:?}");
        }
    }
}
impl Drop for World {
    fn drop(&mut self) {
        unsafe { port_free(self.0) }
    }
}

#[derive(Default)]
struct Score {
    packets: u32,
    writes_before_last_tx: Option<usize>,
    emissions: Vec<Range<u64>>,
    gates: u64,
    releases: [u32; 3],
    last_release: Option<(u64, u32)>,
    next_burst: u64,
    end_of_stop: Option<u64>,
    longest_switch: u64,
    previous_launch: u64,
    longest_round: u64,
    round_ending_at: u32,
    reads: u64,
    highs: u64,
    banks: u64,
    last_start: Option<u64>,
    min: u64,
    max: u64,
}

impl Score {
    fn report_timing(&self) {
        eprintln!(
            "Stop bit to first G5 release took up to {} µs",
            self.longest_switch.div_ceil(240)
        );
        if self.packets > 1 {
            eprintln!(
                "Longest round from one TX start through the next stop took {} µs, ending at TX {}",
                self.longest_round.div_ceil(240),
                self.round_ending_at
            );
        }
    }
}

// The two machines share only incident light and a common time origin.
// A horizon t promises that all light starting before t is in the queue.
// The interval [t, t+dt) may still depend on a simultaneous launch at t.
#[repr(C)]
#[derive(Clone, Copy)]
struct Span {
    start: f64,
    end: f64,
    from: f64,
    to: f64,
}

pub struct OpticalPeer {
    mine: Arc<AtomicU64>,
    theirs: Arc<AtomicU64>,
    sent: u64,
    known: u64,
    outgoing: mpsc::Sender<Vec<Span>>,
    incoming: mpsc::Receiver<Vec<Span>>,
}

pub fn peers() -> [OpticalPeer; 2] {
    let a = Arc::new(AtomicU64::new(0));
    let b = Arc::new(AtomicU64::new(0));
    let (tx1, rx1) = mpsc::channel();
    let (tx2, rx2) = mpsc::channel();
    [
        OpticalPeer {
            mine: a.clone(),
            theirs: b.clone(),
            sent: 0,
            known: 0,
            outgoing: tx1,
            incoming: rx2,
        },
        OpticalPeer {
            mine: b,
            theirs: a,
            sent: 0,
            known: 0,
            outgoing: tx2,
            incoming: rx1,
        },
    ]
}

impl OpticalPeer {
    fn publish(&mut self, tick: u64) {
        if tick > self.sent {
            self.sent = tick;
            self.mine.store(tick, Ordering::Release);
        }
    }

    fn synchronize(&mut self, world: &World, tick: u64) {
        if tick <= self.known {
            return;
        }
        self.publish(tick);
        let mut spins = 0;
        loop {
            self.known = self.theirs.load(Ordering::Acquire);
            if self.known >= tick {
                break;
            }
            spins += 1;
            if spins % 512 == 0 {
                std::thread::yield_now();
            } else {
                std::hint::spin_loop();
            }
        }
        while let Ok(light) = self.incoming.try_recv() {
            unsafe { port_illuminate(world.0, light.as_ptr(), light.len() as u32) }
        }
    }

    fn radiate(&self, world: &World) {
        let mut n = 0;
        // The source owns the train until the next RMT activation.
        let light = unsafe {
            let start = port_emission(world.0, &mut n);
            std::slice::from_raw_parts(start, n as usize).to_vec()
        };
        let _ = self.outgoing.send(light);
    }
}
impl Drop for OpticalPeer {
    fn drop(&mut self) {
        self.publish(u64::MAX);
    }
}

// Optional observer. The application supplies no timestamps or markers.
// At a windowed CALL8 entry the return PC is still in the caller's a8.
// Handle the long CALLX8 form the same way, including time in callees,
// stalled flash commands, ISRs and scheduling within the measured call.
#[derive(Default)]
struct Timer {
    name: String,
    entry: u32,
    back: Option<(u32, u32)>,
    start: u64,
    total: u64,
    peak: u64,
    calls: u64,
    window: u32,
    banks: u64,
    active: u64,
    costliest: u64,
}

impl Timer {
    fn selected() -> Vec<Self> {
        std::env::var("STICK_SIM_TIME")
            .unwrap_or_default()
            .split(',')
            .filter(|s| !s.is_empty())
            .map(|pair| {
                let (name, address) = pair.split_once('=').unwrap();
                Self {
                    name: name.into(),
                    entry: address.parse().unwrap(),
                    ..Default::default()
                }
            })
            .collect()
    }
    fn visit(&mut self, pc: u32, cpu: &<S3 as Soc>::Core, tick: u64) {
        if self
            .back
            .is_some_and(|(addr, sp)| addr == pc && sp == cpu.get_ar(1))
        {
            let elapsed = tick - self.start;
            self.calls += 1;
            if self.window != 0 {
                let banks = u64::from(self.window);
                self.banks += banks;
                self.active += elapsed;
                self.costliest = self.costliest.max(elapsed.div_ceil(banks));
            }
            self.total += elapsed;
            self.peak = self.peak.max(elapsed);
            self.back = None;
        }
        if pc == self.entry {
            let link = cpu.get_ar(8);
            assert_eq!(link >> 30, 2, "Choose a CALL8 or CALLX8 callee");
            let caller = ((link & 0x3fff_ffff) | (pc & 0xc000_0000), cpu.get_ar(1));
            // on_insn sees the PC before interrupt delivery. Returning to
            // the same ENTRY with the same caller resumes its original bill.
            if let Some(active) = self.back {
                assert_eq!(active, caller, "Time only nonrecursive functions");
                return;
            }
            self.back = Some(caller);
            self.start = tick;
            if self.name == "ir_decode" {
                // Arguments three and four in the caller window are the
                // trigger and end indices. Include the same pre-roll as
                // the fast model. Exclude empty listens and overruns.
                let (first, end) = (cpu.get_ar(12), cpu.get_ar(13));
                self.window = if first < end && end - first < 16384 - 512 {
                    end - first + first.min(512)
                } else {
                    0
                };
            }
        }
    }

    fn report(&self) {
        if self.banks != 0 {
            eprintln!(
                "{} retained banks, {} ticks/bank, {} peak mean for one reply",
                self.banks,
                self.active.div_ceil(self.banks),
                self.costliest
            );
        }
        eprintln!(
            "{} · {} completed calls, {} µs total, {} µs peak{}",
            self.name,
            self.calls,
            self.total / 240,
            self.peak / 240,
            if self.back.is_some() {
                ", last call still active"
            } else {
                ""
            }
        );
    }
}

#[test]
fn interrupt_before_entry_counts_once_and_costs_time() {
    let mut cpu = <S3 as Soc>::Core::default();
    cpu.set_ar(8, 0x8200_0300);
    cpu.set_ar(1, 0x3fca_1000);
    let mut timer = Timer {
        entry: 0x4200_1000,
        ..Timer::default()
    };
    timer.visit(timer.entry, &cpu, 100);
    timer.visit(0x4037_0000, &cpu, 101);
    timer.visit(timer.entry, &cpu, 140);
    timer.visit(0x4200_0300, &cpu, 210);
    assert_eq!((timer.calls, timer.total), (1, 110));
    assert!(timer.back.is_none());
}

// Observe the same interval as the optical attachment. Boot and prior
// menu work should not count toward the cost of a conversation.
fn account(bus: &SocBus, initial: Option<esp32s3::service::Observations>) {
    let Some(a) = initial else {
        return;
    };
    let b = bus.observations().unwrap();
    assert_eq!(b.unsupported, None, "Resolve the missing device service");
    assert_eq!(b.lost, a.lost, "Check DMA FIFO service and overflow");
    let [data, code] = [0, 1].map(|i| b.fills[i] - a.fills[i]);
    eprintln!(
        "Observed {code} instruction and {data} data fills, {} SPI3 wire bytes, {} CPU and {} DMA wait ticks.",
        b.shifted - a.shifted, b.cpu_wait_ticks[0] - a.cpu_wait_ticks[0], b.dma_wait_ticks - a.dma_wait_ticks
    );
}

struct Link {
    timers: Vec<Timer>,
    board: k150::Shared,
    world: Rc<World>,
    target: Option<OpticalPeer>,
    score: Rc<RefCell<Score>>,
    load: u32,
    apb_phase: Option<u64>,
    tick: u64,
    ccount: u32,
    origin: u64,
    offset: u64,
    frontier: u64,
    high: Option<bool>,
    running: bool,
    previous: u64,
}

impl Drop for Link {
    fn drop(&mut self) {
        for timer in &self.timers {
            timer.report();
        }
    }
}

fn bus_edge(tick: u64, phase: u64) -> u64 {
    tick.saturating_sub((tick + 3 - phase) % 3)
}

#[test]
fn last_apb_edge_before_an_issue() {
    assert_eq!(bus_edge(0, 2), 0);
    for phase in 0..3 {
        for tick in 2..300 {
            let edge = bus_edge(tick, phase);
            assert!(edge <= tick && edge + 3 > tick);
            assert_eq!(edge % 3, phase);
        }
    }
}

impl Link {
    fn pin(&mut self, bus: &mut SocBus, read: bool) {
        let p = &bus.periph;
        if read {
            assert!(
                connected(bus)
                    && p.gpio.func_in_sel[222..=224]
                        .iter()
                        .all(|x| x & 255 == 0xbc),
                "Route G5 and three constant zeros to dedicated bits 0..3 before summing reads"
            );
        }
        let drive = p.gpio.enable & 32 != 0;
        let load = (p.io_mux.read(24) >> 7 & 3) | (u32::from(drive) << 2);
        if !read && load == self.load {
            return;
        }
        if drive {
            assert_eq!(
                ChipPins::S3.routes(&p.gpio, &p.io_mux).software_output(5),
                Some(true)
            );
        }
        if self.load & 4 != 0 && !drive {
            let mut s = self.score.borrow_mut();
            s.gates += 1;
            if s.packets > 0 {
                // Count issue phases before applying an optional APB grid.
                // At a locked 240 MHz one CCOUNT tick is one wall tick.
                s.releases[(self.tick % 3) as usize] += 1;
                if let Some(end) = s.end_of_stop.take() {
                    assert!(
                        self.tick >= end,
                        "Finish the stop bit before switching direction"
                    );
                    s.longest_switch = s.longest_switch.max(self.tick - end);
                }
                if let Some((tick, counter)) = s.last_release {
                    assert_eq!(
                        self.ccount.wrapping_sub(counter),
                        (self.tick - tick) as u32,
                        "Check CCOUNT during active execution, memory stalls and trap entry"
                    );
                }
                s.last_release = Some((self.tick, self.ccount));
            }
        }
        // A pin change becomes visible here at the next issue. In the
        // optional phase comparison land the change at the last APB edge
        // by then. Dedicated reads always keep the full CPU resolution.
        let tick = if let Some(phase) = self.apb_phase.filter(|_| !read) {
            bus_edge(self.tick, phase)
        } else {
            self.tick
        };
        self.load = load;
        if let Some(peer) = &mut self.target {
            peer.synchronize(&self.world, tick);
        }
        let high = unsafe { port_step(self.world.0, tick, load) };
        if read {
            let mut score = self.score.borrow_mut();
            if score.packets != 0 && self.tick - self.previous > 24 {
                score.banks += 1;
                if let Some(start) = score.last_start.replace(self.tick) {
                    let dt = self.tick - start;
                    if dt < 650 {
                        score.min = score.min.min(dt);
                        score.max = score.max.max(dt);
                    }
                }
            }
            self.previous = self.tick;
            score.reads += 1;
            score.highs += u64::from(high);
        }
        if self.high != Some(high) {
            bus.gpio_set_input(5, high);
            self.high = Some(high);
        }
    }

    fn emit(&mut self, bus: &mut SocBus) {
        steady_panel(&self.board.borrow(), bus);
        let p = &mut bus.periph;
        let routes = ChipPins::S3.routes(&p.gpio, &p.io_mux);
        assert!(routes.matrix_output(46, RMT_SIG_OUT0 + 3));
        let mut b = self.board.borrow_mut();
        // The fork reports software GPIO on this net. RMT drives the
        // routed pin for each high interval instead.
        b.ir_gate = true;
        assert!(b.ir_powered(), "Check 5V_VBUS before pulsing G46");
        b.ir_gate = false;
        drop(b);
        let r = &mut p.rmt;
        let tx = &r.ch[3];
        assert_eq!(tx.rd, 0);
        assert_eq!((tx.conf0 >> 8) & 255, 1);
        let fifo = r.dma_fifo().make_contiguous();
        let n = fifo
            .iter()
            .position(|x| *x & 32767 == 0)
            .expect("Supply a complete RMT train");
        assert!(n > 0);
        if let Some(peer) = &mut self.target {
            peer.synchronize(&self.world, self.tick);
        }
        unsafe { port_send(self.world.0, self.tick, fifo.as_ptr(), n as u32) }
        if let Some(other) = &self.target {
            other.radiate(&self.world);
        }
        let mut s = self.score.borrow_mut();
        assert!(
            self.tick >= s.next_burst,
            "Budget the full preceding emitter on time"
        );
        let high: u64 = fifo[..n]
            .iter()
            .map(|&word| {
                assert_eq!(
                    word & 0x8000_8000,
                    0x8000,
                    "Emit a pulse followed by darkness"
                );
                assert!(
                    (128..=132).contains(&(word & 32767)),
                    "Check G46 pulse width against 3/16 of a bit at 80 MHz"
                );
                u64::from(word & 32767)
            })
            .sum();
        assert!(
            high < 2_000 * 80,
            "Limit the high time in one DMA burst to 2 ms"
        );
        s.next_burst = self.tick + high * 3 * 20;
        let low: u64 = fifo[..n].iter().map(|word| u64::from(word >> 16)).sum();
        let stop = self.tick + 3 * (low + high);
        if self.target.is_some() {
            s.emissions.push(self.tick..stop);
        }
        s.end_of_stop = Some(stop);
        // A conservative clock for an alternating exchange. Includes both
        // of our transmissions and everything the two players did between
        // them. A deliberate timeout also shows up here.
        if s.packets > 0 && stop - s.previous_launch > s.longest_round {
            s.longest_round = stop - s.previous_launch;
            s.round_ending_at = s.packets + 1;
        }
        s.previous_launch = self.tick;
        s.packets += 1;
        s.writes_before_last_tx = bus.flash_log.as_ref().map(Vec::len);
        if s.packets <= 6 || s.packets.is_multiple_of(25) {
            eprintln!(
                "TX {} at {} µs, {n} pulses after {} gates",
                s.packets,
                self.tick / 240,
                s.gates
            );
        }
    }
}

impl Observer<S3> for Link {
    fn name(&self) -> &'static str {
        "photodiode"
    }
    fn wants(&self) -> Wants {
        Wants::INSN
    }

    fn on_insn(
        &mut self,
        cx: &Ctx,
        core: usize,
        cpu: &<S3 as Soc>::Core,
        bus: &mut SocBus,
        pc: u32,
    ) -> Option<Stop> {
        if core != 0 {
            return None;
        }
        // The bus owns wall time, including stalls and WAITI. Inside
        // one batch issued at 240 MHz, CCOUNT resolves individual reads.
        if self.frontier == cx.cycles {
            self.tick += u64::from(cpu.ccount.wrapping_sub(self.ccount));
        } else {
            let tick = self.offset + cx.cycles - self.origin;
            assert!(
                tick >= self.tick,
                "Check instruction timing within this batch"
            );
            self.tick = tick;
            self.frontier = cx.cycles;
        }
        self.ccount = cpu.ccount;
        for timer in &mut self.timers {
            timer.visit(pc, cpu, self.tick);
        }
        // Long intervals without reads include EEPROM work, sleep and
        // decoding. Release the other solver periodically during these too.
        if let Some(peer) = &mut self.target {
            if self.tick - peer.sent >= 512 {
                peer.publish(self.tick);
            }
        }
        // The circuit is advanced at changes of load and lazily at GPIO
        // queries. Decode EE.GET_GPIO_IN, independently of its destination.
        let read = (0x40370000..0x403e0000).contains(&pc)
            && bus.read8_unpriced(pc).ok().is_some_and(|x| x & 15 == 4)
            && bus.read8_unpriced(pc + 1) == Ok(8)
            && bus.read8_unpriced(pc + 2) == Ok(0x65);
        self.pin(bus, read);
        None
    }

    fn after_insn(
        &mut self,
        _cx: &Ctx,
        core: usize,
        _cpu: &<S3 as Soc>::Core,
        bus: &mut SocBus,
    ) -> Option<Stop> {
        if core == 0 {
            let running = bus.periph.rmt.ch[3].running;
            if running && !self.running {
                self.emit(bus);
            }
            self.running = running;
        }
        None
    }
}

fn connected(b: &SocBus) -> bool {
    b.periph.gpio.func_in_sel[221] & 255 == 0x85
}

fn steady_panel(board: &k150::Board, bus: &SocBus) {
    assert!(
        board.display_on() && matches!(board.backlight(bus), Some((_, 65535))),
        "Hold G38 high before calibrating G5 and throughout the exchange"
    );
}

// Compare peak light across different game pictures. The same palette
// paper is present on both. Allow for quantization of very dim RGB565.
fn peak_light(board: &k150::Board, duty: u32) -> f64 {
    let peak = board
        .frame()
        .into_iter()
        .map(|c| {
            let r = f64::from(c >> 11) / 31.;
            let g = f64::from(c >> 5 & 63) / 63.;
            let b = f64::from(c & 31) / 31.;
            r.max(g).max(b)
        })
        .fold(0., f64::max);
    peak.powf(2.2) * f64::from(duty) / 65535.
}

impl Device {
    pub fn brightness(&self) -> u32 {
        self.board
            .borrow()
            .backlight(&self.machine.bus)
            .expect("Check the backlight supply and PWM routing")
            .1
    }

    fn open_radio(&mut self) -> (u64, u32) {
        let brightness = self.brightness();
        let initial = peak_light(&self.board.borrow(), brightness);
        let m = &mut self.machine;
        m.bus
            .schedule_gpio(m.bus.cycles, FRONT, Some(false))
            .unwrap();
        m.bus
            .schedule_gpio(m.bus.cycles + 120 * MS, FRONT, None)
            .unwrap();
        let before = m.bus.cycles;
        let prev = std::mem::replace(&mut m.max_cycles, before + 2000 * MS);
        let stop = m.run_until(u64::MAX, connected);
        assert!(
            connected(&m.bus),
            "Did not connect G5: {stop:?} pc {:x} {}",
            m.cores[0].pc,
            String::from_utf8_lossy(&m.console.uart0)
        );
        assert_eq!(m.bus.periph.frequencies(), (240_000_000, 80_000_000));
        steady_panel(&self.board.borrow(), &m.bus);
        let active = peak_light(&self.board.borrow(), 65535);
        assert!(
            (active - initial).abs() <= 0.3 * initial + 0.002,
            "Preserve the player's brightness while G38 is steady ({initial} → {active})"
        );
        m.max_cycles = prev;
        (before, brightness)
    }

    fn settled(&mut self, brightness: u32) {
        self.run(330);
        assert_eq!(
            self.brightness(),
            brightness,
            "Restore the selected brightness when Connect exits"
        );
    }

    fn attach(
        &mut self,
        world: Rc<World>,
        target: Option<OpticalPeer>,
        offset: u64,
    ) -> Rc<RefCell<Score>> {
        let m = &mut self.machine;
        let score = Rc::new(RefCell::new(Score {
            min: u64::MAX,
            ..Default::default()
        }));
        m.add_observer(Box::new(Link {
            timers: Timer::selected(),
            board: self.board.clone(),
            world,
            target,
            score: score.clone(),
            load: 0,
            apb_phase: std::env::var("STICK_SIM_APB_PHASE")
                .ok()
                .map(|x| x.parse().expect("APB phase in 240 MHz ticks")),
            tick: offset,
            ccount: m.cores[0].ccount,
            origin: m.bus.cycles,
            offset,
            frontier: m.bus.cycles,
            high: None,
            running: false,
            previous: 0,
        }));
        score
    }

    // Leave the visitor outside discovery. For cancellation, fit
    // the entire tap inside a masked listen of at least 97 ms.
    pub fn discover_alone(&mut self, tap: Option<(u32, u8)>) {
        let (before, brightness) = self.open_radio();
        let scene = Scene {
            stagger: 5_000_000.,
            ..match self.socket.get() {
                Contact::Fitted(scene) => scene,
                Contact::Empty => Scene::default(),
                Contact::Reversed => panic!("Use the clamped contact case for reversed leads"),
            }
        };
        let mut input = scene.setup(self.board.borrow().unit());
        input.bare = matches!(self.socket.get(), Contact::Empty);
        let world = Rc::new(World(unsafe { port_k150(&input, 0) }));
        let score = self.attach(world, None, 0);
        let m = &mut self.machine;
        let prev = std::mem::replace(&mut m.max_cycles, before + 4000 * MS);
        if let Some((attempt, button)) = tap {
            m.run_until(u64::MAX, |b| {
                !connected(b) || score.borrow().packets == attempt
            });
            assert_eq!(score.borrow().packets, attempt, "Ignore the opening press");
            let probe = m.bus.cycles;
            m.bus
                .schedule_gpio(probe + 22 * MS, button, Some(false))
                .unwrap();
            m.bus.schedule_gpio(probe + 62 * MS, button, None).unwrap();
            m.max_cycles = probe + 160 * MS;
        }
        let expected = tap.map_or(20, |(n, _)| n);
        let stop = m.run_until(u64::MAX, |b| {
            !connected(b) || score.borrow().packets > expected
        });
        m.remove_observer("photodiode");
        m.max_cycles = prev;
        assert!(
            !connected(&m.bus),
            "End discovery after {expected} probes: {stop:?}"
        );
        assert_eq!(score.borrow().packets, expected);
        if tap.is_none() {
            let ms = (m.bus.cycles - before) / MS;
            assert!(
                (1953..=3200).contains(&ms),
                "Keep all twenty quiet windows and allow time for jitter. Search took {ms} ms"
            );
            eprintln!("Search without a partner lasted {ms} ms");
        }
        self.settled(brightness);
    }

    pub fn infrared(&mut self, mode: u32, result: u32) -> Outcome {
        self.exchange_light(mode, result, Scene::default())
    }
    pub fn exchange_light(&mut self, mode: u32, result: u32, scene: Scene) -> Outcome {
        self.run_link(mode, result, scene, false)
    }

    pub fn cancel_upload(&mut self, mode: u32) {
        // The Stick exits immediately. HGSS already accepted F8 and times
        // out (result 2) when the next page goes unanswered.
        self.run_link(mode, 2, Scene::default(), true);
    }

    fn run_link(&mut self, mode: u32, result: u32, scene: Scene, cancel: bool) -> Outcome {
        self.socket.set(Contact::Fitted(scene));
        let (before, brightness) = self.open_radio();
        let m = &mut self.machine;
        if cancel {
            // A player cancels during the course graphics upload.
            m.bus
                .schedule_gpio(m.bus.cycles + 170 * MS, super::SIDE, Some(false))
                .unwrap();
            m.bus
                .schedule_gpio(m.bus.cycles + 240 * MS, super::SIDE, None)
                .unwrap();
        }
        let unit = self.board.borrow().unit();
        let world = Rc::new(World(unsafe { port_k150(&scene.setup(unit), mode) }));
        let score = self.attach(world.clone(), None, 0);
        let m = &mut self.machine;
        let prev = m.max_cycles;
        // Host guard for the whole scene. A first send has 374 pages,
        // each with its own on-air deadline and potentially several
        // flash programs. Allow 100 ms per turn plus discovery and exit.
        m.max_cycles = before + 45_000 * MS;
        let opening = m.bus.observations();
        let stop = m.run_until(u64::MAX, |b| !connected(b));
        account(&m.bus, opening);
        m.remove_observer("photodiode");
        m.max_cycles = prev;
        let ticks = m.bus.cycles - before;
        let s = score.borrow();
        let outcome = unsafe { port_result(world.0) };
        eprintln!(
            "Link in {} ms. {} TX, {} gates, {}/{} highs. Peer received {}, sent {}, result {outcome}.",
            ticks / MS,
            s.packets,
            s.gates,
            s.highs,
            s.reads,
            unsafe { port_received(world.0) },
            unsafe { port_sent(world.0) }
        );
        assert!(
            !connected(&m.bus),
            "Link stopped: {stop:?} {}",
            String::from_utf8_lossy(&m.console.uart0)
        );
        eprintln!(
            "{} banks after first TX. {} to {} cycles between first reads. Releases by CPU phase {:?}.",
            s.banks, s.min, s.max, s.releases
        );
        assert!(s.packets > 0 && s.reads > s.highs && s.highs > 0);
        s.report_timing();
        if outcome != result {
            // Ask for exactly what a player could export after a failure.
            // Wait until the outcome is known before attaching any cable.
            self.cable(true);
            self.run(330);
            self.screen("unexpected");
            let record = self.fetch_report("unexpected");
            eprintln!(
                "Saved unexpected.swir · game {}, radio {}",
                record[6], record[7]
            );
        }
        assert_eq!(
            outcome, result,
            "Unexpected peer outcome. Inspect the last exchange in unexpected.swir"
        );
        if cancel {
            assert!(
                s.packets > 5 && s.packets < 25,
                "Exercise cancellation after writing pages"
            );
        }
        self.settled(brightness);
        Outcome {
            world,
            writes_before_last_tx: s.writes_before_last_tx,
        }
    }
}

// Both RMTs use the same timeline. Count only the uninterrupted run
// of overlapping transmissions before either player can listen.
pub fn opening_collisions(left: &[Range<u64>], right: &[Range<u64>]) -> usize {
    left.iter()
        .zip(right)
        .take_while(|(a, b)| a.start < b.end && b.start < a.end)
        .count()
}

#[test]
fn stop_at_the_first_nonoverlapping_probe() {
    let a = [10..20, 110..120, 210..220, 310..320];
    assert_eq!(opening_collisions(&a, &[0..10, 110..120]), 0);
    assert_eq!(opening_collisions(&a, &[10..20, 121..131]), 1);
    assert_eq!(
        opening_collisions(&a, &[10..20, 109..119, 220..230, 310..320]),
        2
    );
}

impl Device {
    pub fn meet(
        &mut self,
        scene: Scene,
        target: OpticalPeer,
        offset: u64,
        right: bool,
    ) -> Vec<Range<u64>> {
        self.socket.set(Contact::Fitted(scene));
        let (before, brightness) = self.open_radio();
        let input = scene.setup(self.board.borrow().unit());
        let world = Rc::new(World(unsafe { port_twin(&input, right) }));
        let start = offset + self.machine.bus.cycles - before;
        let score = self.attach(world, Some(target), start);
        let m = &mut self.machine;
        let limit = std::mem::replace(&mut m.max_cycles, before + 4000 * MS);
        let opening = m.bus.observations();
        let stop = m.run_until(u64::MAX, |b| !connected(b));
        account(&m.bus, opening);
        m.remove_observer("photodiode");
        m.max_cycles = limit;
        assert!(
            !connected(&m.bus),
            "K150 stopped at {} µs: {stop:?}",
            m.bus.cycles / 240
        );
        let s = score.borrow();
        eprintln!(
            "Stick {} finished at {} ms after {} gates, {} transmissions",
            self.serial,
            (m.bus.cycles - before + offset) / MS,
            s.gates,
            s.packets
        );
        s.report_timing();
        assert!(s.gates > 0 && s.highs > 0 && s.highs < s.reads);
        self.settled(brightness);
        s.emissions.clone()
    }
}

pub fn verify_guest(before: &[u8], after: &[u8], visitor: &[u8]) {
    for e in [before, after, visitor] {
        crate::save::verify(e);
    }
    let mismatch = unsafe { meeting_outcome(before.as_ptr(), after.as_ptr(), visitor.as_ptr()) };
    if !mismatch.is_null() {
        let reason = unsafe { std::ffi::CStr::from_ptr(mismatch) };
        panic!("Wrong visitor: {reason:?}");
    }
}
