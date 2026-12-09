use crate::pad_physics::{
    self, PadParams, CYCLES_PER_BIT, CYCLES_PER_US,
};
use crate::peer::Peer;
use crate::upstream_walker::UpstreamWalker;
use std::cell::RefCell;
use std::collections::VecDeque;
use std::fs;
use std::path::Path;
use std::rc::Weak;

/// Cycles between a transmitting Stick's RMT edge and the light reaching the other Stick.
pub const OPTICAL_CHANNEL_LATENCY: u64 = 480;

/// The rig's step with an upstream walker attached, and how far the walker runs
/// ahead of the Stick: under the 82 us from a character's start to its stop bit,
/// so the walker never passes a byte the Stick has begun to send.
pub const UPSTREAM_STEP: u64 = 48 * 240;

// The fitted nominal model uses 19 pF and 45 kΩ. The weak cases vary
// received current, pad trip level, and timing independently of the decoder.
const APPROACH_FLOOR_UA: f64 = 4.0;

#[derive(Clone, Copy)]
pub enum PathModel {
    Nominal,
    Weak,
    WeakLowTrip,
    HighTrip,
    WidePad,
    SlowPad,
    SlowPadLowTrip,
    LampRoom,
    Bright,
    Daylight,
}

impl PathModel {
    fn capacitance_pf(self) -> f64 {
        // The receiver requirements accept pads of 9-30 pF (pin plus diode);
        // the slow and wide pads sit at that ceiling.
        match self {
            Self::SlowPadLowTrip | Self::SlowPad | Self::WidePad => 30.0,
            Self::LampRoom => 25.0,
            _ => 19.0,
        }
    }

    fn resistance_kohm(self) -> f64 {
        match self {
            Self::SlowPadLowTrip => 85.0,
            Self::SlowPad => 80.0,
            Self::WidePad => 60.0,
            Self::LampRoom => 50.0,
            _ => 45.0,
        }
    }

    fn light_ua(self) -> f64 {
        match self {
            Self::Nominal | Self::LampRoom => 28.5,
            Self::Weak | Self::WeakLowTrip => 3.5,
            Self::HighTrip | Self::WidePad | Self::SlowPad | Self::SlowPadLowTrip => 10.0,
            Self::Bright => 500.0,
            Self::Daylight => 80.0,
        }
    }

    fn trip_v(self) -> f64 {
        match self {
            Self::WeakLowTrip | Self::SlowPadLowTrip => 0.825,
            // Full ESP32-S3 datasheet upper V_IH corner (0.75 * 3.3 V = 2.475 V).
            Self::HighTrip => 2.475,
            Self::Nominal
            | Self::Weak
            | Self::WidePad
            | Self::SlowPad
            | Self::LampRoom
            | Self::Bright
            | Self::Daylight => 1.55,
        }
    }

    fn ambient_ua(self, at: u64) -> f64 {
        let t = at as f64 / 240_000_000.0;
        match self {
            Self::Weak | Self::WeakLowTrip => {
                // Slow drift during Connect and through the exchange.
                let phase = (at / (1000 * CYCLES_PER_US)) % 500;
                1.0 + phase.min(500 - phase) as f64 * (1.0 / 250.0)
            }
            Self::Nominal | Self::HighTrip | Self::WidePad | Self::SlowPad | Self::SlowPadLowTrip => 1.5,
            Self::LampRoom => {
                // A room lit by a filament lamp on 60 Hz mains, flickering at 120 Hz
                // as fast as the requirements allow ambient light to change: 15% of
                // its level over 0.5 ms. (White LED lamps and screens emit no near
                // infrared, so their PWM is telemetry.)
                3.2 + 1.25 * (t * std::f64::consts::TAU * 120.0).sin()
            }
            Self::Bright => 20.0 + 6.0 * (t * std::f64::consts::TAU * 120.0).sin(),
            Self::Daylight => 160.0 + 12.0 * (t * std::f64::consts::TAU * 100.0).sin(),
        }
    }

    fn pulse_cycles(self) -> u64 {
        match self {
            Self::Weak => 350,
            _ => 390,
        }
    }

    fn bit_cycles(self) -> f64 {
        CYCLES_PER_BIT
            * match self {
                Self::Nominal | Self::LampRoom => 1.00156,
                Self::Weak => 0.994,
                Self::WeakLowTrip | Self::HighTrip => 1.006,
                Self::WidePad | Self::SlowPad => 1.0087,
                Self::SlowPadLowTrip => 0.992,
                Self::Bright | Self::Daylight => 0.9913,
            }
    }

    pub fn recovery_tail(self) -> (f64, f64) {
        match self {
            // Fitted to the physical close-range DS capture (17% start, 300-cycle decay).
            Self::Bright => (0.17, 300.0),
            _ => (0.0, 300.0),
        }
    }

    pub fn slow_diffusion_tail(self) -> (f64, f64) {
        match self {
            // Secondary neutral-bulk diffusion tail on close-range 870 nm DS links (~1.5%, 3 us);
            // 940 nm self-echo TX reflections use a deeper (5%, 12.5 us) bulk tail below.
            Self::Bright => (0.015, 720.0),
            _ => (0.0, 720.0),
        }
    }
}

