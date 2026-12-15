//! The C optical bench owns the circuit, the original peer and its save.
//! Keep all layout, ownership and pointer conversions at this boundary.
use super::Traffic;
use esp32s3::board::k150;
use std::{ffi::c_void, rc::Rc};

// Field order and units match bench/port.h. Unit owns the pin and
// supply, this setup owns only the external component and the scene.
#[repr(C)]
pub(super) struct Setup {
    pf: f64,
    pull: f64,
    pub(super) falling: f64,
    pub(super) rising: f64,
    pub(super) supply: f64,
    leakage: f64,
    scene: Scene,
    pub(super) bare: bool,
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
    pub(super) fn setup(self, unit: k150::Unit) -> Setup {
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

impl Setup {
    pub(super) fn bias(&self, volts: f64, load: u32, us: f64) -> f64 {
        unsafe { port_bias(self, volts, load, us) }
    }
}

unsafe extern "C" {
    fn port_bias(input: &Setup, volts: f64, load: u32, us: f64) -> f64;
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

pub(super) struct World(*mut c_void);

#[repr(C)]
#[derive(Clone, Copy)]
pub(super) struct Span {
    start: f64,
    end: f64,
    from: f64,
    to: f64,
}

// A single machine owns the C port. The instruction observer and the
// post-game verifier share its lifetime on one thread. No C pointer or
// borrowed slice crosses the link to a second machine.
impl World {
    pub(super) fn original(setup: &Setup, mode: u32) -> Rc<Self> {
        Self::own(unsafe { port_k150(setup, mode) })
    }

    pub(super) fn twin(setup: &Setup, right: bool) -> Rc<Self> {
        Self::own(unsafe { port_twin(setup, right) })
    }

    fn own(ptr: *mut c_void) -> Rc<Self> {
        assert!(!ptr.is_null(), "Failed to construct the optical port");
        Rc::new(Self(ptr))
    }

    pub(super) fn step(&self, tick: u64, load: u32) -> bool {
        unsafe { port_step(self.0, tick, load) }
    }

    pub(super) fn send(&self, tick: u64, words: &[u32]) {
        unsafe {
            port_send(
                self.0,
                tick,
                words.as_ptr(),
                words.len().try_into().unwrap(),
            )
        }
    }

    pub(super) fn illuminate(&self, light: &[Span]) {
        unsafe { port_illuminate(self.0, light.as_ptr(), light.len().try_into().unwrap()) }
    }

    pub(super) fn emission(&self) -> Vec<Span> {
        // Copy before the next RMT activation can replace the buffer.
        let mut n = 0;
        unsafe {
            let start = port_emission(self.0, &mut n);
            if n == 0 {
                return Vec::new();
            }
            assert!(!start.is_null());
            std::slice::from_raw_parts(start, n as usize).to_vec()
        }
    }

    pub(super) fn result(&self) -> (u32, u32, u32) {
        unsafe {
            (
                port_result(self.0),
                port_received(self.0),
                port_sent(self.0),
            )
        }
    }
}

pub struct Outcome {
    pub(super) world: Rc<World>,
    // Bus operations complete when the controller publishes them.
    // Sample the frontier at the actual start of the last RMT burst.
    pub writes_before_last_tx: Option<usize>,
}
impl Outcome {
    pub fn verify_traffic(&self, before: &[u8], bytes: Traffic) {
        assert_eq!(before.len(), crate::wire::SAVE_SIZE);
        let (tx, rx) = bytes.first_attempt();
        Self::check(unsafe {
            port_verify_transfer(
                self.world.0,
                before.as_ptr(),
                tx.as_ptr(),
                tx.len().try_into().unwrap(),
                rx.as_ptr(),
                rx.len().try_into().unwrap(),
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
