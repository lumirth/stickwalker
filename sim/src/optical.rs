//! Run an unmodified game against light. The board exposes G5 pull and drive
//! changes to the attached circuit and sees only its digital level in return.
//! The emitting edge source is the S3's RMT FIFO with the board gate applied.
mod peers;
#[cfg(all(test, feature = "g5"))]
mod schedule;
mod socket;
mod timing;
mod traffic;
mod world;

pub use peers::{opening_collisions, peers, OpticalPeer};
pub use socket::{socket, Contact, Socket};
pub use timing::check_cadence;
pub use traffic::Traffic;
pub use world::{verify_guest, Coupling, Outcome, Scene, Turn};

use super::{Device, FRONT, MS};
use emu_core::Bus;
use esp32s3::{
    board::k150,
    bus::{SocBus, RMT_SIG_OUT0},
    Stop, S3,
};
use esp_soc::{pins::ChipPins, Ctx, Observer, Soc, SocBus as _, Wants};
use std::{cell::RefCell, ops::Range, rc::Rc};
use timing::{account, Timer};
use world::World;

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
        let high = self.world.step(tick, load);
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
        self.world.send(self.tick, &fifo[..n]);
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
            peer.progress(self.tick);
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
        let world = World::original(&input, 0);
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
        let world = World::original(&scene.setup(unit), mode);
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
        let (outcome, received, sent) = world.result();
        eprintln!(
            "Link in {} ms. {} TX, {} gates, {}/{} highs. Peer received {}, sent {}, result {outcome}.",
            ticks / MS,
            s.packets,
            s.gates,
            s.highs,
            s.reads,
            received,
            sent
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
        let world = World::twin(&input, right);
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