pub enum TornWrite {
    Upload,
    Publish,
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum DiodeFault {
    None,
    ShortGnd,
    Reversed,
    Short5V,
}

impl TornWrite {
    pub fn matches(&self, after_commit: bool, data: &[u8]) -> bool {
        match self {
            Self::Upload => !after_commit,
            Self::Publish => after_commit && !data.is_empty(),
        }
    }
}

struct Turn {
    walker: Vec<u8>,
    console: Vec<u8>,
}

#[derive(Clone, Copy)]
struct IncomingPulse {
    on: u64,
    off: u64,
    scale: f64,
    is_self: bool,
    is_940nm: bool,
}

pub struct Optics {
    pub path: PathModel,
    pub remote: Option<Weak<RefCell<Optics>>>,
    turns: VecDeque<Turn>,
    incoming: VecDeque<IncomingPulse>,
    voltage: f64,
    pad_time: u64,
    pull: bool,
    pending_pull: Option<(u64, bool)>,
    drive: Option<bool>,
    session_token: Option<[u8; 4]>,
    pub sent: Vec<Vec<u8>>,
    pub peer: Option<Peer>,
    pub cut: Option<TornWrite>,
    pub commit_received: bool,
    pub lose_commit_reply: bool,
    pub lost_reply: bool,
    pub power_cut: bool,
    pub drop_frame_pulse: Option<usize>,
    pub dropped_pulse: bool,
    pub exchanges: usize,
    pub missed: Option<String>,
    pub timed: bool,
    pub waveform_active: bool,
    pub replies: Vec<(u64, Vec<u8>)>,
    rng: u32,
    pub aligned_after: u64,
    pub stress_seed: u32,
    pub last_sample_cycle: u64,
    pub lcd_overlap: bool,
    last_stall_slot: u64,
    pub pad_stalls: u64,
    pub startup_light_samples: u64,
    pub startup_interference: bool,
    pub missed_probes: u32,
    pub lose_shutdown: bool,
    pub lost_shutdown: bool,
    pub self_echo: bool,
    pub corrupt_before_commit: bool,
    pub injected_corrupt_commit: bool,
    pub nonlinear_cap: bool,
    pub clock_skew_ppm: i32,
    pub tx_stretch_cycles: i64,
    pub hand_wobble: bool,
    pub startup_ambient_ua: Option<f64>,
    pub startup_ambient_until: u64,
    pub diode_fault: DiodeFault,
    pub boost_5v_on: bool,
    pub strong_drive_into_fault: bool,
    fault_drive_start: Option<u64>,
    pub nmos_pulldown: bool,
    pub contact_ohm: f64,
    pub last_tx_width_ticks: Option<u16>,
    pub peer_agc_rejects: u32,
    pub peer_width_rejects: u32,
    pull_up: bool,
    drive_cap: u8,
    pub ds_vblank_jitter: bool,
    pub approach_ms: u64,
    approach_started: Option<u64>,
    pub min_turnaround_us: Option<u64>,
    pub last_rail_mv: u16,
    pub inter_byte_gap_us: u64,
    pub pwm_hz: f64,
    pub pwm_ua: f64,
    pub pwm_duty: f64,
    pub pad_override: Option<PadParams>,
    pub signal_override_ua: Option<f64>,
    pub ambient_override_ua: Option<f64>,
    pub cr2032_droop_frac: f64,
    pub drop_ir_ack_once: bool,
    pub dropped_ir_ack: bool,
    pub coalesced_recharges: u64,
    pre_recharge_voltage: f64,
    last_tx_end: Option<u64>,
    last_reply_end: Option<u64>,
    last_pulse_off: Option<u64>,
    last_pulse_ua: f64,
    last_pulse_is_940nm: bool,
    safe_high_until: u64,
    /// A retail walker running the upstream protocol, in place of `peer`.
    pub upstream: Option<UpstreamWalker>,
    /// Start of the Stick frame in flight; the walker waits there until it ends.
    upstream_frame_start: Option<u64>,
    upstream_frame: Vec<u8>,
    upstream_frame_at: u64,
    /// Walker bytes begun while the Stick was sending, which it cannot see.
    pub upstream_collisions: u32,
}

impl Optics {
    pub fn new() -> Self {
        Self {
            path: PathModel::Nominal,
            remote: None,
            turns: VecDeque::new(),
            incoming: VecDeque::new(),
            voltage: 0.0,
            pad_time: 0,
            pull: false,
            pending_pull: None,
            drive: None,
            session_token: None,
            sent: Vec::new(),
            peer: None,
            cut: None,
            commit_received: false,
            lose_commit_reply: false,
            lost_reply: false,
            power_cut: false,
            drop_frame_pulse: None,
            dropped_pulse: false,
            exchanges: 0,
            missed: None,
            timed: false,
            waveform_active: false,
            replies: Vec::new(),
            rng: 0xf92b_c421,
            aligned_after: 0,
            stress_seed: 0,
            last_sample_cycle: 0,
            lcd_overlap: false,
            last_stall_slot: u64::MAX,
            pad_stalls: 0,
            startup_light_samples: 0,
            startup_interference: false,
            missed_probes: 0,
            lose_shutdown: false,
            lost_shutdown: false,
            self_echo: false,
            corrupt_before_commit: false,
            injected_corrupt_commit: false,
            nonlinear_cap: true,
            clock_skew_ppm: 0,
            tx_stretch_cycles: 0,
            hand_wobble: false,
            startup_ambient_ua: None,
            startup_ambient_until: 0,
            diode_fault: DiodeFault::None,
            boost_5v_on: false,
            strong_drive_into_fault: false,
            fault_drive_start: None,
            nmos_pulldown: true,
            contact_ohm: 45.0,
            last_tx_width_ticks: None,
            peer_agc_rejects: 0,
            peer_width_rejects: 0,
            pull_up: false,
            drive_cap: 2,
            ds_vblank_jitter: false,
            approach_ms: 0,
            approach_started: None,
            min_turnaround_us: None,
            last_rail_mv: 5000,
            inter_byte_gap_us: 0,
            pwm_hz: 0.0,
            pwm_ua: 0.0,
            pwm_duty: 0.5,
            pad_override: None,
            signal_override_ua: None,
            ambient_override_ua: None,
            cr2032_droop_frac: 0.15,
            drop_ir_ack_once: false,
            dropped_ir_ack: false,
            coalesced_recharges: 0,
            pre_recharge_voltage: 3.3,
            last_tx_end: None,
            last_reply_end: None,
            last_pulse_off: None,
            last_pulse_ua: 0.0,
            last_pulse_is_940nm: false,
            safe_high_until: 0,
            upstream: None,
            upstream_frame_start: None,
            upstream_frame: Vec::new(),
            upstream_frame_at: 0,
            upstream_collisions: 0,
        }
    }

    pub fn effective_pad(&self) -> PadParams {
        let mut p = self.pad_override.unwrap_or(PadParams {
            capacitance_pf: self.path.capacitance_pf(),
            r_pd_kohm: self.path.resistance_kohm(),
            r_pu_kohm: self.path.resistance_kohm(),
            trip_v: self.path.trip_v(),
            hyst_v: 0.0,
            vdd_v: 3.3,
            contact_ohm: self.contact_ohm,
            nmos_pulldown: self.nmos_pulldown,
            nonlinear_cap: self.nonlinear_cap,
            drive_cap: self.drive_cap,
        });
        p.drive_cap = self.drive_cap;
        p
    }

    fn effective_light_ua(&self) -> f64 {
        self.signal_override_ua.unwrap_or_else(|| self.path.light_ua())
    }

    pub fn coalesced_recharge(&mut self, cycle: u64) {
        self.safe_high_until = 0;
        self.coalesced_recharges += 1;
        // Posted APB write-FIFO coalescing under stall collapsed high-drive
        // hold from ~130 ns down to ~25 ns from pre_recharge_voltage.
        let pad = self.effective_pad();
        self.voltage = pad_physics::recharge_pad_voltage(
            &pad,
            self.pre_recharge_voltage,
            6.0, // 25 ns at 240 MHz
            0.0,
            pad.vdd_v,
            true,
        );
        self.pad_time = self.pad_time.max(cycle);
    }

    fn effective_bit_cycles(&self) -> f64 {
        if self.clock_skew_ppm != 0 {
            CYCLES_PER_BIT * (1.0 + f64::from(self.clock_skew_ppm) / 1_000_000.0)
        } else {
            self.path.bit_cycles()
        }
    }

    pub fn advance_peer(&mut self, cycle: u64) -> Result<(), String> {
        if let Some(walker) = &mut self.upstream {
            // While a Stick frame is in flight the walker waits at its start.
            if self.upstream_frame_start.is_some() {
                return Ok(());
            }
            walker.run(cycle + UPSTREAM_STEP);
            for (at, byte) in walker.take() {
                self.upstream_emit(at, byte, cycle);
            }
            return Ok(());
        }
        if cycle < self.aligned_after {
            return Ok(());
        }
        let bit_cycles = self.effective_bit_cycles();
        if let Some(peer) = &mut self.peer {
            let replies = peer
                .advance(cycle / CYCLES_PER_US)
                .map_err(|e| e.to_string())?;
            let mut at = cycle + 380 * CYCLES_PER_US;
            for reply in replies {
                let duration = (reply.len() as f64 * 10.0 * bit_cycles) as u64;
                self.illuminate(&reply, at);
                self.last_reply_end = Some(at + duration);
                self.replies.push((at, reply.clone()));
                at += duration + 380 * CYCLES_PER_US;
            }
        }
        Ok(())
    }

    pub fn stall(&mut self, cycle: u64) -> u32 {
        if !self.timed {
            return 0;
        }
        // The bus model charges the APB write itself; this adds only contention.
        let apb_base = 0u32;
        if self.stress_seed == 0 {
            return apb_base;
        }
        // Two-state Gilbert-Elliott bursty bus contention (2.5 ms bursts every
        // ~18 ms, matching gpio5-timed-bus-load.bin) plus sparse isolated stalls.
        let burst_slot = (cycle / (600_000)) ^ u64::from(self.stress_seed);
        let in_burst = burst_slot.is_multiple_of(7);
        let slot = cycle / 997;
        let phase = (slot + u64::from(self.stress_seed)) % 127;
        let extra = if in_burst && slot != self.last_stall_slot {
            self.last_stall_slot = slot;
            if !((cycle >> 4) ^ u64::from(self.stress_seed)).is_multiple_of(3) {
                self.pad_stalls += 1;
                4 + ((cycle ^ u64::from(self.stress_seed)) % 25) as u32
            } else {
                0
            }
        } else if phase < 3 && slot != self.last_stall_slot {
            self.last_stall_slot = slot;
            self.pad_stalls += 1;
            4 + ((cycle ^ u64::from(self.stress_seed)) % 27) as u32
        } else {
            0
        };
        apb_base + extra
    }

    pub fn trace(&mut self, path: &Path) -> Result<(), String> {
        let bytes = fs::read(path).map_err(|err| err.to_string())?;
        if bytes.len() < 16 || bytes[..8] != *b"HGSSLOG1" {
            return Err("Expected an HGSS hardware capture".into());
        }
        let mut walker = None;
        let mut position = 16;
        while position + 32 <= bytes.len() {
            let kind = bytes[position];
            let count =
                u16::from_be_bytes(bytes[position + 2..position + 4].try_into().unwrap()) as usize;
            position += 32;
            if position + 2 * count > bytes.len() {
                return Err("Truncated HGSS capture".into());
            }
            let wire = &bytes[position..position + count];
            if kind == 1 && !wire.is_empty() {
                walker = Some(wire.to_vec());
            }
            if kind == 2 && !wire.is_empty() {
                let expected = walker.take().ok_or("Console frame without a walker turn")?;
                self.turns.push_back(Turn {
                    walker: expected,
                    console: wire.to_vec(),
                });
            }
            position += 2 * count;
        }
        if position != bytes.len() || self.turns.is_empty() {
            return Err("Empty or truncated exchange".into());
        }
        Ok(())
    }

