use crate::peer::Peer;
use std::cell::RefCell;
use std::collections::VecDeque;
use std::fs;
use std::path::Path;
use std::rc::Weak;

const CYCLES_PER_US: u64 = 240;
const CYCLES_PER_BIT: f64 = 240_000_000.0 / 115_200.0;
const CJ_LUT_MAX_V: f64 = 3.6;
const CJ_LUT_STEPS: usize = 512;
const CJ_LUT_INV_STEP: f64 = CJ_LUT_STEPS as f64 / CJ_LUT_MAX_V;

struct CjTable {
    cj_3v3: f64,
    lut: [f64; CJ_LUT_STEPS + 1],
}

fn cj_table() -> &'static CjTable {
    static TABLE: std::sync::OnceLock<CjTable> = std::sync::OnceLock::new();
    TABLE.get_or_init(|| {
        let mut lut = [0.0; CJ_LUT_STEPS + 1];
        for (i, slot) in lut.iter_mut().enumerate() {
            let v = (i as f64) * (CJ_LUT_MAX_V / CJ_LUT_STEPS as f64);
            *slot = 11.0 / (1.0 + v / 0.75).powf(0.42);
        }
        CjTable {
            cj_3v3: 11.0 / (1.0 + 3.3_f64 / 0.75).powf(0.42),
            lut,
        }
    })
}

#[inline(always)]
fn cj_at(table: &CjTable, v: f64) -> f64 {
    if v >= 0.0 {
        if v < CJ_LUT_MAX_V {
            let scaled = v * CJ_LUT_INV_STEP;
            let idx = scaled as usize;
            let frac = scaled - idx as f64;
            let a = table.lut[idx];
            a + (table.lut[idx + 1] - a) * frac
        } else {
            11.0 / (1.0 + v / 0.75).powf(0.42)
        }
    } else {
        11.0 + (-v / 0.48).min(1.0) * 20.0
    }
}
// The fitted nominal model uses 19 pF and 45 kΩ. The weak cases vary
// received current, pad trip level, and timing independently of the decoder.
#[derive(Clone, Copy)]
pub enum PathModel {
    Nominal,
    Weak,
    WeakLowTrip,
    HighTrip,
    WidePad,
    SlowPad,
    SlowPadLowTrip,
    PwmRoom,
    Bright,
    Daylight,
}

impl PathModel {
    fn capacitance_pf(self) -> f64 {
        match self {
            Self::SlowPadLowTrip => 55.0,
            Self::SlowPad => 50.0,
            Self::WidePad => 35.0,
            Self::PwmRoom => 25.0,
            _ => 19.0,
        }
    }

    fn resistance_kohm(self) -> f64 {
        match self {
            Self::SlowPadLowTrip => 85.0,
            Self::SlowPad => 80.0,
            Self::WidePad => 60.0,
            Self::PwmRoom => 50.0,
            _ => 45.0,
        }
    }

    fn discharge(
        self,
        voltage: f64,
        cycles: u64,
        current: f64,
        pull: bool,
        nonlinear: bool,
        nmos_pulldown: bool,
    ) -> f64 {
        let total_ns = cycles as f64 * (1000.0 / CYCLES_PER_US as f64);
        if total_ns <= 0.0 {
            return voltage;
        }
        let r_kohm = self.resistance_kohm();
        // Real ESP32-S3 internal pull-down is a weak long-channel NMOS (V_DSAT ~= 1.8 V)
        // saturating as a constant-current sink above 1.8 V and entering triode below 1.8 V.
        // Strong photocurrent forward-biases BPV10NF + ESD diode down to ~-0.48 V,
        // increasing junction + forward diffusion capacitance near and below 0 V.
        let v_sat = 1.8_f64;
        let i_sat_ua = 3300.0 / (r_kohm * 1.15);
        let tbl = cj_table();
        let cj_3v3 = tbl.cj_3v3;
        let cap_base = self.capacitance_pf();
        let step_ns = if pull { 10.0 } else { 40.0 };
        let steps = ((total_ns / step_ns).ceil() as usize).clamp(1, 256);
        let dt_ns = total_ns / steps as f64;
        let mut v = voltage;
        for _ in 0..steps {
            let cap_pf = if nonlinear {
                (cap_base - cj_3v3 + cj_at(tbl, v)).max(5.0)
            } else {
                cap_base
            };
            let i_pd_ua = if !pull || v <= 0.0 {
                0.0
            } else if nmos_pulldown {
                if v >= v_sat {
                    i_sat_ua
                } else {
                    let ratio = v / v_sat;
                    i_sat_ua * (2.0 * ratio - ratio * ratio)
                }
            } else {
                v * 1000.0 / r_kohm
            };
            let dv = (current + i_pd_ua) * dt_ns / (cap_pf * 1000.0);
            v = (v - dv).max(-0.48);
        }
        v
    }

