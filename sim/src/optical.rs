//! Run an unmodified game against light. The board exposes G5 pull and drive
//! changes to the attached circuit and sees only its digital level in return.
//! The emitting edge source is the S3's RMT FIFO with the board gate applied.
use super::{Device, FRONT, MS};
use emu_core::Bus;
use esp32s3::{
    board::k150,
    bus::{SocBus, RMT_SIG_OUT0},
    Stop, S3,
};
use esp_soc::{pins::ChipPins, Ctx, Observer, Soc, SocBus as _, Wants};
use std::{cell::RefCell, ffi::c_void, rc::Rc};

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
    sensitivity: f64,
    dc: f64,
    ripple: f64,
    hz: f64,
    noise: f64,
    cm: f64,
    loss: f64,
    yaw: f64,
    stagger: f64,
}

#[derive(Clone, Copy)]
pub struct Scene {
    pub cm: f64,
    pub loss: f64,
    pub yaw: f64,
    pub dc: f64,
    pub ripple: f64,
    pub hz: f64,
    pub noise: f64,
    pub sensitivity: f64,
    pub stagger: f64,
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
            sensitivity: self.sensitivity,
            dc: self.dc,
            ripple: self.ripple,
            hz: self.hz,
            noise: self.noise,
            cm: self.cm,
            loss: self.loss,
            yaw: self.yaw,
            stagger: self.stagger,
        }
    }
}

unsafe extern "C" {
    fn port_k150(setup: &Setup, mode: u32) -> *mut c_void;
    fn port_verify(
        port: *mut c_void,
        before: *const u8,
        after: *const u8,
    ) -> *const std::ffi::c_char;
    fn port_free(port: *mut c_void);
    fn port_step(port: *mut c_void, ticks: u64, load: u32) -> bool;
    fn port_send(port: *mut c_void, ticks: u64, words: *const u32, count: u32);
    fn port_result(port: *mut c_void) -> u32;
    fn port_sent(port: *mut c_void) -> u32;
    fn port_received(port: *mut c_void) -> u32;
}

struct World(*mut c_void);

pub struct Outcome(Rc<World>);
impl Outcome {
    pub fn verify(&self, before: &[u8], after: &[u8]) {
        for image in [before, after] {
            crate::save::verify(image);
        }
        let message = unsafe { port_verify(self.0 .0, before.as_ptr(), after.as_ptr()) };
        if !message.is_null() {
            let reason = unsafe { std::ffi::CStr::from_ptr(message) };
            panic!("Wrong retained data: {reason:?}");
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
    gates: u64,
    reads: u64,
    highs: u64,
    banks: u64,
    min: u64,
    max: u64,
}

struct Link {
    board: k150::Shared,
    world: Rc<World>,
    score: Rc<RefCell<Score>>,
    load: u32,
    tick: u64,
    ccount: u32,
    high: Option<bool>,
    running: bool,
    previous: u64,
}

impl Link {
    fn pin(&mut self, bus: &mut SocBus, read: bool) {
        let p = &bus.periph;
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
            self.score.borrow_mut().gates += 1;
        }
        self.load = load;
        let high = unsafe { port_step(self.world.0, self.tick, load) };
        if read {
            let mut score = self.score.borrow_mut();
            if score.packets != 0 && self.tick - self.previous > 24 {
                score.banks += 1;
                let dt = self.tick - self.previous;
                if dt < 650 {
                    score.min = score.min.min(dt);
                    score.max = score.max.max(dt);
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
        unsafe { port_send(self.world.0, self.tick, fifo.as_ptr(), n as u32) }
        let mut s = self.score.borrow_mut();
        s.packets += 1;
        if s.packets <= 6 || s.packets.is_multiple_of(25) {
            eprintln!(
                "TX {}: {n} pulses at {} µs after {} gates, {}/{} high, peer {}/{}",
                s.packets,
                self.tick / 240,
                s.gates,
                s.highs,
                s.reads,
                unsafe { port_received(self.world.0) },
                unsafe { port_sent(self.world.0) }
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
        _cx: &Ctx,
        core: usize,
        cpu: &<S3 as Soc>::Core,
        bus: &mut SocBus,
        pc: u32,
    ) -> Option<Stop> {
        if core != 0 {
            return None;
        }
        self.tick += u64::from(cpu.ccount.wrapping_sub(self.ccount));
        self.ccount = cpu.ccount;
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

impl Device {
    pub fn infrared(&mut self, mode: u32, result: u32) -> Outcome {
        self.exchange_light(mode, result, Scene::default())
    }
    pub fn exchange_light(&mut self, mode: u32, result: u32, scene: Scene) -> Outcome {
        let m = &mut self.machine;
        m.bus
            .schedule_gpio(m.bus.cycles, FRONT, Some(false))
            .unwrap();
        m.bus
            .schedule_gpio(m.bus.cycles + 120 * MS, FRONT, None)
            .unwrap();
        let before = m.bus.cycles;
        let prev = std::mem::replace(&mut m.max_cycles, before + 2000 * MS);
        let connected = |b: &SocBus| b.periph.gpio.func_in_sel[221] & 255 == 0x85;
        let stop = m.run_until(u64::MAX, connected);
        assert!(
            connected(&m.bus),
            "Did not connect G5: {stop:?} pc {:x} {}",
            m.cores[0].pc,
            String::from_utf8_lossy(&m.console.uart0)
        );
        assert_eq!(m.bus.periph.frequencies(), (240_000_000, 80_000_000));
        if result == 0 {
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
        let score = Rc::new(RefCell::new(Score {
            min: u64::MAX,
            ..Default::default()
        }));
        m.add_observer(Box::new(Link {
            board: self.board.clone(),
            world: world.clone(),
            score: score.clone(),
            load: 0,
            tick: 0,
            ccount: m.cores[0].ccount,
            high: None,
            running: false,
            previous: 0,
        }));
        m.max_cycles = before + 16_000 * MS;
        let stop = m.run_until(u64::MAX, |b| !connected(b));
        m.remove_observer("photodiode");
        m.max_cycles = prev;
        let ticks = m.bus.cycles - before;
        let s = score.borrow();
        let outcome = unsafe { port_result(world.0) };
        eprintln!("Link in {} ms. {} TX, {} gates, {}/{} highs. Peer received {}, sent {}, result {outcome}.",
            ticks/MS,s.packets,s.gates,s.highs,s.reads,
            unsafe { port_received(world.0) }, unsafe { port_sent(world.0) });
        assert!(
            !connected(&m.bus),
            "Link stopped: {stop:?} {}",
            String::from_utf8_lossy(&m.console.uart0)
        );
        eprintln!(
            "{} banks after first TX. {} to {} cycles per bank.",
            s.banks, s.min, s.max
        );
        assert!(s.packets > 0 && s.reads > s.highs && s.highs > 0);
        assert_eq!(outcome, result);
        if result == 0 {
            assert!(
                s.packets > 5 && s.packets < 25,
                "Exercise cancellation after writing pages"
            );
        }
        self.run(330);
        Outcome(world)
    }
}