    pub fn set_timed(&mut self, timed: bool) {
        self.timed = timed;
        if !timed {
            self.waveform_active = false;
        }
    }

    fn note_waveform_activity(&mut self) {
        if self.timed {
            self.waveform_active = true;
        }
    }

    pub fn set_pull(&mut self, cycle: u64, pull: bool) {
        self.note_waveform_activity();
        self.safe_high_until = 0;
        self.pending_pull = Some((cycle, pull));
    }

    pub fn set_mux(&mut self, cycle: u64, mux: u32) {
        self.note_waveform_activity();
        self.safe_high_until = 0;
        self.pull_up = (mux & (1 << 8)) != 0;
        self.drive_cap = ((mux >> 10) & 3) as u8;
        if !self.timed {
            self.pull = (mux & (1 << 7)) != 0;
            self.pending_pull = None;
            self.pad_time = self.pad_time.max(cycle);
        }
    }

    fn check_fault_drive_safety(&mut self, cycle: u64, driving_high: bool) {
        if self.diode_fault == DiodeFault::None || !driving_high {
            self.fault_drive_start = None;
            return;
        }
        // Compute worst-case dead-short pin current from pad model (Vdd / R_drv)
        // against ESP32-S3's 40 mA max datasheet I_OH source spec (at strongest
        // drive setting; BPV10NF V_F test current is 50 mA, 215 mW max dissipation).
        // 50 us is our own conservative hold-duration bound into a faulted pin.
        let pad = self.effective_pad();
        let r_drv = (pad.driver_ohm() - pad.contact_ohm).max(1.0);
        let i_short_ma = (pad.vdd_v / r_drv) * 1000.0;
        let started = *self.fault_drive_start.get_or_insert(cycle);
        let held_us = cycle.saturating_sub(started) / CYCLES_PER_US;
        if i_short_ma > 40.0 || held_us > 50 {
            self.strong_drive_into_fault = true;
        }
    }

    pub fn pad_voltage(&mut self, cycle: u64) -> f64 {
        self.note_waveform_activity();
        self.safe_high_until = 0;
        if let Some((at, pull)) = self.pending_pull.filter(|(at, _)| *at <= cycle) {
            self.pull = pull;
            self.pending_pull = None;
            self.pad_time = self.pad_time.max(at);
        }
        self.check_fault_drive_safety(cycle, self.drive == Some(true));
        let pad = self.effective_pad();
        let base_ambient = match self.startup_ambient_ua {
            Some(ua) if cycle < self.startup_ambient_until => ua,
            _ => self
                .ambient_override_ua
                .unwrap_or_else(|| self.path.ambient_ua(cycle)),
        };
        match self.diode_fault {
            DiodeFault::ShortGnd => 0.02,
            DiodeFault::Reversed => {
                // Exact Shockley diode + contact resistance + Thevenin pad physics.
                let (v_th, r_th_k) = if self.drive == Some(true) {
                    (pad.vdd_v, pad.driver_ohm() * 1e-3)
                } else if self.drive == Some(false) {
                    (0.0, pad.driver_ohm() * 1e-3)
                } else if self.pull_up && !self.pull {
                    (pad.vdd_v, pad.r_pu_kohm)
                } else if self.pull_up && self.pull {
                    let denom = pad.r_pu_kohm + pad.r_pd_kohm;
                    (
                        pad.vdd_v * pad.r_pd_kohm / denom,
                        (pad.r_pu_kohm * pad.r_pd_kohm) / denom,
                    )
                } else if self.pull {
                    (0.0, pad.r_pd_kohm)
                } else {
                    (0.0, 10_000.0)
                };
                pad_physics::solve_diode_node_v(
                    v_th,
                    r_th_k,
                    base_ambient,
                    pad.contact_ohm,
                    0.54,
                    0.036,
                    true,
                )
                .max(0.0)
            }
            DiodeFault::Short5V => {
                if self.boost_5v_on {
                    // Off-by-one 5V-to-G5 header miswire: once M5PM1 enables the 5 V rail,
                    // GPIO5 is forced to the ESD clamp (~3.6 V) even against GPIO_PULLDOWN_ONLY.
                    3.6
                } else if let Some(high) = self.drive {
                    if high { pad.vdd_v } else { 0.0 }
                } else if self.pull_up {
                    if self.pull { pad.vdd_v * 0.5 } else { pad.vdd_v }
                } else {
                    0.0
                }
            }
            DiodeFault::None => {
                if let Some(high) = self.drive {
                    self.integrate(cycle);
                    if self.timed {
                        self.voltage
                    } else if high {
                        (pad.vdd_v - base_ambient * 1e-6 * pad.driver_ohm()).max(0.0)
                    } else {
                        0.0
                    }
                } else if self.pull_up {
                    let (v_th, r_th_k) = if self.pull {
                        let denom = pad.r_pu_kohm + pad.r_pd_kohm;
                        (
                            pad.vdd_v * pad.r_pd_kohm / denom,
                            (pad.r_pu_kohm * pad.r_pd_kohm) / denom,
                        )
                    } else {
                        (pad.vdd_v, pad.r_pu_kohm)
                    };
                    pad_physics::solve_diode_node_v(
                        v_th,
                        r_th_k,
                        base_ambient,
                        pad.contact_ohm,
                        0.54,
                        0.036,
                        false,
                    )
                    .max(0.0)
                } else if !self.timed && self.pull {
                    0.0
                } else {
                    self.integrate(cycle);
                    self.voltage
                }
            }
        }
    }

    fn integrate(&mut self, cycle: u64) {
        if let Some((at, pull)) = self.pending_pull.filter(|(at, _)| *at <= cycle) {
            self.integrate_until(at);
            self.pull = pull;
            self.pending_pull = None;
        }
        self.integrate_until(cycle);
    }

    fn ambient_at(&self, at: u64) -> f64 {
        let base = match self.startup_ambient_ua {
            Some(ua) if at < self.startup_ambient_until => ua,
            _ => self
                .ambient_override_ua
                .unwrap_or_else(|| self.path.ambient_ua(at)),
        };
        let extra_pwm = if self.pwm_hz > 0.0 && self.pwm_ua > 0.0 {
            let t = at as f64 / 240_000_000.0;
            let duty = self.pwm_duty.clamp(0.05, 0.95);
            if (t * self.pwm_hz).fract() < duty { self.pwm_ua } else { 0.0 }
        } else {
            0.0
        };
        base + extra_pwm
    }