    fn light_ua(self) -> f64 {
        match self {
            Self::Nominal | Self::PwmRoom => 28.5,
            Self::Weak | Self::WeakLowTrip => 3.5,
            Self::HighTrip | Self::WidePad | Self::SlowPad | Self::SlowPadLowTrip => 10.0,
            Self::Bright => 500.0,
            Self::Daylight => 80.0,
        }
    }

    fn trip_v(self) -> f64 {
        match self {
            Self::WeakLowTrip | Self::SlowPadLowTrip => 0.825,
            Self::HighTrip => 2.25,
            Self::Nominal
            | Self::Weak
            | Self::WidePad
            | Self::SlowPad
            | Self::PwmRoom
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
            Self::PwmRoom => {
                // 4 kHz PWM-dimmed room LED / monitor lighting (35% duty, 3.5 uA step).
                2.0 + if (t * 4_000.0).fract() < 0.35 { 3.5 } else { 0.0 }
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
                Self::Nominal | Self::PwmRoom => 1.00156,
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
    pub exchanges: usize,
    pub missed: Option<String>,
    pub timed: bool,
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
    pub coalesced_recharges: u64,
    pre_recharge_voltage: f64,
    last_tx_end: Option<u64>,
    last_reply_end: Option<u64>,
    last_pulse_off: Option<u64>,
    last_pulse_ua: f64,
    last_pulse_is_940nm: bool,
    safe_high_until: u64,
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
            exchanges: 0,
            missed: None,
            timed: false,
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
            coalesced_recharges: 0,
            pre_recharge_voltage: 3.3,
            last_tx_end: None,
            last_reply_end: None,
            last_pulse_off: None,
            last_pulse_ua: 0.0,
            last_pulse_is_940nm: false,
            safe_high_until: 0,
        }
    }

    pub fn coalesced_recharge(&mut self, cycle: u64) {
        self.safe_high_until = 0;
        self.coalesced_recharges += 1;
        // Posted APB write-FIFO coalescing under stall collapsed high-drive
        // hold from ~130 ns down to ~25 ns from pre_recharge_voltage.
        let r_drv = match self.drive_cap {
            0 => 320.0,
            1 => 140.0,
            2 => 75.0,
            _ => 40.0,
        } + self.contact_ohm;
        let cap_pf = if self.pre_recharge_voltage <= 0.0 {
            (self.path.capacitance_pf() + 18.0).max(10.0)
        } else {
            self.path.capacitance_pf()
        };
        let tau_ns = (r_drv * 1e-3 * cap_pf).max(0.5);
        self.voltage = 3.3 + (self.pre_recharge_voltage - 3.3) * (-25.0 / tau_ns).exp();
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
        // Real ESP32-S3 posted APB write latency quantized onto the 80 MHz
        // (3-CPU-cycle) APB clock domain, matching silicon's ~66-cycle inter-sample
        // blind overhead across the three posted pad writes per observation.
        let apb_base = 4 + ((3 - (cycle % 3)) % 3) as u32;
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

    pub fn set_pull(&mut self, cycle: u64, pull: bool) {
        self.safe_high_until = 0;
        self.pending_pull = Some((cycle, pull));
    }

    pub fn set_mux(&mut self, cycle: u64, mux: u32) {
        self.safe_high_until = 0;
        self.pull_up = (mux & (1 << 8)) != 0;
        self.drive_cap = ((mux >> 10) & 3) as u8;
        if !self.timed {
            self.pull = (mux & (1 << 7)) != 0;
            self.pending_pull = None;
            self.pad_time = self.pad_time.max(cycle);
        }
    }

    pub fn pad_voltage(&mut self, cycle: u64) -> f64 {
        self.safe_high_until = 0;
        if let Some((at, pull)) = self.pending_pull.filter(|(at, _)| *at <= cycle) {
            self.pull = pull;
            self.pending_pull = None;
            self.pad_time = self.pad_time.max(at);
        }
        let base_ambient = match self.startup_ambient_ua {
            Some(ua) if cycle < self.startup_ambient_until => ua,
            _ => self.path.ambient_ua(cycle),
        };
        match self.diode_fault {
            DiodeFault::ShortGnd => {
                if self.drive == Some(true) && self.drive_cap > 0 {
                    self.strong_drive_into_fault = true;
                }
                0.02
            }
            DiodeFault::Reversed => {
                if self.drive == Some(true) {
                    if self.drive_cap > 0 {
                        self.strong_drive_into_fault = true;
                    }
                    0.78
                } else if self.pull_up && !self.pull {
                    0.58
                } else if self.pull_up && self.pull {
                    0.565
                } else if self.pull {
                    // Forward-biased reversed BPV10NF under ambient light across ~45-80 kOhm
                    // internal pull-down: dark ~10 mV, indoor room light ~135-180 mV, bright ~380 mV.
                    if base_ambient >= 20.0 {
                        0.38
                    } else if base_ambient >= 1.0 {
                        (base_ambient * 0.095).clamp(0.12, 0.38)
                    } else {
                        0.01
                    }
                } else if base_ambient >= 20.0 {
                    0.42
                } else if base_ambient >= 1.0 {
                    (base_ambient * 0.14).clamp(0.18, 0.42)
                } else {
                    0.0
                }
            }
            DiodeFault::Short5V => {
                if self.boost_5v_on {
                    // Off-by-one 5V-to-G5 header miswire: once M5PM1 enables the 5 V rail,
                    // GPIO5 is forced to the ESD clamp (~3.6 V) even against GPIO_PULLDOWN_ONLY.
                    3.6
                } else if let Some(high) = self.drive {
                    if high { 3.3 } else { 0.0 }
                } else if self.pull_up {
                    if self.pull { 1.65 } else { 3.3 }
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
                        3.3
                    } else {
                        0.0
                    }
                } else if self.pull_up {
                    let r_kohm = self.path.resistance_kohm();
                    if self.pull {
                        (1.65 - base_ambient * r_kohm / 2000.0).max(0.0)
                    } else {
                        (3.3 - base_ambient * r_kohm / 1000.0).max(0.0)
                    }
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
            _ => self.path.ambient_ua(at),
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
                    self.path.light_ua() * p.scale
                };
                self.last_pulse_is_940nm = p.is_self || p.is_940nm;
            }
        }
        if let Some(high) = self.drive {
            // Finite RC pad recharge / drive through ESP32-S3 GPIO driver R_ON +
            // CN2 header contact resistance against any active photocurrent.
            let dt_ns = (cycle - self.pad_time) as f64 * (1000.0 / CYCLES_PER_US as f64);
            let r_drv = match self.drive_cap {
                0 => 320.0,
                1 => 140.0,
                2 => 75.0,
                _ => 40.0,
            } + self.contact_ohm;
            let base_ambient = self.ambient_at(self.pad_time);
            let active_pulse = self
                .incoming
                .iter()
                .find(|p| p.on < cycle && p.off > self.pad_time)
                .map_or(0.0, |p| {
                    if p.is_self { 2000.0 } else { self.path.light_ua() * p.scale }
                });
            let i_ph = base_ambient + active_pulse;
            let v_eq = if high {
                (3.3 - i_ph * 1e-6 * r_drv).max(-0.48)
            } else {
                0.0
            };
            let cap_pf = if self.voltage <= 0.0 {
                (self.path.capacitance_pf() + 18.0).max(10.0)
            } else {
                self.path.capacitance_pf()
            };
            let tau_ns = (r_drv * 1e-3 * cap_pf).max(0.5);
            self.voltage = v_eq + (self.voltage - v_eq) * (-dt_ns / tau_ns).exp();
        } else {
            let light = if self.hand_wobble {
                // Smoothly sweep distance/alignment between 5 uA and 500 uA on a 250 ms period.
                let phase = (self.pad_time as f64 / (250_000.0 * CYCLES_PER_US as f64))
                    * std::f64::consts::TAU;
                5.0 * 100.0_f64.powf(0.5 * (1.0 + phase.sin()))
            } else if self.approach_ms > 0 {
                // Asymmetric closing distance: Stick's 940 nm TX reaches the peer
                // immediately while the peer's weaker RX current ramps from 0.8 uA
                // up to nominal over approach_ms after the first probe leaves.
                if self.sent.is_empty() {
                    0.8
                } else {
                    let start_at = *self.approach_started.get_or_insert(self.pad_time);
                    let span = self.approach_ms as f64 * 1000.0 * CYCLES_PER_US as f64;
                    let frac = (self.pad_time.saturating_sub(start_at) as f64 / span).clamp(0.0, 1.0);
                    0.8 + frac * (self.path.light_ua() - 0.8)
                }
            } else {
                self.path.light_ua()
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
                // 940 nm IR928-6C Stick<->Stick close-range deep-bulk silicon carrier tail.
                (0.04, 2400.0)
            } else if self.last_pulse_is_940nm {
                // 940 nm Stick<->Stick neutral-bulk diffusion tail even at moderate power.
                (0.025, 1800.0)
            } else if self.hand_wobble && light >= 100.0 {
                (0.04, 1800.0)
            } else {
                let (s, c) = self.path.slow_diffusion_tail();
                // 940 nm bulk diffusion straggle grows whenever V_pad dips into low depletion.
                if s > 0.0 { (s, c) } else if self.voltage < 0.8 { (0.025, 1400.0) } else { (0.0, 0.0) }
            };
            let nonlinear = self.nonlinear_cap;
            let nmos = self.nmos_pulldown;
            // Piecewise constant current during and between SIR pulses,
            // including the photodiode's fast + slow bulk recovery tails.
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
                        return self.path.discharge(voltage, to - from, ambient, pull, nonlinear, nmos);
                    };
                    let horizon = (tail_cycles * 10.0).max(tail2_cycles * 8.0);
                    if from.saturating_sub(off) as f64 > horizon {
                        return self.path.discharge(voltage, to - from, ambient, pull, nonlinear, nmos);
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
                        v = self.path.discharge(
                            v,
                            step_end - cursor,
                            ambient + tail,
                            pull,
                            nonlinear,
                            nmos,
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
                    self.voltage = self.path.discharge(
                        self.voltage,
                        end - lit_start,
                        ambient + pulse_ua,
                        pull,
                        nonlinear,
                        nmos,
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
        self.safe_high_until = 0;
        if value == Some(true) && self.diode_fault != DiodeFault::None && self.drive_cap > 0 {
            self.strong_drive_into_fault = true;
        }
        if value != self.drive {
            self.integrate(cycle);
            if self.drive.is_none() && value == Some(true) {
                self.pre_recharge_voltage = self.voltage;
            }
            self.drive = value;
        }
    }

    pub fn pin_high(&mut self, cycle: u64) -> bool {
        self.pad_voltage(cycle) > self.path.trip_v()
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
        let path_amb_max = match self.path {
            PathModel::Daylight => 172.0,
            PathModel::Bright => 26.0,
            PathModel::PwmRoom => 5.5,
            PathModel::Weak | PathModel::WeakLowTrip => 2.0,
            _ => 1.5,
        };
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
                let peak = self.last_pulse_ua.max(self.path.light_ua()).max(500.0);
                i_max += peak * 0.22;
            }
        }
        if self.pull {
            let r_kohm = self.path.resistance_kohm();
            i_max += if self.nmos_pulldown {
                3300.0 / (r_kohm * 1.15)
            } else {
                self.voltage.max(0.0) * 1000.0 / r_kohm
            };
        }
        let c_min = if self.nonlinear_cap && self.voltage > 3.3 {
            let tbl = cj_table();
            (self.path.capacitance_pf() - tbl.cj_3v3 + cj_at(tbl, self.voltage)).max(5.0)
        } else {
            self.path.capacitance_pf().max(5.0)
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
        if matches!(self.path, PathModel::PwmRoom) || (self.pwm_hz > 0.0 && self.pwm_ua > 0.0) {
            safe_cyc = safe_cyc.min(120);
        }
        if safe_cyc > 2 {
            cycle + safe_cyc
        } else {
            0
        }
    }

    pub fn high(&mut self, cycle: u64, _pull: bool) -> bool {
        if self.timed
            && self.diode_fault == DiodeFault::None
            && !self.pull_up
            && self.drive.is_none()
            && !self.sent.is_empty()
            && cycle < self.safe_high_until
        {
            self.last_sample_cycle = cycle;
            return true;
        }
        if !self.timed
            || self.diode_fault != DiodeFault::None
            || self.pull_up
            || self.drive.is_some()
        {
            self.safe_high_until = 0;
            return self.pad_voltage(cycle) > self.path.trip_v();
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
        let trip_v = self.path.trip_v();
        // Exact analytical noise bounds: ripple in [-5.5, +5.5] mV, broad in [-1.5, +1.5] mV,
        // pfm in [0, +12] mV, post_tx_pfm in [0, +15] mV => input_noise in [-0.0070, +0.0340] V.
        if self.voltage > trip_v + 0.0071 {
            if !self.sent.is_empty() {
                self.safe_high_until = self.compute_safe_high_until(cycle, trip_v);
            }
            return true;
        }
        self.safe_high_until = 0;
        if self.voltage < trip_v - 0.0341 {
            return false;
        }
        // Comparator/pad broadband per-poll noise (+/-1.5 mV) + sparse PFM spike (+12 mV) +
        // JW5712 (1.5 MHz buck) / SY7088 PFM supply-rail ripple (+/-5.5 mV) +
        // immediate (0..8 ms) post-TX SY7088 boost PFM recharge spikes (+15 mV).
        let input_noise = if self.stress_seed != 0 {
            let t = cycle as f64 / 240_000_000.0;
            let phase = f64::from(self.stress_seed);
            let ripple = 0.0055
                * (0.5 * (t * std::f64::consts::TAU * 1_500_000.0 + phase).sin()
                    + 0.35 * (t * std::f64::consts::TAU * 37_000.0 + phase * 1.7).sin()
                    + 0.15 * (t * std::f64::consts::TAU * 120.0 + phase * 2.3).sin());
            let h = cycle
                .wrapping_mul(0x9e37_79b9_7f4a_7c15)
                .wrapping_add(u64::from(self.stress_seed));
            let h = (h ^ (h >> 30)).wrapping_mul(0xbf58_476d_1ce4_e5b9);
            let broad = ((h >> 48) as f64 / 32768.0 - 1.0) * 0.0015;
            let pfm = if (cycle + u64::from(self.stress_seed) * 19) % 48_000 < 80 {
                0.012
            } else {
                0.0
            };
            // Honest non-stationary post-TX SY7088 5V boost PFM bursts starting immediately
            // at t = 0..8.0 ms after TX (no 800 us grace period).
            let post_tx_pfm = if let Some(tx_end) = self.last_tx_end {
                let since_us = cycle.saturating_sub(tx_end) / CYCLES_PER_US;
                if since_us <= 8_000 && (cycle % 4_800) < 160 {
                    0.015
                } else {
                    0.0
                }
            } else {
                0.0
            };
            ripple + broad + pfm + post_tx_pfm
        } else {
            0.0
        };
        self.voltage + input_noise > trip_v
    }

    fn push_pulse(&mut self, on: u64, off: u64) {
        self.push_pulse_full(on, off, 1.0, false, false);
    }

    fn push_pulse_full(&mut self, on: u64, off: u64, scale: f64, is_self: bool, is_940nm: bool) {
        self.safe_high_until = 0;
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
            // Retail CR2032 coin-cell ESR + 100 uF decoupling droop (~15% across a 136-byte frame).
            let scale = if cr2032_droop {
                1.0 - 0.15 * (index as f64 / denom)
            } else {
                1.0
            };
            let serial = 0x200u16 | (u16::from(byte) << 1);
            for bit in 0..10 {
                if serial & (1 << bit) == 0 {
                    if drop && bit != 0 {
                        drop = false;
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
        // A 256-cycle channel latency permits causal 128-cycle VM slices.
        // Pulse widths and spacing come directly from the transmitting RMT,
        // plus any configured optical turn-off stretch (always 940 nm IR928-6C).
        start += 256;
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
        let envelope_delta_cycles: i64 = match self.path {
            PathModel::Weak | PathModel::WeakLowTrip => -30,
            PathModel::Bright => 120,
            PathModel::Daylight => 36,
            _ => 0,
        };
        // Supply-rail voltage shifts IR928-6C forward drive current: sagging USB (~4.45 V)
        // narrows effective optical width slightly; hot 5.25 V rail stretches turn-off.
        let rail_delta_cycles: i64 = ((i64::from(self.last_rail_mv) - 5000) * 32) / 500;
        let min_tia = if is_retail_walker { 305.0 } else { 250.0 };
        let max_tia_overload = if is_retail_walker { 515.0 } else { 565.0 };

        let mut pulses: Vec<(f64, f64)> = Vec::new();
        let mut cursor = 0.0_f64;
        let mut zero_run: i64 = 0;
        for &word in words {
            let first = f64::from((word & 0x7fff) * tick);
            let second = f64::from(((word >> 16) & 0x7fff) * tick);
            let high = word & 0x8000 != 0;
            if high {
                // Consecutive 0-bit bursts (e.g. wire 0x00) accumulate LED carrier/TIA
                // AC-coupling droop/stretch at close range or under heavy stretch.
                let density_stretch = if matches!(self.path, PathModel::Bright) || self.tx_stretch_cycles > 0 {
                    zero_run.min(8) * 5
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
                    // Past TIA overload, AC-coupled saturation stretches the comparator tail
                    // sharply so it bleeds into subsequent bit slots on the 16x oversampler.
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
        let (characters, tail) = words.as_chunks::<10>();
        if characters.is_empty() || !tail.is_empty() {
            self.missed = Some(format!("RMT emitted {} symbols", words.len()));
            return;
        }
        let is_retail_walker = self.peer.as_ref().is_some_and(|p| p.is_retail_walker());
        let has_external_peer = self.peer.is_some();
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
        if wire.len() >= 8 {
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
        optics.tx_stretch_cycles = 165;
        // 130 ticks = 390 + 165 = 555 cycles > 515 retail TIA overload -> must reject.
        let nominal_words = encode_rmt(&payload, 130);
        assert_ne!(
            optics.sci3_receive_frame(12345, &nominal_words, 3, true).ok(),
            Some(payload.to_vec())
        );
        // Narrowed rescue width (102 ticks = 306 + 165 = 471 <= 515) -> must decode cleanly.
        let rescue_words = encode_rmt(&payload, 102);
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
        // On Bright close-range retail links, sparse 0xFC (wire 0x56, max zero_run=1)
        // passes at nominal 130 ticks while dense 0xAA (wire 0x00, 9 zero-bits)
        // triggers AC-coupled TIA overload until adaptive TX rescue narrows to 102 ticks.
        let mut optics = Optics::new();
        optics.path = PathModel::Bright;
        let probe = [0xfcu8 ^ 0xaa];
        let dense = [0x00u8; 8];
        let probe_130 = encode_rmt(&probe, 130);
        let dense_130 = encode_rmt(&dense, 130);
        let dense_102 = encode_rmt(&dense, 102);
        assert_eq!(
            optics.sci3_receive_frame(12345, &probe_130, 3, true),
            Ok(probe.to_vec())
        );
        assert_ne!(
            optics.sci3_receive_frame(12345, &dense_130, 3, true).ok(),
            Some(dense.to_vec())
        );
        assert_eq!(
            optics.sci3_receive_frame(12345, &dense_102, 3, true),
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
            PathModel::PwmRoom,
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