    fn integrate_until(&mut self, cycle: u64) {
        let pull = self.pull;
        if cycle <= self.pad_time {
            return;
        }
        let pad = self.effective_pad();
        let nominal_light = self.effective_light_ua();
        while self
            .incoming
            .front()
            .is_some_and(|p| p.off <= self.pad_time)
        {
            if let Some(p) = self.incoming.pop_front() {
                self.last_pulse_off = Some(self.last_pulse_off.map_or(p.off, |prev| prev.max(p.off)));
                self.last_pulse_ua = if p.is_self {
                    2000.0
                } else {
                    nominal_light * p.scale
                };
                self.last_pulse_is_940nm = p.is_self || p.is_940nm;
            }
        }
        if let Some(high) = self.drive {
            let base_ambient = self.ambient_at(self.pad_time);
            let active_pulse = self
                .incoming
                .iter()
                .find(|p| p.on < cycle && p.off > self.pad_time)
                .map_or(0.0, |p| {
                    if p.is_self { 2000.0 } else { nominal_light * p.scale }
                });
            self.voltage = pad_physics::recharge_pad_voltage(
                &pad,
                self.voltage,
                (cycle - self.pad_time) as f64,
                base_ambient + active_pulse,
                pad.vdd_v,
                high,
            );
        } else {
            let light = if self.hand_wobble {
                // Smoothly sweep distance/alignment between 5 uA and 500 uA on a 250 ms period.
                let phase = (self.pad_time as f64 / (250_000.0 * CYCLES_PER_US as f64))
                    * std::f64::consts::TAU;
                5.0 * 100.0_f64.powf(0.5 * (1.0 + phase.sin()))
            } else if self.approach_ms > 0 {
                // The approach starts at the receiver's signal floor (4 uA, the
                // requirements' IrDA low-power minimum at 5 cm): below it no
                // decoder is held to anything.
                if self.sent.is_empty() {
                    APPROACH_FLOOR_UA
                } else {
                    let start_at = *self.approach_started.get_or_insert(self.pad_time);
                    let span = self.approach_ms as f64 * 1000.0 * CYCLES_PER_US as f64;
                    let frac = (self.pad_time.saturating_sub(start_at) as f64 / span).clamp(0.0, 1.0);
                    APPROACH_FLOOR_UA + frac * (nominal_light - APPROACH_FLOOR_UA)
                }
            } else {
                nominal_light
            };
            let (tail_share, tail_cycles) = if (self.hand_wobble && light >= 100.0)
                || (self.self_echo && self.last_pulse_ua >= 1000.0)
            {
                (0.17, 300.0)
            } else {
                let (s, c) = self.path.recovery_tail();
                if s > 0.0 { (s, c) } else { (0.04, 260.0) }
            };
            let (tail2_share, tail2_cycles) = if self.self_echo && self.last_pulse_ua >= 1000.0 {
                (0.05, 3000.0)
            } else if self.last_pulse_is_940nm && self.last_pulse_ua >= 100.0 {
                (0.04, 2400.0)
            } else if self.last_pulse_is_940nm {
                (0.025, 1800.0)
            } else if self.hand_wobble && light >= 100.0 {
                (0.04, 1800.0)
            } else {
                let (s, c) = self.path.slow_diffusion_tail();
                if s > 0.0 { (s, c) } else if self.voltage < 0.8 { (0.025, 1400.0) } else { (0.0, 0.0) }
            };
            let mut start = self.pad_time;
            let base_ambient = self.ambient_at(start);
            let ambient = base_ambient
                + if self.stress_seed != 0 {
                    0.4 * (1.0
                        + (start as f64 / 240_000_000.0 * std::f64::consts::TAU * 120.0
                            + f64::from(self.stress_seed))
                        .sin())
                } else {
                    0.0
                };
            let mut tail_off = self.last_pulse_off;
            let mut tail_peak = if self.last_pulse_ua > 0.0 {
                self.last_pulse_ua
            } else {
                light
            };
            let mut tail_is_940 = self.last_pulse_is_940nm;
            let discharge_gap =
                |voltage: f64, from: u64, to: u64, tail_off: Option<u64>, peak: f64| -> f64 {
                    if to <= from {
                        return voltage;
                    }
                    let Some(off) = tail_off.filter(|_| tail_share > 0.0 || tail2_share > 0.0)
                    else {
                        return pad_physics::step_pad_voltage(&pad, voltage, (to - from) as f64, ambient, pull);
                    };
                    let horizon = (tail_cycles * 10.0).max(tail2_cycles * 8.0);
                    if from.saturating_sub(off) as f64 > horizon {
                        return pad_physics::step_pad_voltage(&pad, voltage, (to - from) as f64, ambient, pull);
                    }
                    let mut v = voltage;
                    let mut cursor = from;
                    while cursor < to {
                        let step_end = to.min(cursor + 60);
                        let since = (cursor + (step_end - cursor) / 2).saturating_sub(off) as f64;
                        let mut tail = 0.0;
                        if tail_share > 0.0 && since <= tail_cycles * 10.0 {
                            tail += peak * tail_share * (-since / tail_cycles).exp();
                        }
                        if tail2_share > 0.0 && since <= tail2_cycles * 8.0 {
                            tail += peak * tail2_share * (-since / tail2_cycles).exp();
                        }
                        v = pad_physics::step_pad_voltage(
                            &pad,
                            v,
                            (step_end - cursor) as f64,
                            ambient + tail,
                            pull,
                        );
                        cursor = step_end;
                    }
                    v
                };
            for &p in self.incoming.iter().take_while(|p| p.on < cycle) {
                if start < p.on {
                    self.voltage = discharge_gap(self.voltage, start, p.on, tail_off, tail_peak);
                }
                let end = cycle.min(p.off);
                let lit_start = start.max(p.on);
                let pulse_ua = if p.is_self { 2000.0 } else { light * p.scale };
                if end > lit_start {
                    self.voltage = pad_physics::step_pad_voltage(
                        &pad,
                        self.voltage,
                        (end - lit_start) as f64,
                        ambient + pulse_ua,
                        pull,
                    );
                }
                if p.off <= cycle {
                    tail_off = Some(tail_off.map_or(p.off, |prev| prev.max(p.off)));
                    tail_peak = pulse_ua;
                    tail_is_940 = p.is_self || p.is_940nm;
                }
                start = end;
            }
            self.voltage = discharge_gap(self.voltage, start, cycle, tail_off, tail_peak);
            self.last_pulse_off = tail_off;
            self.last_pulse_ua = tail_peak;
            self.last_pulse_is_940nm = tail_is_940;
        }
        self.pad_time = cycle;
    }

    pub fn drive(&mut self, cycle: u64, value: Option<bool>) {
        self.note_waveform_activity();
        self.safe_high_until = 0;
        self.check_fault_drive_safety(cycle, value == Some(true));
        if value != self.drive {
            self.integrate(cycle);
            if self.drive.is_none() && value == Some(true) {
                self.pre_recharge_voltage = self.voltage;
            }
            self.drive = value;
        }
    }

    pub fn pin_high(&mut self, cycle: u64) -> bool {
        self.note_waveform_activity();
        let pad = self.effective_pad();
        let trip_eff = (pad.trip_v * (pad.vdd_v / 3.3) - 0.5 * pad.hyst_v).max(0.4);
        self.pad_voltage(cycle) > trip_eff
    }

    fn compute_safe_high_until(&self, cycle: u64, trip_v: f64) -> u64 {
        let margin_v = self.voltage - (trip_v + 0.05);
        if margin_v <= 0.0 {
            return 0;
        }
        // Never skip across an active optical pulse.
        if self.incoming.front().is_some_and(|p| p.on <= cycle && cycle < p.off) {
            return 0;
        }
        let pad = self.effective_pad();
        let path_amb_max = self.ambient_override_ua.unwrap_or(match self.path {
            PathModel::Daylight => 172.0,
            PathModel::Bright => 26.0,
            PathModel::LampRoom => 4.5,
            PathModel::Weak | PathModel::WeakLowTrip => 2.0,
            _ => 1.5,
        });
        let mut i_max = path_amb_max;
        if let Some(ua) = self.startup_ambient_ua {
            if cycle < self.startup_ambient_until && ua > i_max {
                i_max = ua;
            }
        }
        if self.pwm_hz > 0.0 && self.pwm_ua > 0.0 {
            i_max += self.pwm_ua;
        }
        if self.stress_seed != 0 {
            i_max += 0.8;
        }
        if let Some(off) = self.last_pulse_off {
            if cycle.saturating_sub(off) < 30_000 {
                let peak = self.last_pulse_ua.max(self.effective_light_ua()).max(500.0);
                i_max += peak * 0.22;
            }
        }
        if self.pull {
            i_max += if pad.nmos_pulldown {
                3300.0 / (pad.r_pd_kohm * 1.15)
            } else {
                self.voltage.max(0.0) * 1000.0 / pad.r_pd_kohm
            };
        }
        let c_min = if pad.nonlinear_cap && self.voltage > 3.3 {
            pad.effective_cap_pf(self.voltage)
        } else {
            pad.capacitance_pf.max(5.0)
        };
        let safe_ns = margin_v * c_min * 1000.0 / i_max.max(0.1);
        let mut safe_cyc = (safe_ns * (CYCLES_PER_US as f64 / 1000.0)).floor() as u64;
        if let Some((at, _)) = self.pending_pull {
            safe_cyc = safe_cyc.min(at.saturating_sub(cycle));
        }
        if let Some(p) = self.incoming.front() {
            safe_cyc = safe_cyc.min(p.on.saturating_sub(cycle));
        }
        if self.startup_ambient_ua.is_some() && cycle < self.startup_ambient_until {
            safe_cyc = safe_cyc.min(self.startup_ambient_until.saturating_sub(cycle));
        }
        if self.pwm_hz > 0.0 && self.pwm_ua > 0.0 {
            safe_cyc = safe_cyc.min(120);
        }
        if safe_cyc > 2 {
            cycle + safe_cyc
        } else {
            0
        }
    }

    /// End of the stretch in which [`Self::high`] answers from its proven-high fast path
    /// (0 when that path does not apply at `cycle`).
    pub fn fast_high_until(&self, cycle: u64) -> u64 {
        if self.timed
            && self.diode_fault == DiodeFault::None
            && !self.pull_up
            && self.drive.is_none()
            && (!self.sent.is_empty() || self.incoming.is_empty())
            && cycle < self.safe_high_until
        {
            self.safe_high_until
        } else {
            0
        }
    }

    /// Fast-path reads up to `last` happened without being individually evaluated.
    pub fn note_fast_reads(&mut self, last: u64) {
        self.note_waveform_activity();
        self.last_sample_cycle = last;
    }

    pub fn high(&mut self, cycle: u64, _pull: bool) -> bool {
        self.note_waveform_activity();
        if self.timed
            && self.diode_fault == DiodeFault::None
            && !self.pull_up
            && self.drive.is_none()
            && (!self.sent.is_empty() || self.incoming.is_empty())
            && cycle < self.safe_high_until
        {
            self.last_sample_cycle = cycle;
            return true;
        }
        let pad = self.effective_pad();
        let trip_v = (pad.trip_v * (pad.vdd_v / 3.3) - 0.5 * pad.hyst_v).max(0.4);
        if !self.timed
            || self.diode_fault != DiodeFault::None
            || self.pull_up
            || self.drive.is_some()
        {
            self.safe_high_until = 0;
            return self.pad_voltage(cycle) > trip_v;
        }
        self.last_sample_cycle = cycle;
        self.integrate(cycle);
        if self.sent.is_empty()
            && self
                .incoming
                .iter()
                .any(|p| p.on <= cycle && cycle < p.off)
        {
            self.startup_light_samples += 1;
        }
        // Symmetric analytical noise bounds from pad_physics::bipolar_stress_noise_v:
        // input_noise in [-0.0340, +0.0340] V (includes negative early-crossing PFM spikes!).
        // The stress noise follows a fixed schedule; its bound at this cycle is exact.
        let (bound, _) = pad_physics::stress_noise_regime(cycle, self.stress_seed, self.last_tx_end);
        if self.voltage > trip_v + bound {
            if !self.sent.is_empty() || self.incoming.is_empty() {
                self.safe_high_until = self.compute_safe_high_until(cycle, trip_v);
            }
            return true;
        }
        self.safe_high_until = 0;
        if self.voltage < trip_v - bound {
            return false;
        }
        let input_noise =
            pad_physics::bipolar_stress_noise_v(cycle, self.stress_seed, self.last_tx_end);
        self.voltage + input_noise > trip_v
    }

    fn push_pulse(&mut self, on: u64, off: u64) {
        self.push_pulse_full(on, off, 1.0, false, false);
    }

    fn push_pulse_full(&mut self, on: u64, off: u64, scale: f64, is_self: bool, is_940nm: bool) {
        self.safe_high_until = 0;
        if let Some(path) = std::env::var_os("STICK_PULSE_LOG") {
            use std::io::Write;
            if let Ok(mut file) = fs::OpenOptions::new().create(true).append(true).open(path) {
                let _ = writeln!(file, "{on} {off} {scale:.4} {} {}", u8::from(is_self), u8::from(is_940nm));
            }
        }
        let pulse = IncomingPulse { on, off, scale, is_self, is_940nm };
        if self
            .incoming
            .back()
            .is_none_or(|last| last.on <= on)
        {
            self.incoming.push_back(pulse);
        } else {
            let pos = self
                .incoming
                .partition_point(|existing| existing.on <= on);
            self.incoming.insert(pos, pulse);
        }
    }

    /// One byte the upstream walker began sending at `at`, as the rig reaches `now`.
    /// Bytes that follow one another back to back make one frame in `replies`.
    fn upstream_emit(&mut self, at: u64, byte: u8, now: u64) {
        let bit_cycles = self.effective_bit_cycles();
        let byte_cycles = (10.0 * bit_cycles).round() as u64;
        if at + OPTICAL_CHANNEL_LATENCY < now {
            // Begun while the walker waited out a Stick frame: it collided with it.
            self.upstream_collisions += 1;
            if std::env::var_os("STICK_UPSTREAM_LOG").is_some() {
                eprintln!("UW lost {at} {byte:02x} now {now}");
            }
            return;
        }
        let at = at + OPTICAL_CHANNEL_LATENCY;
        if std::env::var_os("STICK_UPSTREAM_LOG").is_some() {
            eprintln!("UW tx {at} {byte:02x}");
        }
        let follows = self.last_reply_end.is_some_and(|end| at.abs_diff(end) < byte_cycles / 10)
            && !self.upstream_frame.is_empty();
        if !follows && !self.upstream_frame.is_empty() {
            let frame = std::mem::take(&mut self.upstream_frame);
            self.replies.push((self.upstream_frame_at, frame));
        }
        if self.upstream_frame.is_empty() {
            self.upstream_frame_at = at;
        }
        self.upstream_frame.push(byte);
        let serial = 0x200u16 | (u16::from(byte) << 1);
        for bit in 0..10 {
            if serial & (1 << bit) == 0 {
                self.rng ^= self.rng << 13;
                self.rng ^= self.rng >> 17;
                self.rng ^= self.rng << 5;
                let offset = (f64::from(bit) * bit_cycles).round() as i64;
                let jitter = i64::from(self.rng % 49) - 24;
                let start = at.saturating_add_signed(offset + jitter);
                self.push_pulse_full(start, start + self.path.pulse_cycles(), 1.0, false, false);
            }
        }
        self.last_reply_end = Some(at + byte_cycles);
    }

    pub fn illuminate(&mut self, frame: &[u8], at: u64) {
        if self.lose_shutdown && frame.first() == Some(&(0xf4 ^ 0xaa)) {
            self.lost_shutdown = true;
            return;
        }
        let mut drop = self.drop_frame_pulse == Some(self.replies.len());
        let bit_cycles = self.effective_bit_cycles();
        let cr2032_droop = self.peer.as_ref().is_some_and(|p| p.is_retail_walker()) && frame.len() >= 16;
        let denom = frame.len().saturating_sub(1).max(1) as f64;
        let mut byte_at = at;
        for (index, &byte) in frame.iter().enumerate() {
            // Retail CR2032 coin-cell ESR + 100 uF decoupling droop across multi-byte frames.
            let scale = if cr2032_droop {
                1.0 - self.cr2032_droop_frac * (index as f64 / denom)
            } else {
                1.0
            };
            let serial = 0x200u16 | (u16::from(byte) << 1);
            for bit in 0..10 {
                if serial & (1 << bit) == 0 {
                    if drop && bit != 0 {
                        drop = false;
                        self.dropped_pulse = true;
                        continue;
                    }
                    self.rng ^= self.rng << 13;
                    self.rng ^= self.rng >> 17;
                    self.rng ^= self.rng << 5;
                    let offset = (bit as f64 * bit_cycles).round() as i64;
                    let jitter = i64::from(self.rng % 49) - 24;
                    let start = byte_at.saturating_add_signed(offset + jitter);
                    self.push_pulse_full(start, start + self.path.pulse_cycles(), scale, false, false);
                }
            }
            let gap_cycles = if self.inter_byte_gap_us > 0 && index + 1 < frame.len() {
                self.rng ^= self.rng << 13;
                self.rng ^= self.rng >> 17;
                self.rng ^= self.rng << 5;
                let frac = 25 + u64::from(self.rng % 76);
                self.inter_byte_gap_us * CYCLES_PER_US * frac / 100
            } else {
                0
            };
            byte_at += (10.0 * bit_cycles).round() as u64 + gap_cycles;
        }
    }

    pub fn forward_symbol(&mut self, mut start: u64, word: u32, tick: u32) {
        if self.upstream.is_some() && self.upstream_frame_start.is_none() {
            self.upstream_frame_start = Some(start);
        }
        let stretch = self.tx_stretch_cycles;
        if self.self_echo {
            let mut local_start = start;
            for half in [word & 0xffff, word >> 16] {
                let end = local_start + u64::from((half & 0x7fff) * tick);
                if half & 0x8000 != 0 {
                    let optical_end = (end as i64 + stretch).max(local_start as i64 + 120) as u64;
                    self.push_pulse_full(local_start, optical_end, 1.0, true, true);
                }
                local_start = end;
            }
        }
        let Some(remote) = self.remote.as_ref().and_then(Weak::upgrade) else {
            return;
        };
        let mut remote = remote.borrow_mut();
        // The channel latency keeps pulses causal: the receiving Stick may run up to one
        // 240-cycle grid slice ahead, and a transmit event reaches the optics up to a few
        // dozen cycles after it starts. 2 us is invisible to the protocol and the decoder.
        // Pulse widths and spacing come directly from the transmitting RMT,
        // plus any configured optical turn-off stretch (always 940 nm IR928-6C).
        start += OPTICAL_CHANNEL_LATENCY;
        for half in [word & 0xffff, word >> 16] {
            let end = start + u64::from((half & 0x7fff) * tick);
            if half & 0x8000 != 0 {
                assert!(
                    start >= remote.pad_time,
                    "Optical event at {start} arrived after receiver sample {}",
                    remote.pad_time
                );
                if let Some(tx_end) = remote.last_tx_end {
                    let is_packet_turn = remote.sent.last().is_some_and(|w| w.len() >= 8);
                    if is_packet_turn && start > tx_end && start - tx_end < 50_000 * CYCLES_PER_US {
                        let gap_us = (start - tx_end) / CYCLES_PER_US;
                        remote.min_turnaround_us =
                            Some(remote.min_turnaround_us.map_or(gap_us, |prev| prev.min(gap_us)));
                    }
                    remote.last_tx_end = None;
                }
                let optical_end = (end as i64 + stretch).max(start as i64 + 120) as u64;
                remote.push_pulse_full(start, optical_end, 1.0, false, true);
            }
            start = end;
        }
    }

    /// H8/38606 SCI3 16x IrDA SIR oversampler + ROHM RPM841-H16 / NTR-031 TIA front-end.
    /// Converts the transmitted RMT symbol stream into continuous optical pulses (including
    /// Everlight IR928-6C envelope narrowing/overdrive stretch), applies TIA minimum-width
    /// and overdrive saturation physics, and samples the resulting IrRXD waveform on an
    /// asynchronous 16x UART clock with real peer resonator drift and random initial phase.
    fn sci3_receive_frame(
        &self,
        ended: u64,
        words: &[u32],
        tick: u32,
        is_retail_walker: bool,
    ) -> Result<Vec<u8>, ()> {
        // Provenance: IrDA SIR 1.1 pulse width is 1.41..2.23 us (338..535 cyc @ 240 MHz;
        // nominal 3/16 bit = 1.625 us = 390 cyc = 130 ticks @ 80 MHz).
        // ROHM RPM841-H16 datasheet specifies 4-8 uW/cm^2..500 mW/cm^2 dynamic range at
        // standard 1.63 us pulses; H8/38606 SCI3 16x oversampler requires >= 1/16 bit
        // (~130 cyc) post-TIA and rejects severe saturation stretch bleeding past ~2.4 us.
        // Inferred envelope shifts (bounded conservative estimates, not datasheet cliffs):
        // weak optical drive narrows effective comparator pulse slightly (-30 cyc = -125 ns);
        // close-range bright overdrive widens modestly (+48 cyc = +200 ns, keeping nominal
        // 130-tick pulses cleanly inside spec while allowing explicit tx_stretch_cycles tests).
        let envelope_delta_cycles: i64 = match self.path {
            PathModel::Weak | PathModel::WeakLowTrip => -30,
            PathModel::Bright => 48,
            PathModel::Daylight => 24,
            _ => 0,
        };
        // Supply-rail voltage shifts IR928-6C forward drive current: sagging USB (~4.45 V)
        // narrows effective optical width slightly; hot 5.25 V rail stretches turn-off.
        let rail_delta_cycles: i64 = ((i64::from(self.last_rail_mv) - 5000) * 32) / 500;
        let min_tia = if is_retail_walker { 305.0 } else { 250.0 };
        let max_tia_overload = if is_retail_walker { 580.0 } else { 620.0 };

        let mut pulses: Vec<(f64, f64)> = Vec::new();
        let mut cursor = 0.0_f64;
        let mut zero_run: i64 = 0;
        for &word in words {
            let first = f64::from((word & 0x7fff) * tick);
            let second = f64::from(((word >> 16) & 0x7fff) * tick);
            let high = word & 0x8000 != 0;
            if high {
                // Consecutive 0-bit bursts (e.g. wire 0x00) accumulate modest LED/TIA
                // turn-off tail stretch under strong close-range overdrive or explicit stretch.
                let density_stretch = if matches!(self.path, PathModel::Bright) || self.tx_stretch_cycles > 0 {
                    zero_run.min(8) * 4
                } else {
                    0
                };
                zero_run += 1;
                let raw_opt = (first as i64
                    + envelope_delta_cycles
                    + rail_delta_cycles
                    + self.tx_stretch_cycles
                    + density_stretch)
                    .max(0) as f64;
                if raw_opt >= min_tia {
                    // Past TIA overload (> 2.42 us, above IrDA SIR's 2.23 us legal ceiling),
                    // AC-coupled saturation holds the comparator low past the H8's 15-clock
                    // stretcher so it re-triggers into the next bit cell.
                    let shaped = if raw_opt > max_tia_overload {
                        raw_opt + (raw_opt - max_tia_overload) * 50.0
                    } else {
                        raw_opt
                    };
                    pulses.push((cursor, cursor + shaped));
                }
            } else {
                zero_run = 0;
            }
            cursor += first + second;
        }
        let total_cycles = cursor;
        if pulses.is_empty() {
            return Err(());
        }

        // Peer SCI3 16x clock (~1.8432 MHz, drifted by peer ceramic resonator skew)
        // with asynchronous per-frame sub-clock phase.
        let clk16 = self.effective_bit_cycles() / 16.0;
        let phase_hash = ended
            .wrapping_mul(0x9e37_79b9_7f4a_7c15)
            ^ (self.sent.len() as u64).wrapping_mul(0xbf58_476d_1ce4_e5b9);
        let phase = ((phase_hash % 1000) as f64 / 1000.0) * clk16;

        let max_tick = ((total_cycles + 24.0 * clk16) / clk16).ceil() as usize;
        // Model the H8/38606 IrDA RX demodulator (IrCR.IrE=1) sitting ahead of SCI3:
        // a >= 2-clock LOW pulse on IrRXD triggers a 14-clock pulse stretcher (15 clocks
        // from the falling edge) onto internal RXD; overloaded pulses that remain LOW
        // after the stretcher expires re-trigger it into the next bit cell.
        let mut rxd_low = vec![false; max_tick];
        let mut p_idx = 0usize;
        let mut low_run = 0u8;
        let mut stretch_rem = 0u8;
        for (k, slot) in rxd_low.iter_mut().enumerate() {
            let t = phase + k as f64 * clk16;
            while p_idx < pulses.len() && pulses[p_idx].1 <= t {
                p_idx += 1;
            }
            let ir_low = p_idx < pulses.len() && pulses[p_idx].0 <= t && t < pulses[p_idx].1;
            if stretch_rem > 0 {
                *slot = true;
                stretch_rem -= 1;
                low_run = if ir_low { low_run.saturating_add(1) } else { 0 };
            } else if ir_low {
                low_run = low_run.saturating_add(1);
                if low_run >= 2 {
                    *slot = true;
                    stretch_rem = 13; // 14 ticks total including this tick (15 from falling edge)
                }
            } else {
                low_run = 0;
            }
        }

        // Standard H8/38606 SCI3 16x UART center-sampling on internal RXD.
        let mut decoded = Vec::with_capacity(words.len() / 10);
        let mut k = 0usize;
        while k < max_tick {
            if !rxd_low[k] {
                k += 1;
                continue;
            }
            let k0 = k;
            let stop_sample = k0 + 7 + 9 * 16;
            if stop_sample >= max_tick {
                return Err(());
            }
            // Verify start bit is still LOW at bit center.
            if !rxd_low[k0 + 7] {
                k += 1;
                continue;
            }
            let mut byte_val = 0u8;
            for bit in 1..=8usize {
                if !rxd_low[k0 + 7 + bit * 16] {
                    byte_val |= 1u8 << (bit - 1);
                }
            }
            // Stop bit must be HIGH at bit center (no overdrive bleed or severe baud slip).
            if rxd_low[stop_sample] {
                return Err(());
            }
            decoded.push(byte_val);
            // Re-arm start-bit falling-edge detector right after stop-bit center.
            k = stop_sample + 1;
        }
        Ok(decoded)
    }

    pub fn transmit(&mut self, ended: u64, words: &[u32], tick: u32) {
        let upstream_frame_start = self.upstream_frame_start.take();
        let (characters, tail) = words.as_chunks::<10>();
        if characters.is_empty() || !tail.is_empty() {
            self.missed = Some(format!("RMT emitted {} symbols", words.len()));
            return;
        }
        let is_retail_walker =
            self.peer.as_ref().is_some_and(|p| p.is_retail_walker()) || self.upstream.is_some();
        let has_external_peer = self.peer.is_some() || self.upstream.is_some();
        let mut wire = Vec::new();
        let mut observed_width_ticks: Option<u16> = None;
        for char_bits in characters {
            let mut serial = 0u16;
            for (bit, &word) in char_bits.iter().enumerate() {
                let first = word & 0x7fff;
                let second = (word >> 16) & 0x7fff;
                let period = f64::from((first + second) * tick);
                let high = word & 0x8000 != 0;
                if (period - CYCLES_PER_BIT).abs() > 9.0
                    || word & 0x8000_0000 != 0
                    || (high && !(180..=480).contains(&(first * tick)))
                {
                    self.missed = Some(format!("Invalid RMT symbol {word:08x}, tick {tick}"));
                    return;
                }
                if high {
                    observed_width_ticks = Some(first as u16);
                }
                if !high {
                    serial |= 1 << bit;
                }
            }
            if serial & 0x201 != 0x200 {
                self.missed = Some("SIR framing".into());
                return;
            }
            wire.push((serial >> 1) as u8);
        }
        if let Some(ticks) = observed_width_ticks {
            self.last_tx_width_ticks = Some(ticks);
        }
        if wire.len() > 1 && !valid_packet(&wire) {
            self.missed = Some("Invalid walker packet checksum".into());
            return;
        }
        if has_external_peer {
            match self.sci3_receive_frame(ended, words, tick, is_retail_walker) {
                Ok(rx_wire) if rx_wire == wire => {}
                _ => {
                    // A real ROHM RPM841-H16 + H8/38606 SCI3 16x oversampler drops or
                    // framing-errors pulses outside its optical/clock envelope, forcing
                    // adaptive TX width discovery to lock on.
                    self.peer_width_rejects += 1;
                    self.sent.push(wire);
                    self.last_tx_end = Some(ended);
                    return;
                }
            }
        }
        if has_external_peer && wire.len() >= 8 {
            let tx_duration = (characters.len() as f64 * 10.0 * CYCLES_PER_BIT) as u64;
            let tx_start = ended.saturating_sub(tx_duration);
            if let Some(reply_end) = self.last_reply_end {
                if tx_start > reply_end && tx_start - reply_end < 50_000 * CYCLES_PER_US {
                    let gap_us = (tx_start - reply_end) / CYCLES_PER_US;
                    self.min_turnaround_us =
                        Some(self.min_turnaround_us.map_or(gap_us, |prev| prev.min(gap_us)));
                    // ROHM RPM841-H16 AGC recovery blind time (~50 us after own TX).
                    if gap_us < 50 {
                        self.peer_agc_rejects += 1;
                        self.sent.push(wire);
                        self.last_tx_end = Some(ended);
                        return;
                    }
                }
            }
        }
        if self.startup_interference {
            // The unpaired sender behind the hot-start traffic falls silent
            // before the Walker's first probe: drop any byte it had not
            // finished by then, so no fragment of it reaches the reply.
            let byte = (10.0 * self.path.bit_cycles()) as u64;
            let started = ended.saturating_sub((characters.len() as f64 * 10.0 * CYCLES_PER_BIT) as u64);
            self.incoming.retain(|p| p.on + byte <= started);
            self.startup_interference = false;
        }
        self.sent.push(wire.clone());
        self.last_tx_end = Some(ended);
        if self.remote.is_some() {
            return;
        }
        if wire.len() >= 8 && self.upstream.is_none() {
            if let Some((started, request)) = self.replies.last() {
                if request.len() >= 8 && ended.saturating_sub(*started) > 100_000 * CYCLES_PER_US {
                    self.missed = Some("Reply exceeded the cartridge's 100 ms timeout".into());
                    return;
                }
            }
        }
        if self.lose_commit_reply && matches!(wire[0] ^ 0xaa, 0x38 | 0x50 | 0x5a) {
            self.lost_reply = true;
            return;
        }
        if ended < self.aligned_after {
            if wire == [0xfc ^ 0xaa] { self.missed_probes += 1; }
            return;
        }
        if self.drop_ir_ack_once
            && !self.dropped_ir_ack
            && is_retail_walker
            && wire.len() == 8
            && wire[0] == (0xf8 ^ 0xaa)
        {
            // Simulate a weak-link loss of the Stick's 8-byte IR_ACK (cmd 0xF8) so the
            // retail peer times out and exercises IR_ACK retry recovery.
            self.dropped_ir_ack = true;
            return;
        }
        if let Some(walker) = &mut self.upstream {
            // Each character reaches the walker's SCI3 at its stop bit's centre,
            // timed from the Stick's own symbols.
            let tx_duration: u64 = words.iter().map(|w| u64::from(((w & 0x7fff) + ((w >> 16) & 0x7fff)) * tick)).sum();
            let mut cursor = upstream_frame_start.unwrap_or(ended.saturating_sub(tx_duration)) + OPTICAL_CHANNEL_LATENCY;
            for (character, &byte) in characters.iter().zip(&wire) {
                let mut stop = cursor;
                for (bit, &word) in character.iter().enumerate() {
                    let period = u64::from(((word & 0x7fff) + ((word >> 16) & 0x7fff)) * tick);
                    if bit == 9 {
                        stop = cursor + period / 2;
                    }
                    cursor += period;
                }
                if std::env::var_os("STICK_UPSTREAM_LOG").is_some() {
                    eprintln!("UW rx {stop} {byte:02x}");
                }
                if let Err(error) = walker.receive(stop, byte) {
                    self.missed = Some(error);
                }
            }
            return;
        }
        let bit_cycles = self.effective_bit_cycles();
        if let Some(peer) = &mut self.peer {
            match peer.receive(ended / CYCLES_PER_US, &wire) {
                Ok(replies) => {
                    // Vary the start phase over one microsecond between replies.
                    let phase = (self.replies.len() as u64 * 73) % CYCLES_PER_US;
                    let turnaround = if peer.is_retail_walker() {
                        peer.reply_delay_us()
                    } else if self.ds_vblank_jitter {
                        // DS NTR-031 AUXSPI / VBlank polling jitter spanning 140 us..34 ms
                        // plus frame-proportional 1-2 MHz AUXSPI serialization latency (~6 us/byte).
                        const JITTER_US: [u64; 8] = [140, 1_200, 16_500, 24_000, 34_000, 380, 12_000, 28_000];
                        JITTER_US[self.replies.len() & 7] + (wire.len() as u64) * 6
                    } else if std::env::var_os("STICK_FAST_REPLY").is_some() {
                        140
                    } else {
                        380
                    };
                    let mut at = ended + turnaround * CYCLES_PER_US + phase;
                    for reply in replies {
                        let duration = (reply.len() as f64 * 10.0 * bit_cycles) as u64;
                        if matches!(reply[0] ^ 0xaa, 0x38 | 0x4e | 0x5a) {
                            self.commit_received = true;
                            if self.corrupt_before_commit && !self.injected_corrupt_commit {
                                self.injected_corrupt_commit = true;
                                // Inject a framing-corrupt 2-pulse burst ~400 us before the commit
                                // packet (past the 4-tick frame gap) to ensure damaged bursts
                                // never swallow the commit command.
                                let glitch_at = at;
                                let p = self.path.pulse_cycles();
                                self.push_pulse(glitch_at, glitch_at + p);
                                self.push_pulse(glitch_at + 1100, glitch_at + 1100 + p);
                                at += 450 * CYCLES_PER_US;
                            }
                        }
                        self.illuminate(&reply, at);
                        self.last_reply_end = Some(at + duration);
                        self.replies.push((at, reply));
                        at += duration + 380 * CYCLES_PER_US;
                    }
                }
                Err(error) => self.missed = Some(error.to_string()),
            }
            return;
        }
        let Some(turn) = self.turns.front() else {
            return;
        };
        let command = wire[0] ^ 0xaa;
        let expected = turn.walker[0] ^ 0xaa;
        if command != expected || wire.len() != turn.walker.len() {
            self.missed = Some(format!(
                "Turn {} expected {:02x}/{} bytes, saw {:02x}/{} bytes",
                self.exchanges,
                expected,
                turn.walker.len(),
                command,
                wire.len()
            ));
            return;
        }
        let turn = self.turns.pop_front().unwrap();
        self.exchanges += 1;
        let mut reply: Vec<u8> = turn.console.iter().map(|byte| byte ^ 0xaa).collect();
        // Rebase captured packets onto the live exchange's randomly generated token.
        if command == 0xf8 {
            let local: [u8; 4] = wire[4..8].try_into().unwrap();
            self.session_token = Some(std::array::from_fn(|i| {
                local[i] ^ 0xaa ^ response_token()[i]
            }));
        }
        if reply.len() >= 8 {
            if reply[0] == 0xfa {
                reply[4..8].copy_from_slice(&response_token());
            } else if let Some(token) = self.session_token {
                reply[4..8].copy_from_slice(&token);
            }
            reply[2..4].fill(0);
            let mut sum = 2 + reply
                .chunks(2)
                .map(|pair| u32::from(u16::from_be_bytes([pair[0], *pair.get(1).unwrap_or(&0)])))
                .sum::<u32>();
            sum = (sum >> 16) + (sum & 0xffff);
            sum = (sum >> 16) + (sum & 0xffff);
            reply[2..4].copy_from_slice(&(sum as u16).to_le_bytes());
        }
        let reply: Vec<_> = reply.into_iter().map(|byte| byte ^ 0xaa).collect();
        if matches!(reply[0] ^ 0xaa, 0x38 | 0x4e | 0x5a) {
            self.commit_received = true;
        }
        let start = ended + 380 * CYCLES_PER_US;
        self.replies.push((start, reply.clone()));
        self.illuminate(&reply, start);
    }

    pub fn remaining(&self) -> usize {
        self.turns.len()
    }
}

impl Default for Optics {
    fn default() -> Self {
        Self::new()
    }
}

fn response_token() -> [u8; 4] {
    [0x17, 0xb9, 0x5e, 0x15]
}

fn valid_packet(wire: &[u8]) -> bool {
    if wire.len() < 8 {
        return false;
    }
    let mut decoded: Vec<_> = wire.iter().map(|byte| byte ^ 0xaa).collect();
    let original = u16::from_le_bytes([decoded[2], decoded[3]]);
    decoded[2..4].fill(0);
    let sum = 2 + decoded
        .chunks(2)
        .map(|pair| u32::from(u16::from_be_bytes([pair[0], *pair.get(1).unwrap_or(&0)])))
        .sum::<u32>();
    let folded = (sum >> 16) + (sum & 0xffff);
    original == (folded + (folded >> 16)) as u16
}

#[cfg(test)]
mod tests {
    use super::*;

    fn encode_rmt(wire: &[u8], pulse_ticks: u32) -> Vec<u32> {
        let mut words = Vec::with_capacity(wire.len() * 10);
        let mut frac = 0u32;
        for &byte in wire {
            let serial = 0x200u16 | (u16::from(byte) << 1);
            for bit in 0..10 {
                let mut bit_ticks = 694u32;
                frac += 4;
                if frac >= 9 {
                    frac -= 9;
                    bit_ticks += 1;
                }
                if (serial & (1 << bit)) == 0 {
                    words.push(pulse_ticks | (1 << 15) | ((bit_ticks - pulse_ticks) << 16));
                } else {
                    let half = bit_ticks / 2;
                    words.push(half | ((bit_ticks - half) << 16));
                }
            }
        }
        words
    }

    #[test]
    fn sci3_decodes_full_frames_across_clock_skew_and_phases() {
        let payload: Vec<u8> = (0..136u8).map(|i| i.wrapping_mul(37) ^ 0xaa).collect();
        let words = encode_rmt(&payload, 130);
        for path in [
            PathModel::Nominal,
            PathModel::Weak,
            PathModel::SlowPad,
            PathModel::Bright,
            PathModel::Daylight,
        ] {
            let mut optics = Optics::new();
            optics.path = path;
            for phase_seed in 0..32u64 {
                let rx = optics
                    .sci3_receive_frame(phase_seed * 997 + 17, &words, 3, false)
                    .expect("valid SIR frame must decode across clock skew and phase");
                assert_eq!(rx, payload);
            }
        }
    }

    #[test]
    fn sci3_enforces_retail_tia_overload_and_min_width() {
        let payload = [0x56u8, 0xaa, 0x00, 0xff, 0x55, 0xa8, 0x71, 0xb0];
        let mut optics = Optics::new();
        optics.path = PathModel::Nominal;
        optics.tx_stretch_cycles = 220;
        // 130 ticks = 390 + 220 = 610 cycles > 580 retail TIA overload -> must reject.
        let nominal_words = encode_rmt(&payload, 130);
        assert_ne!(
            optics.sci3_receive_frame(12345, &nominal_words, 3, true).ok(),
            Some(payload.to_vec())
        );
        // Spec-legal narrower width (116 ticks = 348 + 220 = 568 <= 580) -> must decode cleanly.
        let rescue_words = encode_rmt(&payload, 116);
        assert_eq!(
            optics.sci3_receive_frame(12345, &rescue_words, 3, true),
            Ok(payload.to_vec())
        );
        // Sub-minimum width (90 ticks = 270 cycles < 305 retail TIA minimum) -> must reject.
        optics.tx_stretch_cycles = 0;
        let narrow_words = encode_rmt(&payload, 90);
        assert!(optics.sci3_receive_frame(12345, &narrow_words, 3, true).is_err());
    }

    #[test]
    fn sci3_bright_asymmetry_probe_passes_while_dense_zero_overloads() {
        // Under heavy close-range stretch, sparse 0xFC (wire 0x56, max zero_run=1)
        // stays below 580 cycles at 130 ticks while dense 0xAA (wire 0x00, 9 zero-bits)
        // exceeds 580 until a spec-legal 116-tick pulse restores margin.
        let mut optics = Optics::new();
        optics.path = PathModel::Bright;
        optics.tx_stretch_cycles = 140;
        let probe = [0xfcu8 ^ 0xaa];
        let dense = [0x00u8; 8];
        let probe_130 = encode_rmt(&probe, 130);
        let dense_130 = encode_rmt(&dense, 130);
        let dense_116 = encode_rmt(&dense, 116);
        assert_eq!(
            optics.sci3_receive_frame(12345, &probe_130, 3, true),
            Ok(probe.to_vec())
        );
        assert_ne!(
            optics.sci3_receive_frame(12345, &dense_130, 3, true).ok(),
            Some(dense.to_vec())
        );
        assert_eq!(
            optics.sci3_receive_frame(12345, &dense_116, 3, true),
            Ok(dense.to_vec())
        );
    }

    #[test]
    fn fast_poll_path_matches_exact_step_by_step_crossing() {
        for path in [
            PathModel::Nominal,
            PathModel::Weak,
            PathModel::WeakLowTrip,
            PathModel::HighTrip,
            PathModel::WidePad,
            PathModel::SlowPad,
            PathModel::SlowPadLowTrip,
            PathModel::LampRoom,
            PathModel::Bright,
            PathModel::Daylight,
        ] {
            for with_pulse in [false, true] {
                let mut fast = Optics::new();
                let mut exact = Optics::new();
                for o in [&mut fast, &mut exact] {
                    o.path = path;
                    o.timed = true;
                    o.stress_seed = 7;
                    o.sent.push(vec![0x56]);
                    o.last_tx_end = Some(100);
                    o.drive(0, Some(true));
                    o.drive(200, None);
                    o.set_pull(647, true);
                    if with_pulse {
                        o.push_pulse_full(310, 700, 1.0, false, false);
                    }
                }
                let mut fast_cross = None;
                let mut exact_cross = None;
                let mut c = 206u64;
                while c < 4000 && (fast_cross.is_none() || exact_cross.is_none()) {
                    if fast_cross.is_none() && !fast.high(c, c >= 647) {
                        fast_cross = Some(c);
                    }
                    if exact_cross.is_none() {
                        exact.safe_high_until = 0;
                        if !exact.high(c, c >= 647) {
                            exact_cross = Some(c);
                        }
                    }
                    c += 2;
                }
                assert_eq!(
                    fast_cross, exact_cross,
                    "crossing mismatch for with_pulse={with_pulse}"
                );
            }
        }
    }
}
